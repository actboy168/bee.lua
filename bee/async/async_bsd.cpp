#include <bee/async/async.h>
#include <bee/async/async_bsd.h>
#include <bee/net/endpoint.h>
#include <bee/net/socket.h>
#include <sys/event.h>
#include <sys/time.h>
#include <sys/types.h>
#include <unistd.h>

#include <cerrno>
#include <cstring>
#include <unordered_set>

namespace bee::async {

#if defined(EVFILT_USER)
    static bool update_event(int kq, uintptr_t key, unsigned flags, unsigned fflags) noexcept {
        struct kevent change;
        EV_SET(&change, key, EVFILT_USER, flags, fflags, 0, nullptr);
        int rc;
        do {
            rc = kevent(kq, &change, 1, nullptr, 0, nullptr);
        } while (rc < 0 && errno == EINTR);
        return rc == 0;
    }

    bool async::register_event(uintptr_t& key) noexcept {
        return update_event(m_kqfd, key, EV_ADD | EV_CLEAR, 0);
    }

    void async::unregister_event(uintptr_t key) noexcept {
        update_event(m_kqfd, key, EV_DELETE, 0);
    }

    bool async::post_event(uintptr_t key) noexcept {
        return update_event(m_kqfd, key, 0, NOTE_TRIGGER);
    }
#else
    // Older kqueue headers lack user events. Only the sender uses the
    // borrowed pipe pointer. The loop looks up readiness by descriptor.
    bool async::register_event(uintptr_t& key) noexcept {
        if (m_kqfd < 0) return false;
        auto pipe = std::make_unique<net::event>();
        if (!pipe->open()) return false;
        const auto fd = pipe->fd();
        struct kevent change;
        EV_SET(&change, fd, EVFILT_READ, EV_ADD, 0, 0, nullptr);
        if (kevent(m_kqfd, &change, 1, nullptr, 0, nullptr) < 0) return false;
        key = reinterpret_cast<uintptr_t>(pipe.get());
        m_pipes.insert(fd, std::move(pipe));
        return true;
    }

    void async::unregister_event(uintptr_t key) noexcept {
        m_pipes.erase(reinterpret_cast<net::event*>(key)->fd());
    }

    bool async::post_event(uintptr_t key) noexcept {
        reinterpret_cast<net::event*>(key)->set();
        return true;
    }
#endif

    async::async()
        : m_kqfd(-1) {
        m_kqfd = kqueue();
    }

    async::~async() {
        stop();
    }

    bool async::kqueue_register(net::fd_t fd, int filter, pending_op* op) {
        struct kevent ev;
        EV_SET(&ev, fd, filter, EV_ADD | EV_ONESHOT, 0, 0, op);
        return kevent(m_kqfd, &ev, 1, nullptr, 0, nullptr) == 0;
    }

    bool async::submit_read(net::fd_t fd, span<const net::socket::iobuf> bufs, uint64_t request_id) {
        auto* op       = new pending_op();
        op->request_id = request_id;
        op->fd         = fd;
        op->type       = pending_op::read;
        op->wv         = dynarray<net::socket::iobuf>(bufs.data(), bufs.size());
        m_pending_ops.insert(op);
        if (!kqueue_register(fd, EVFILT_READ, op)) {
            m_pending_ops.erase(op);
            delete op;
            return false;
        }
        return true;
    }

    bool async::submit_write(net::fd_t fd, span<const net::socket::iobuf> bufs, uint64_t request_id) {
        auto* op       = new pending_op();
        op->request_id = request_id;
        op->fd         = fd;
        op->type       = pending_op::write;
        op->wv         = dynarray<net::socket::iobuf>(bufs.data(), bufs.size());
        m_pending_ops.insert(op);
        if (!kqueue_register(fd, EVFILT_WRITE, op)) {
            m_pending_ops.erase(op);
            delete op;
            return false;
        }
        return true;
    }

    bool async::submit_accept(net::fd_t listen_fd, uint64_t request_id) {
        auto* op       = new pending_op();
        op->request_id = request_id;
        op->fd         = listen_fd;
        op->type       = pending_op::accept;
        m_pending_ops.insert(op);
        if (!kqueue_register(listen_fd, EVFILT_READ, op)) {
            m_pending_ops.erase(op);
            delete op;
            return false;
        }
        return true;
    }

    bool async::submit_connect(net::fd_t fd, const net::endpoint& ep, uint64_t request_id) {
        auto status = net::socket::connect(fd, ep);
        if (status == net::socket::status::success) {
            io_completion c;
            c.request_id        = request_id;
            c.op                = async_op::connect;
            c.status            = async_status::success;
            c.bytes_transferred = 0;
            c.error_code        = 0;
            m_sync_completions.push_back(c);
            return true;
        }
        if (status == net::socket::status::wait) {
            auto* op       = new pending_op();
            op->request_id = request_id;
            op->fd         = fd;
            op->type       = pending_op::connect;
            m_pending_ops.insert(op);
            if (!kqueue_register(fd, EVFILT_WRITE, op)) {
                m_pending_ops.erase(op);
                delete op;
                return false;
            }
            return true;
        }
        return false;
    }

    bool async::submit_file_read(file_handle::value_type fd, void* buffer, size_t len, int64_t offset, uint64_t request_id) {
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
        m_sync_completions.push_back(c);
        return true;
    }

    bool async::submit_file_write(file_handle::value_type fd, const void* buffer, size_t len, int64_t offset, uint64_t request_id) {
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
        m_sync_completions.push_back(c);
        return true;
    }

    bool async::submit_poll(net::fd_t fd, uint64_t request_id) {
        auto* op       = new pending_op();
        op->request_id = request_id;
        op->fd         = fd;
        op->type       = pending_op::fd_poll;
        m_pending_ops.insert(op);
        if (!kqueue_register(fd, EVFILT_READ, op)) {
            m_pending_ops.erase(op);
            delete op;
            return false;
        }
        return true;
    }

    // 重新注册 EV_ONESHOT 事件（用于 spurious wakeup 后保留 op 继续监听）。
    static bool kqueue_rearm(int kqfd, net::fd_t fd, int filter, async::pending_op* op) {
        struct kevent ev;
        EV_SET(&ev, fd, filter, EV_ADD | EV_ONESHOT, 0, 0, op);
        return kevent(kqfd, &ev, 1, nullptr, 0, nullptr) == 0;
    }

    // 处理单个 kevent 事件。返回 true 表示产出了有效的 completion，false 表示
    // 遇到了 spurious wakeup（EAGAIN），op 已被重新注册到 kqueue，不产出 completion。
    static bool handle_event(int kqfd, struct kevent& ev, std::unordered_set<async::pending_op*>& pending_ops, io_completion& c) {
        auto* op = static_cast<async::pending_op*>(ev.udata);
        c.request_id        = op->request_id;
        c.status            = async_status::error;
        c.bytes_transferred = 0;
        c.error_code        = 0;

        net::fd_t fd = op->fd;

        // Check for error flag first (applies to all filter types).
        if (ev.flags & EV_ERROR) {
            c.error_code = static_cast<int>(ev.data);
            switch (op->type) {
            case async::pending_op::read:
                c.op = async_op::read;
                break;
            case async::pending_op::write:
                c.op = async_op::write;
                break;
            case async::pending_op::accept:
                c.op = async_op::accept;
                break;
            case async::pending_op::connect:
                c.op = async_op::connect;
                break;
            case async::pending_op::fd_poll:
                c.op = async_op::fd_poll;
                break;
            }
            pending_ops.erase(op);
            delete op;
            return true;
        }

        switch (op->type) {
        case async::pending_op::read: {
            c.op = async_op::read;
            if ((ev.flags & EV_EOF) && ev.data == 0) {
                c.status = async_status::close;
                break;
            }
            int rc  = 0;
            auto rs = net::socket::recvv(fd, rc, span<net::socket::iobuf>(op->wv.data(), op->wv.size()));
            switch (rs) {
            case net::socket::recv_status::success:
                c.status            = async_status::success;
                c.bytes_transferred = static_cast<size_t>(rc);
                break;
            case net::socket::recv_status::close:
                c.status = async_status::close;
                break;
            case net::socket::recv_status::failed:
                c.status     = async_status::error;
                c.error_code = errno;
                break;
            case net::socket::recv_status::wait:
                if (kqueue_rearm(kqfd, fd, EVFILT_READ, op)) {
                    return false;
                }
                c.status     = async_status::error;
                c.error_code = EAGAIN;
                break;
            }
            break;
        }
        case async::pending_op::write: {
            c.op    = async_op::write;
            int rc  = 0;
            auto ss = net::socket::sendv(fd, rc, span<const net::socket::iobuf>(op->wv.data(), op->wv.size()));
            switch (ss) {
            case net::socket::status::success:
                c.status            = async_status::success;
                c.bytes_transferred = static_cast<size_t>(rc);
                break;
            case net::socket::status::wait:
                if (kqueue_rearm(kqfd, fd, EVFILT_WRITE, op)) {
                    return false;
                }
                c.status     = async_status::error;
                c.error_code = EAGAIN;
                break;
            case net::socket::status::failed:
                c.status     = async_status::error;
                c.error_code = errno;
                break;
            }
            break;
        }
        case async::pending_op::accept: {
            c.op            = async_op::accept;
            net::fd_t newfd = net::retired_fd;
            auto as         = net::socket::accept(fd, newfd);
            switch (as) {
            case net::socket::status::success:
                c.status            = async_status::success;
                c.bytes_transferred = static_cast<size_t>(newfd);
                break;
            case net::socket::status::wait:
                if (kqueue_rearm(kqfd, fd, EVFILT_READ, op)) {
                    return false;
                }
                c.status     = async_status::error;
                c.error_code = EAGAIN;
                break;
            case net::socket::status::failed:
                c.status     = async_status::error;
                c.error_code = errno;
                break;
            }
            break;
        }
        case async::pending_op::connect: {
            c.op    = async_op::connect;
            int err = 0;
            if (net::socket::errcode(fd, err) && err == 0) {
                c.status = async_status::success;
            } else {
                c.status     = async_status::error;
                c.error_code = (err != 0) ? err : errno;
            }
            break;
        }
        case async::pending_op::fd_poll: {
            // fd_poll: 只通知 fd 可读，不消费任何数据
            c.op                = async_op::fd_poll;
            c.status            = async_status::success;
            c.bytes_transferred = 0;
            c.error_code        = 0;
            break;
        }
        }

        pending_ops.erase(op);
        delete op;
        return true;
    }

    int async::drain(const span<io_completion>& completions, int timeout_ms) {
        struct kevent events[kMaxEvents];
        const int limit = completions.size() < kMaxEvents ? static_cast<int>(completions.size()) : kMaxEvents;
        int nev;
        if (timeout_ms < 0) {
            nev = kevent(m_kqfd, nullptr, 0, events, limit, nullptr);
        } else {
            struct timespec ts;
            ts.tv_sec  = timeout_ms / 1000;
            ts.tv_nsec = (timeout_ms % 1000) * 1000000L;
            nev        = kevent(m_kqfd, nullptr, 0, events, limit, &ts);
        }
        if (nev <= 0) {
            return 0;
        }
        int count = 0;
        for (int i = 0; i < nev; ++i) {
            if (!events[i].udata) {
#if defined(EVFILT_USER)
                const auto key = events[i].ident;
#else
                auto* pipe = m_pipes.find(static_cast<net::fd_t>(events[i].ident));
                if (!pipe) continue;
                (*pipe)->clear();
                const auto key = reinterpret_cast<uintptr_t>(pipe->get());
#endif
                if (complete_event(key, completions[count])) ++count;
                continue;
            }
            io_completion c;
            if (handle_event(m_kqfd, events[i], m_pending_ops, c)) {
                completions[count++] = c;
            }
        }
        return count;
    }

    int async::poll(const span<io_completion>& completions) {
        int count = 0;

        while (!m_sync_completions.empty() && count < static_cast<int>(completions.size())) {
            completions[count++] = m_sync_completions.front();
            m_sync_completions.pop_front();
        }
        if (count >= static_cast<int>(completions.size())) {
            return count;
        }

        return count + drain({ completions.data() + count, completions.size() - count }, 0);
    }

    int async::wait(const span<io_completion>& completions, int timeout) {
        int count = 0;

        while (!m_sync_completions.empty() && count < static_cast<int>(completions.size())) {
            completions[count++] = m_sync_completions.front();
            m_sync_completions.pop_front();
        }
        if (count > 0 || completions.size() == 0) {
            return count;
        }

        return drain(completions, timeout);
    }

    void async::stop() {
        close_events();
        if (m_kqfd >= 0) {
            close(m_kqfd);
            m_kqfd = -1;
        }
        for (auto* op : m_pending_ops) {
            delete op;
        }
        m_pending_ops.clear();
    }

    static int op_filter(async::pending_op::type_t type) {
        switch (type) {
        case async::pending_op::read:
        case async::pending_op::accept:
        case async::pending_op::fd_poll:
            return EVFILT_READ;
        case async::pending_op::write:
        case async::pending_op::connect:
            return EVFILT_WRITE;
        }
        return EVFILT_READ;
    }

    void async::cancel(net::fd_t fd) {
        for (auto it = m_pending_ops.begin(); it != m_pending_ops.end(); ) {
            if ((*it)->fd == fd) {
                // 在释放 pending_op 之前，先从 kqueue 中取消注册事件，
                // 避免后续 kevent 返回已释放的 udata 指针导致 use-after-free。
                struct kevent ev;
                EV_SET(&ev, fd, op_filter((*it)->type), EV_DELETE, 0, 0, nullptr);
                kevent(m_kqfd, &ev, 1, nullptr, 0, nullptr);
                const auto* op = *it;
                if (op->type == pending_op::connect) {
                    m_sync_completions.push_back({ op->request_id, async_status::cancel, async_op::connect, 0, 0 });
                } else if (op->type == pending_op::read || op->type == pending_op::write) {
                    const auto kind = op->type == pending_op::read ? async_op::read : async_op::write;
                    m_sync_completions.push_back({ op->request_id, async_status::cancel, kind, 0, 0 });
                }
                delete *it;
                it = m_pending_ops.erase(it);
            } else {
                ++it;
            }
        }
    }

}  // namespace bee::async
