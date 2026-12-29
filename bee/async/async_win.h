#pragma once

#if defined(_WIN32)
// clang-format off
#    include <WinSock2.h>
// clang-format on
#    include <WS2tcpip.h>
#endif

#include <bee/async/async_types.h>
#include <bee/async/event.h>
#include <bee/net/fd.h>
#include <bee/net/socket.h>
#include <bee/sys/file_handle.h>
#include <bee/utility/flatmap.h>
#include <bee/utility/span.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <utility>

namespace bee::net {
    struct endpoint;
}

namespace bee::async {

    class async {
    public:
        async();
        ~async();

        bool associate(event& ev, uint64_t request_id);
        void cancel(event& ev) noexcept;
        bool submit_read(net::fd_t fd, span<const net::socket::iobuf> bufs, uint64_t request_id);
        bool submit_write(net::fd_t fd, span<const net::socket::iobuf> bufs, uint64_t request_id);
        bool submit_accept(net::fd_t listen_fd, uint64_t request_id);
        bool submit_connect(net::fd_t fd, const net::endpoint& ep, uint64_t request_id);
        bool submit_file_read(file_handle::value_type fd, void* buffer, size_t len, int64_t offset, uint64_t request_id);
        bool submit_file_write(file_handle::value_type fd, const void* buffer, size_t len, int64_t offset, uint64_t request_id);
        bool submit_poll(net::fd_t fd, uint64_t request_id);
        int poll(const span<io_completion>& completions);
        int wait(const span<io_completion>& completions, int timeout);
        void stop();
        bool associate(net::fd_t fd);
        std::pair<file_handle, bool> associate_file(file_handle::value_type fd);
        void cancel(net::fd_t fd);

        // For persistent operations whose storage belongs to the source.
        // The source must keep each request alive through its completion.
        struct native_request : OVERLAPPED {
            bool (*finish)(native_request*, DWORD bytes, DWORD error, io_completion& out) noexcept;
        };
        bool associate_native(HANDLE handle) noexcept;
        void submitted_native() noexcept { ++m_native_pending; }

        struct overlapped_ext {
            // OVERLAPPED must be first so we can cast between the two.
            unsigned char overlapped[32];  // sizeof(OVERLAPPED) == 32 on x64 (static_assert below)
            uint64_t request_id;
            uintptr_t accept_sock;  // accepted socket or connecting socket
            uintptr_t listen_sock;  // used only for op_accept (for SO_UPDATE_ACCEPT_CONTEXT)
            enum op_type : uint8_t {
                op_read,
                op_write,
                op_accept,
                op_connect,
                op_file_read,
                op_file_write,
                op_poll,
            } type;
            // Output buffer for AcceptEx: (sizeof(sockaddr_storage)+16) * 2 bytes
            // sizeof(sockaddr_storage)==128, so 144*2 = 288 bytes
            static constexpr DWORD kAddrSlotSize = sizeof(sockaddr_storage) + 16;
            char addr_buf[kAddrSlotSize * 2];
        };

    private:
        bool finish_native(const OVERLAPPED_ENTRY& entry, io_completion& out) noexcept;
        size_t m_native_pending = 0;
        int drain(const span<io_completion>& completions, DWORD timeout);
        bool complete_event(uintptr_t key, io_completion& out) noexcept;
        void close_events() noexcept;
        friend class event;
        bool register_event(uintptr_t& key) noexcept;
        void unregister_event(uintptr_t key) noexcept;
        bool post_event(uintptr_t key) noexcept;
        uintptr_t m_next_key = 0;
        flatmap<uintptr_t, event_registration> m_events;
        // These operations have no readbuf/writebuf to cancel them at shutdown.
        flatmap<OVERLAPPED*, net::fd_t> m_pending_sockets;
        HANDLE m_iocp;
        std::deque<io_completion> m_sync_completions;
    };

}  // namespace bee::async
