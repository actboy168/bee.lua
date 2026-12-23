#include <bee/async/async.h>

#include <mutex>

#if defined(__linux__)
#    include <bee/async/async_epoll_linux.h>
#    if !defined(BEE_ASYNC_BACKEND_EPOLL)
#        include <bee/async/async_uring_linux.h>
#    endif
#    include <sys/epoll.h>
#    include <sys/eventfd.h>
#    include <unistd.h>

#    include <cerrno>
#endif

namespace bee::async {

    event::~event() noexcept {
        if (auto* owner = m_owner.load(std::memory_order_relaxed)) {
            owner->cancel(*this);
        }
    }

    bool event::set() noexcept {
        // Keep the loop alive through the post. Cancellation takes the same
        // lock before it can detach the source and release the OS handle.
        std::lock_guard<spinlock> guard(m_guard);
        if (m_pending.exchange(true, std::memory_order_acq_rel)) return true;
        auto* owner = m_owner.load(std::memory_order_relaxed);
        if (!owner || owner->post_event(m_key)) return true;
        m_pending.store(false, std::memory_order_release);
        return false;
    }

    bool async::associate(event& ev, uint64_t request_id) {
        std::lock_guard<spinlock> guard(ev.m_guard);
        if (ev.associated() || m_next_key == UINTPTR_MAX) return false;
        // Packets already queued by the OS may outlive an association.
        // Backends with descriptor-based readiness can use the fd as key.
        uintptr_t key = ++m_next_key;
        if (!register_event(key)) return false;
        if (ev.m_pending.load(std::memory_order_acquire) && !post_event(key)) {
            unregister_event(key);
            return false;
        }
        m_events.insert(key, event_registration{ &ev, request_id });
        ev.m_key = key;
        ev.m_owner.store(this, std::memory_order_relaxed);
        return true;
    }

    bool async::complete_event(uintptr_t key, io_completion& out) noexcept {
        const auto* r = m_events.find(key);
        if (!r) return false;
        // Acquire all sets coalesced into this notification.
        r->source->m_pending.exchange(false, std::memory_order_acq_rel);
        out = { r->request_id, async_status::success, async_op::event, 0, 0 };
        return true;
    }

    void async::cancel(event& ev) noexcept {
        std::lock_guard<spinlock> guard(ev.m_guard);
        if (ev.m_owner.load(std::memory_order_relaxed) != this) return;
        m_events.erase(ev.m_key);
        unregister_event(ev.m_key);
        ev.m_owner.store(nullptr, std::memory_order_relaxed);
    }

    void async::close_events() noexcept {
        for (auto [key, r] : m_events) {
            std::lock_guard<spinlock> guard(r.source->m_guard);
            unregister_event(key);
            r.source->m_owner.store(nullptr, std::memory_order_relaxed);
        }
        m_events.clear();
    }

#if defined(__linux__)
    bool async::register_event(uintptr_t& key) noexcept {
#    if !defined(BEE_ASYNC_BACKEND_EPOLL)
        if (m_epfd < 0 && m_ringfd >= 0) {
            // Keep the key space stable even if all sources are temporarily
            // detached. Old CQEs may still be in flight during a rebind.
            if (!m_msg_ring) m_msg_ring = async_uring::supports_msg_ring(m_ringfd);
            if (m_msg_ring) {
                // io_uring stores the operation in the high byte of user_data.
                return key <= (UINT64_MAX >> 8);
            }
            m_epfd = epoll_create1(EPOLL_CLOEXEC);
        }
#    endif
        if (m_epfd < 0) return false;
        const int fd = ::eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
        if (fd < 0) return false;
        epoll_event ev{};
        ev.events  = EPOLLIN;
        ev.data.fd = ~fd;  // Negative values distinguish events from socket fds.
        if (epoll_ctl(m_epfd, EPOLL_CTL_ADD, fd, &ev) < 0) {
            ::close(fd);
            return false;
        }
        key = static_cast<uintptr_t>(fd);
        return true;
    }

    void async::unregister_event(uintptr_t key) noexcept {
        // Closing the only descriptor removes its persistent epoll registration.
        if (m_epfd >= 0) ::close(static_cast<int>(key));
    }

    bool async::post_event(uintptr_t key) noexcept {
#    if !defined(BEE_ASYNC_BACKEND_EPOLL)
        if (m_epfd < 0) return async_uring::send_msg(m_ringfd, key);
#    endif
        int rc;
        do {
            rc = ::eventfd_write(static_cast<int>(key), 1);
        } while (rc < 0 && errno == EINTR);
        return rc == 0 || errno == EAGAIN;
    }

    bool async::consume_event(int fd, io_completion& out) noexcept {
        eventfd_t value;
        int rc;
        do {
            rc = ::eventfd_read(fd, &value);
        } while (rc < 0 && errno == EINTR);
        return rc == 0 && complete_event(static_cast<uintptr_t>(fd), out);
    }
#endif

    std::unique_ptr<async> create() {
#if defined(__linux__)
#    if defined(BEE_ASYNC_BACKEND_EPOLL)
        return std::make_unique<async_epoll>();
#    else
        auto uring = std::make_unique<async_uring>();
        if (uring->valid()) {
            return uring;
        }
        return std::make_unique<async_epoll>();
#    endif
#else
        return std::make_unique<async>();
#endif
    }

}  // namespace bee::async
