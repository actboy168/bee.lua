#include <bee/async/async.h>
#include <bee/async/async_osx.h>
#include <bee/net/endpoint.h>
#include <bee/net/socket.h>
#include <bee/utility/dynarray.h>
#include <unistd.h>

#include <cerrno>

namespace bee::async {

    bool async::register_event(uintptr_t&) noexcept {
        return m_queue && m_signal;
    }

    void async::unregister_event(uintptr_t) noexcept {}

    bool async::post_event(uintptr_t key) noexcept {
        // Queue only the key. The source can be cancelled before this runs.
        dispatch_async(m_queue, ^{
            enqueue_completion({ key, async_status::success, async_op::event, 0, 0 });
        });
        return true;
    }

    async::async()
        : m_queue(dispatch_queue_create("bee.async.gcd", DISPATCH_QUEUE_SERIAL))
        , m_signal(dispatch_semaphore_create(0))
        , m_stopped(false)
        , m_cancellations(dispatch_group_create()) {}

    async::~async() {
        stop();
    }

    void async::enqueue_completion(const io_completion& c) {
        m_completions.push_back(c);
        dispatch_semaphore_signal(m_signal);
    }

    int async::drain(const span<io_completion>& completions, bool waited) {
        int count = 0;
        while (!m_completions.empty() && count < static_cast<int>(completions.size())) {
            // One permit per item, including cancelled registrations.
            if (!waited) dispatch_semaphore_wait(m_signal, DISPATCH_TIME_NOW);
            waited = false;
            const auto& c = m_completions.front();
            if (c.op != async_op::event) {
                completions[count++] = c;
            } else if (complete_event(static_cast<uintptr_t>(c.request_id), completions[count])) {
                ++count;
            }
            m_completions.pop_front();
        }
        return count;
    }

    static bool uses_write_source(async_op op) noexcept {
        return op == async_op::write || op == async_op::connect;
    }

    bool async::submit_fd(net::fd_t fd, uint64_t request_id, async_op op, bool (^perform)(io_completion&)) {
        if (m_stopped || fd == net::retired_fd) {
            errno = EBADF;
            return false;
        }
        __block int error = 0;
        dispatch_sync(m_queue, ^{
            // One outstanding read and one write (including connect) per socket.
            auto [it, end] = m_pending.equal_range(fd);
            for (; it != end; ++it) {
                const auto& pending = it->second;
                if (dispatch_source_testcancel(pending.source)) continue;
                if ((uses_write_source(op) && uses_write_source(pending.result.op)) ||
                    ((op == async_op::read || op == async_op::accept) && pending.result.op == async_op::read)) {
                    error = EBUSY;
                    return;
                }
            }

            const auto type = uses_write_source(op) ? DISPATCH_SOURCE_TYPE_WRITE : DISPATCH_SOURCE_TYPE_READ;
            auto source     = dispatch_source_create(type, fd, 0, m_queue);
            if (!source) {
                error = ENOMEM;
                return;
            }
            const auto entry = m_pending.emplace(fd, pending_op { source, { request_id, async_status::cancel, op, 0, 0 } });
            dispatch_source_set_event_handler(source, ^{
                if (perform(entry->second.result)) dispatch_source_cancel(source);
            });
            // Only the cancellation handler guarantees that GCD has released fd.
            // Lua can close the socket and reuse its number after this completion.
            dispatch_source_set_cancel_handler(source, ^{
                const bool cancelling = entry->second.cancelling;
                enqueue_completion(entry->second.result);
                m_pending.erase(entry);
                dispatch_release(source);
                if (cancelling) dispatch_group_leave(m_cancellations);
            });
            dispatch_resume(source);
        });
        if (!error) return true;
        errno = error;
        return false;
    }

    void async::cancel_pending(pending_op& op) {
        if (op.cancelling) return;
        op.cancelling = true;
        dispatch_group_enter(m_cancellations);
        dispatch_source_cancel(op.source);
    }

    void async::cancel(net::fd_t fd) {
        if (m_stopped) return;
        dispatch_sync(m_queue, ^{
            auto [it, end] = m_pending.equal_range(fd);
            for (; it != end; ++it) cancel_pending(it->second);
        });
        // The caller may close fd immediately after cancel() returns.
        dispatch_group_wait(m_cancellations, DISPATCH_TIME_FOREVER);
    }

    bool async::associate(net::fd_t fd) {
        return !m_stopped && fd != net::retired_fd;
    }

    bool async::submit_read(net::fd_t fd, span<const net::socket::iobuf> bufs, uint64_t request_id) {
        __block dynarray<net::socket::iobuf> iov(bufs);
        return submit_fd(fd, request_id, async_op::read, ^bool(io_completion& c) {
            int rc = 0;
            switch (net::socket::recvv(fd, rc, iov)) {
            case net::socket::recv_status::success:
                c.status            = async_status::success;
                c.bytes_transferred = static_cast<size_t>(rc);
                break;
            case net::socket::recv_status::close:
                c.status = async_status::close;
                break;
            case net::socket::recv_status::wait:
                return false;
            case net::socket::recv_status::failed:
                c.status     = async_status::error;
                c.error_code = errno;
                break;
            }
            return true;
        });
    }

    bool async::submit_write(net::fd_t fd, span<const net::socket::iobuf> bufs, uint64_t request_id) {
        __block dynarray<net::socket::iobuf> iov(bufs);
        return submit_fd(fd, request_id, async_op::write, ^bool(io_completion& c) {
            int rc = 0;
            switch (net::socket::sendv(fd, rc, iov)) {
            case net::socket::status::success:
                c.status            = async_status::success;
                c.bytes_transferred = static_cast<size_t>(rc);
                break;
            case net::socket::status::wait:
                return false;
            case net::socket::status::failed:
                c.status     = async_status::error;
                c.error_code = errno;
                break;
            }
            return true;
        });
    }

    bool async::submit_accept(net::fd_t listen_fd, uint64_t request_id) {
        return submit_fd(listen_fd, request_id, async_op::accept, ^bool(io_completion& c) {
            net::fd_t newfd = net::retired_fd;
            switch (net::socket::accept(listen_fd, newfd)) {
            case net::socket::status::success:
                c.status            = async_status::success;
                c.bytes_transferred = static_cast<size_t>(newfd);
                break;
            case net::socket::status::wait:
                return false;
            case net::socket::status::failed:
                c.status     = async_status::error;
                c.error_code = errno;
                break;
            }
            return true;
        });
    }

    bool async::submit_connect(net::fd_t fd, const net::endpoint& ep, uint64_t request_id) {
        if (m_stopped) {
            errno = EBADF;
            return false;
        }
        auto status = net::socket::connect(fd, ep);
        if (status == net::socket::status::success) {
            dispatch_async(m_queue, ^{
                enqueue_completion({ request_id, async_status::success, async_op::connect, 0, 0 });
            });
            return true;
        }
        if (status != net::socket::status::wait) return false;
        return submit_fd(fd, request_id, async_op::connect, ^bool(io_completion& c) {
            int err = 0;
            if (net::socket::errcode(fd, err) && err == 0) {
                c.status = async_status::success;
            } else {
                c.status     = async_status::error;
                c.error_code = err != 0 ? err : errno;
            }
            return true;
        });
    }

    bool async::submit_file_read(file_handle::value_type fd, void* buffer, size_t len, int64_t offset, uint64_t request_id) {
        dispatch_async(m_queue, ^{
            io_completion c;
            c.request_id = request_id;
            c.op         = async_op::file_read;
            ssize_t n    = pread(fd, buffer, len, offset);
            if (n >= 0) {
                c.status            = async_status::success;
                c.bytes_transferred = static_cast<size_t>(n);
                c.error_code        = 0;
            } else {
                c.status            = async_status::error;
                c.bytes_transferred = 0;
                c.error_code        = errno;
            }
            this->enqueue_completion(c);
        });
        return true;
    }

    bool async::submit_file_write(file_handle::value_type fd, const void* buffer, size_t len, int64_t offset, uint64_t request_id) {
        dispatch_async(m_queue, ^{
            io_completion c;
            c.request_id = request_id;
            c.op         = async_op::file_write;
            ssize_t n    = pwrite(fd, buffer, len, offset);
            if (n >= 0) {
                c.status            = async_status::success;
                c.bytes_transferred = static_cast<size_t>(n);
                c.error_code        = 0;
            } else {
                c.status            = async_status::error;
                c.bytes_transferred = 0;
                c.error_code        = errno;
            }
            this->enqueue_completion(c);
        });
        return true;
    }

    bool async::submit_poll(net::fd_t fd, uint64_t request_id) {
        return submit_fd(fd, request_id, async_op::fd_poll, ^bool(io_completion& c) {
            c.status = async_status::success;
            return true;
        });
    }

    int async::poll(const span<io_completion>& completions) {
        return wait(completions, 0);
    }

    int async::wait(const span<io_completion>& completions, int timeout) {
        if (completions.empty() || !m_signal) return 0;
        if (timeout != 0) {
            dispatch_time_t when = (timeout < 0)
                ? DISPATCH_TIME_FOREVER
                : dispatch_time(DISPATCH_TIME_NOW, static_cast<int64_t>(timeout) * NSEC_PER_MSEC);
            if (dispatch_semaphore_wait(m_signal, when) != 0) return 0;
        }
        // A non-blocking poll must also see posts already dispatched to m_queue.
        __block int count = 0;
        dispatch_sync(m_queue, ^{ count = drain(completions, timeout != 0); });
        return count;
    }

    void async::stop() {
        if (!m_stopped) {
            m_stopped = true;
            close_events();
            if (m_queue) {
                dispatch_sync(m_queue, ^{
                    for (auto& [fd, op] : m_pending) cancel_pending(op);
                });
                dispatch_group_wait(m_cancellations, DISPATCH_TIME_FOREVER);
                dispatch_release(m_cancellations);
                for (const auto& c : m_completions) {
                    if (c.op == async_op::accept && c.status == async_status::success) {
                        net::socket::close(static_cast<net::fd_t>(c.bytes_transferred));
                    }
                }
                m_completions.clear();
                dispatch_release(m_queue);
                m_queue = nullptr;
            }
            if (m_signal) {
                dispatch_release(m_signal);
                m_signal = nullptr;
            }
        }
    }

}  // namespace bee::async
