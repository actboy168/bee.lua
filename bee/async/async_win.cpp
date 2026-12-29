// clang-format off
// WinSock2.h must be included before Windows.h to avoid winsock.h type redefinitions.
#include <WinSock2.h>
// clang-format on
#include <WS2tcpip.h>
#include <MSWSock.h>
#include <Windows.h>
#include <bee/async/async.h>
#include <bee/async/async_win.h>
#include <bee/net/endpoint.h>
#include <bee/net/socket.h>
#include <bee/net/uds_win.h>
#include <bee/utility/dynarray.h>

#include <cstring>
#include <memory>
#include <utility>

// RtlNtStatusToDosError is in ntdll but not declared in standard MinGW headers.
extern "C" ULONG WINAPI RtlNtStatusToDosError(NTSTATUS Status);

namespace bee::async {

    static_assert(sizeof(OVERLAPPED) <= sizeof(async::overlapped_ext::overlapped), "overlapped_ext::overlapped buffer is too small");

    static inline OVERLAPPED* as_ov(async::overlapped_ext* ext) {
        return reinterpret_cast<OVERLAPPED*>(ext->overlapped);
    }

    bool async::register_event(uintptr_t&) noexcept {
        return m_iocp != nullptr;
    }

    void async::unregister_event(uintptr_t) noexcept {}

    bool async::post_event(uintptr_t key) noexcept {
        return PostQueuedCompletionStatus(m_iocp, 0, key, nullptr) != FALSE;
    }

    async::async()
        : m_iocp(CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0)) {
    }

    // Extension functions belong to the socket's Winsock provider.
    template <typename T>
    static T get_extension(SOCKET fd, GUID id) {
        T fn        = nullptr;
        DWORD bytes = 0;
        if (WSAIoctl(fd, SIO_GET_EXTENSION_FUNCTION_POINTER, &id, sizeof(id), &fn, sizeof(fn), &bytes, nullptr, nullptr) != 0) {
            return nullptr;
        }
        return fn;
    }

    async::~async() {
        stop();
    }

    void async::cancel(net::fd_t fd) {
        CancelIoEx(reinterpret_cast<HANDLE>(fd), nullptr);
    }

    // Sockets and regular files use key 0. User events use a null OVERLAPPED.
    static constexpr ULONG_PTR native_key = 1;

    bool async::associate_native(HANDLE handle) noexcept {
        return CreateIoCompletionPort(handle, m_iocp, native_key, 0) == m_iocp;
    }

    bool async::finish_native(const OVERLAPPED_ENTRY& entry, io_completion& out) noexcept {
        auto* op = static_cast<native_request*>(entry.lpOverlapped);
        --m_native_pending;
        DWORD error = op->Internal ? RtlNtStatusToDosError(static_cast<NTSTATUS>(op->Internal)) : ERROR_SUCCESS;
        return op->finish(op, entry.dwNumberOfBytesTransferred, error, out);
    }

    bool async::associate(net::fd_t fd) {
        if (!m_iocp || fd == net::retired_fd) return false;
        auto* h = reinterpret_cast<HANDLE>(fd);
        if (CreateIoCompletionPort(h, m_iocp, 0, 0) != m_iocp) return false;
        return SetFileCompletionNotificationModes(h, FILE_SKIP_COMPLETION_PORT_ON_SUCCESS | FILE_SKIP_SET_EVENT_ON_HANDLE) != FALSE;
    }

    // Re-opens a file handle with FILE_FLAG_OVERLAPPED and associates it with
    // the IOCP. Returns {overlapped file_handle, writable} on success, or
    // {invalid file_handle, false} on failure.
    std::pair<file_handle, bool> async::associate_file(file_handle::value_type fd) {
        auto* h       = static_cast<HANDLE>(fd);
        bool writable = true;
        HANDLE ov_h   = ReOpenFile(h, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_FLAG_OVERLAPPED);
        if (ov_h == INVALID_HANDLE_VALUE) {
            writable = false;
            ov_h     = ReOpenFile(h, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, FILE_FLAG_OVERLAPPED);
        }
        if (ov_h == INVALID_HANDLE_VALUE) return { file_handle {}, false };
        if (CreateIoCompletionPort(ov_h, static_cast<HANDLE>(m_iocp), 0, 0) != m_iocp) {
            if (GetLastError() != ERROR_INVALID_PARAMETER) {
                CloseHandle(ov_h);
                return { file_handle {}, false };
            }
        }
        return { file_handle::from_native(ov_h), writable };
    }

    // Handle a synchronous completion (FILE_SKIP_COMPLETION_PORT_ON_SUCCESS):
    // build an io_completion from the overlapped_ext and either store it in
    // completions[] or append to m_sync_completions for later delivery.
    static io_completion make_sync_completion(std::unique_ptr<async::overlapped_ext> ext, DWORD bytes) {
        io_completion c;
        c.request_id                       = ext->request_id;
        c.bytes_transferred                = static_cast<size_t>(bytes);
        c.error_code                       = 0;
        static constexpr async_op op_map[] = {
            async_op::read,
            async_op::write,
            async_op::accept,
            async_op::connect,
            async_op::file_read,
            async_op::file_write,
            async_op::fd_poll,
        };
        c.op = op_map[static_cast<int>(ext->type)];
        if (bytes == 0 &&
            ext->type != async::overlapped_ext::op_connect &&
            ext->type != async::overlapped_ext::op_file_read &&
            ext->type != async::overlapped_ext::op_file_write &&
            ext->type != async::overlapped_ext::op_poll) {
            c.status = async_status::close;
        } else {
            c.status = async_status::success;
        }
        return c;
    }

    bool async::submit_read(net::fd_t fd, span<const net::socket::iobuf> bufs, uint64_t request_id) {
        auto ext = std::make_unique<overlapped_ext>();
        memset(ext->overlapped, 0, sizeof(ext->overlapped));
        ext->request_id  = request_id;
        ext->type        = overlapped_ext::op_read;
        ext->accept_sock = 0;

        static_assert(sizeof(net::socket::iobuf) == sizeof(WSABUF));
        DWORD flags = 0;
        DWORD bytes = 0;
        int rc      = WSARecv(static_cast<SOCKET>(fd), reinterpret_cast<WSABUF*>(const_cast<net::socket::iobuf*>(bufs.data())), static_cast<DWORD>(bufs.size()), &bytes, &flags, reinterpret_cast<LPWSAOVERLAPPED>(as_ov(ext.get())), nullptr);
        if (rc == 0) {
            m_sync_completions.push_back(make_sync_completion(std::move(ext), bytes));
            return true;
        }
        if (WSAGetLastError() != WSA_IO_PENDING) {
            return false;
        }
        ext.release();  // ownership transferred to IOCP
        return true;
    }

    bool async::submit_write(net::fd_t fd, span<const net::socket::iobuf> bufs, uint64_t request_id) {
        auto ext = std::make_unique<overlapped_ext>();
        memset(ext->overlapped, 0, sizeof(ext->overlapped));
        ext->request_id  = request_id;
        ext->type        = overlapped_ext::op_write;
        ext->accept_sock = 0;

        static_assert(sizeof(net::socket::iobuf) == sizeof(WSABUF));
        DWORD bytes = 0;
        int rc      = WSASend(static_cast<SOCKET>(fd), reinterpret_cast<WSABUF*>(const_cast<net::socket::iobuf*>(bufs.data())), static_cast<DWORD>(bufs.size()), &bytes, 0, reinterpret_cast<LPWSAOVERLAPPED>(as_ov(ext.get())), nullptr);
        if (rc == 0) {
            m_sync_completions.push_back(make_sync_completion(std::move(ext), bytes));
            return true;
        }
        if (WSAGetLastError() != WSA_IO_PENDING) {
            return false;
        }
        ext.release();  // ownership transferred to IOCP
        return true;
    }

    static io_completion finish_accept(const async::overlapped_ext& ext, int error) {
        SOCKET accepted = ext.accept_sock;
        SOCKET listener = ext.listen_sock;
        if (!error) {
            // Inherit the listener's properties so getsockname/getpeername/shutdown work.
            unsigned long nonblock = 1;
            if (setsockopt(accepted, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT, reinterpret_cast<const char*>(&listener), sizeof(listener)) == 0 &&
                ioctlsocket(accepted, FIONBIO, &nonblock) == 0) {
                return { ext.request_id, async_status::success, async_op::accept, accepted, 0 };
            }
            error = WSAGetLastError();
        }
        closesocket(accepted);
        const auto status = error == ERROR_OPERATION_ABORTED ? async_status::cancel : async_status::error;
        return { ext.request_id, status, async_op::accept, 0, error };
    }

    bool async::submit_accept(net::fd_t listen_fd, uint64_t request_id) {
        auto fn = get_extension<LPFN_ACCEPTEX>(listen_fd, WSAID_ACCEPTEX);
        if (!fn) return false;

        net::endpoint ep;
        if (!net::socket::getsockname(listen_fd, ep)) return false;
        using net::socket::protocol;
        const auto family = ep.get_family();
        const auto proto  = family == net::family::unix ? protocol::unix : family == net::family::inet6 ? protocol::tcp6 : protocol::tcp;
        const auto accept_fd = net::socket::open(proto);
        if (accept_fd == net::retired_fd) return false;

        auto ext         = std::make_unique<overlapped_ext>();
        ext->request_id  = request_id;
        ext->type        = overlapped_ext::op_accept;
        ext->accept_sock = accept_fd;
        ext->listen_sock = listen_fd;

        DWORD bytes = 0;
        if (associate(accept_fd)) {
            if (fn(listen_fd, accept_fd, ext->addr_buf, 0, overlapped_ext::kAddrSlotSize, overlapped_ext::kAddrSlotSize, &bytes, as_ov(ext.get()))) {
                m_sync_completions.push_back(finish_accept(*ext, 0));
                return true;
            }
            if (WSAGetLastError() == WSA_IO_PENDING) {
                m_pending_sockets.insert(as_ov(ext.get()), listen_fd);
                ext.release();  // ownership transferred to IOCP
                return true;
            }
        }
        const int error = WSAGetLastError();
        closesocket(accept_fd);
        WSASetLastError(error);
        return false;
    }

    static io_completion finish_connect(const async::overlapped_ext& ext) {
        if (setsockopt(static_cast<SOCKET>(ext.accept_sock), SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, nullptr, 0) != 0) {
            return { ext.request_id, async_status::error, async_op::connect, 0, WSAGetLastError() };
        }
        return { ext.request_id, async_status::success, async_op::connect, 0, 0 };
    }

    bool async::submit_connect(net::fd_t fd, const net::endpoint& ep, uint64_t request_id) {
        if (ep.get_family() == net::family::unix && !net::socket::supportUnixDomainSocket()) {
            net::endpoint target;
            if (!net::socket::u_resolve(ep, target)) return false;
            return submit_connect(fd, target, request_id);
        }

        auto fn = get_extension<LPFN_CONNECTEX>(fd, WSAID_CONNECTEX);
        if (!fn) return false;

        // ConnectEx needs a bound socket. A zero address is a wildcard for IP
        // and an unnamed local address for AF_UNIX. Preserve an explicit bind.
        net::endpoint local;
        local.out_addr()->sa_family = ep.addr()->sa_family;
        if (::bind(fd, local.addr(), ep.addrlen()) != 0) {
            const int error = WSAGetLastError();
            if (error != WSAEINVAL || !net::socket::getsockname(fd, local)) {
                WSASetLastError(error);
                return false;
            }
        }

        auto ext         = std::make_unique<overlapped_ext>();
        ext->request_id  = request_id;
        ext->type        = overlapped_ext::op_connect;
        ext->accept_sock = fd;
        if (fn(fd, ep.addr(), ep.addrlen(), nullptr, 0, nullptr, as_ov(ext.get()))) {
            m_sync_completions.push_back(finish_connect(*ext));
            return true;
        }
        if (WSAGetLastError() != WSA_IO_PENDING) {
            return false;
        }
        m_pending_sockets.insert(as_ov(ext.get()), fd);
        ext.release();  // ownership transferred to IOCP
        return true;
    }

    bool async::submit_file_read(file_handle::value_type fd, void* buffer, size_t len, int64_t offset, uint64_t request_id) {
        auto ext = std::make_unique<overlapped_ext>();
        memset(ext->overlapped, 0, sizeof(ext->overlapped));
        ext->request_id  = request_id;
        ext->type        = overlapped_ext::op_file_read;
        ext->accept_sock = 0;

        auto* ov       = as_ov(ext.get());
        ov->Offset     = static_cast<DWORD>(offset & 0xFFFFFFFF);
        ov->OffsetHigh = static_cast<DWORD>(offset >> 32);

        BOOL ok = ReadFile(static_cast<HANDLE>(fd), buffer, static_cast<DWORD>(len), nullptr, ov);
        if (!ok && GetLastError() != ERROR_IO_PENDING) {
            return false;
        }
        ext.release();  // ownership transferred to IOCP
        return true;
    }

    bool async::submit_file_write(file_handle::value_type fd, const void* buffer, size_t len, int64_t offset, uint64_t request_id) {
        auto ext = std::make_unique<overlapped_ext>();
        memset(ext->overlapped, 0, sizeof(ext->overlapped));
        ext->request_id  = request_id;
        ext->type        = overlapped_ext::op_file_write;
        ext->accept_sock = 0;

        auto* ov       = as_ov(ext.get());
        ov->Offset     = static_cast<DWORD>(offset & 0xFFFFFFFF);
        ov->OffsetHigh = static_cast<DWORD>(offset >> 32);

        BOOL ok = WriteFile(static_cast<HANDLE>(fd), buffer, static_cast<DWORD>(len), nullptr, ov);
        if (!ok && GetLastError() != ERROR_IO_PENDING) {
            return false;
        }
        ext.release();  // ownership transferred to IOCP
        return true;
    }

    bool async::submit_poll(net::fd_t fd, uint64_t request_id) {
        // 使用 zero-byte WSARecv 实现 poll：不消费任何数据，
        // 当 fd 可读时 IOCP 会收到完成通知。
        auto ext = std::make_unique<overlapped_ext>();
        memset(ext->overlapped, 0, sizeof(ext->overlapped));
        ext->request_id  = request_id;
        ext->type        = overlapped_ext::op_poll;
        ext->accept_sock = 0;

        WSABUF buf;
        buf.buf = nullptr;
        buf.len = 0;

        DWORD flags = 0;
        DWORD bytes = 0;
        int rc      = WSARecv(static_cast<SOCKET>(fd), &buf, 1, &bytes, &flags, reinterpret_cast<LPWSAOVERLAPPED>(as_ov(ext.get())), nullptr);
        if (rc == 0) {
            m_sync_completions.push_back(make_sync_completion(std::move(ext), bytes));
            return true;
        }
        if (WSAGetLastError() != WSA_IO_PENDING) {
            return false;
        }
        m_pending_sockets.insert(as_ov(ext.get()), fd);
        ext.release();  // ownership transferred to IOCP
        return true;
    }

    static io_completion make_completion(OVERLAPPED_ENTRY& entry) {
        std::unique_ptr<async::overlapped_ext> ext(
            reinterpret_cast<async::overlapped_ext*>(entry.lpOverlapped)
        );
        auto* ov = reinterpret_cast<OVERLAPPED*>(ext->overlapped);
        io_completion c;
        c.request_id                       = ext->request_id;
        c.bytes_transferred                = static_cast<size_t>(entry.dwNumberOfBytesTransferred);
        c.error_code                       = 0;
        static constexpr async_op op_map[] = {
            async_op::read,
            async_op::write,
            async_op::accept,
            async_op::connect,
            async_op::file_read,
            async_op::file_write,
            async_op::fd_poll,
        };
        c.op = op_map[static_cast<int>(ext->type)];

        // OVERLAPPED.Internal holds the NTSTATUS of the completed I/O.
        // A non-zero value means the operation failed.
        DWORD err = 0;
        if (ov->Internal != 0) {
            // Convert NTSTATUS to Win32 error code.
            err = static_cast<DWORD>(ov->Internal);
            if ((err & 0xC0000000) == 0xC0000000) {
                // Try to get a proper Win32 error via RtlNtStatusToDosError.
                // For simplicity, mask off the NTSTATUS facility bits;
                // many NTSTATUS codes map directly to Win32 errors.
                err = RtlNtStatusToDosError(static_cast<NTSTATUS>(ov->Internal));
            }
        }

        if (ext->type == async::overlapped_ext::op_accept) {
            return finish_accept(*ext, static_cast<int>(err));
        } else if (err != 0) {
            c.status     = err == ERROR_OPERATION_ABORTED ? async_status::cancel : async_status::error;
            c.error_code = static_cast<int>(err);
        } else if (ext->type == async::overlapped_ext::op_connect) {
            return finish_connect(*ext);
        } else if (entry.dwNumberOfBytesTransferred == 0 &&
                   ext->type != async::overlapped_ext::op_file_read &&
                   ext->type != async::overlapped_ext::op_file_write &&
                   ext->type != async::overlapped_ext::op_poll) {
            c.status = async_status::close;
        } else {
            c.status = async_status::success;
        }

        return c;
    }

    int async::poll(const span<io_completion>& completions) {
        int count = 0;
        // Drain synchronous completions first.
        while (!m_sync_completions.empty() && count < static_cast<int>(completions.size())) {
            completions[count++] = m_sync_completions.front();
            m_sync_completions.pop_front();
        }
        if (count >= static_cast<int>(completions.size())) return count;

        return count + drain({ completions.data() + count, completions.size() - count }, 0);
    }

    int async::wait(const span<io_completion>& completions, int timeout) {
        int count = 0;
        // Drain synchronous completions first — if any exist, return immediately
        // without blocking.
        while (!m_sync_completions.empty() && count < static_cast<int>(completions.size())) {
            completions[count++] = m_sync_completions.front();
            m_sync_completions.pop_front();
        }
        if (count > 0 || completions.size() == 0) return count;
        return drain(completions, timeout < 0 ? INFINITE : static_cast<DWORD>(timeout));
    }

    int async::drain(const span<io_completion>& completions, DWORD timeout) {
        const ULONG max = static_cast<ULONG>(completions.size());
        dynarray<OVERLAPPED_ENTRY> entries(max);
        for (;;) {
            ULONG n = 0;
            if (!GetQueuedCompletionStatusEx(m_iocp, entries.data(), max, &n, timeout, FALSE)) return 0;
            int count = 0;
            for (ULONG i = 0; i < n; ++i) {
                if (entries[i].lpOverlapped && entries[i].lpCompletionKey == native_key) {
                    if (finish_native(entries[i], completions[count])) ++count;
                } else if (entries[i].lpOverlapped) {
                    m_pending_sockets.erase(entries[i].lpOverlapped);
                    completions[count++] = make_completion(entries[i]);
                } else if (complete_event(entries[i].lpCompletionKey, completions[count])) {
                    ++count;
                }
            }
            if (count) return count;
            // Skip cancelled packets even when the output only has one slot.
            timeout = 0;
        }
    }

    void async::stop() {
        if (!m_iocp) return;
        close_events();
        for (const auto& c : m_sync_completions) {
            if (c.op == async_op::accept && c.status == async_status::success) {
                closesocket(c.bytes_transferred);
            }
        }
        m_sync_completions.clear();

        // The caller still owns the sockets. Cancel only our outstanding
        // requests and keep their storage alive until IOCP returns them.
        for (auto [ov, fd] : m_pending_sockets) {
            CancelIoEx(reinterpret_cast<HANDLE>(fd), ov);
        }
        static constexpr ULONG kDrainBatch = 64;
        OVERLAPPED_ENTRY entries[kDrainBatch];
        for (;;) {
            ULONG count         = 0;
            const DWORD timeout = m_native_pending || !m_pending_sockets.empty() ? INFINITE : 0;
            if (!GetQueuedCompletionStatusEx(m_iocp, entries, kDrainBatch, &count, timeout, FALSE)) break;
            for (ULONG i = 0; i < count; ++i) {
                if (!entries[i].lpOverlapped) continue;
                if (entries[i].lpCompletionKey == native_key) {
                    io_completion ignored;
                    finish_native(entries[i], ignored);
                    continue;
                }
                m_pending_sockets.erase(entries[i].lpOverlapped);
                std::unique_ptr<async::overlapped_ext> ext(
                    reinterpret_cast<async::overlapped_ext*>(entries[i].lpOverlapped)
                );
                if (ext->type == async::overlapped_ext::op_accept) {
                    closesocket(static_cast<SOCKET>(ext->accept_sock));
                }
            }
        }

        CloseHandle(m_iocp);
        m_iocp = nullptr;
    }

}  // namespace bee::async
