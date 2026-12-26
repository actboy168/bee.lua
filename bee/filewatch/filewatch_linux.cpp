#include <bee/async/async.h>
#include <bee/filewatch/filewatch.h>
#include <bee/nonstd/filesystem.h>
#include <cerrno>
#include <sys/inotify.h>
#include <unistd.h>

#include <cstddef>
#include <functional>

namespace bee::filewatch {
    watch::watch() noexcept
        : m_inotify_fd(inotify_init1(IN_NONBLOCK | IN_CLOEXEC)) {}

    watch::~watch() noexcept {
        stop();
    }

    void watch::stop() noexcept {
        if (m_loop && m_inotify_fd != -1) m_loop->cancel(m_inotify_fd);
        m_loop = nullptr;
        if (m_inotify_fd == -1) {
            return;
        }
        // Closing the inotify instance removes all watches in one syscall.
        close(m_inotify_fd);
        m_fd_path.clear();
        m_inotify_fd = -1;
    }

    void watch::add(const string_type& str) noexcept {
        if (m_inotify_fd == -1) {
            return;
        }
        if (!m_filter(str.c_str())) {
            return;
        }
        fs::path path = str;
        if (m_follow_symlinks) {
            std::error_code ec;
            path = fs::canonical(path, ec);
            if (ec) {
                return;
            }
        }
        int desc = inotify_add_watch(m_inotify_fd, path.c_str(), IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO | IN_MOVE_SELF | IN_DELETE_SELF | IN_ATTRIB | IN_CLOSE_WRITE | IN_MODIFY);
        if (desc == -1 || !m_fd_path.emplace(desc, path.string()).second) return;
        if (!m_recursive) {
            return;
        }
        std::error_code ec;
        fs::directory_iterator iter { path, fs::directory_options::skip_permission_denied, ec };
        fs::directory_iterator end {};
        for (; !ec && iter != end; iter.increment(ec)) {
            std::error_code file_status_ec;
            if (fs::is_directory(m_follow_symlinks ? iter->status(file_status_ec) : iter->symlink_status(file_status_ec))) {
                add(iter->path());
            }
        }
    }

    void watch::set_recursive(bool enable) noexcept {
        m_recursive = enable;
    }

    bool watch::set_follow_symlinks(bool enable) noexcept {
        m_follow_symlinks = enable;
        return true;
    }

    bool watch::set_filter(filter f) noexcept {
        m_filter = f;
        return true;
    }

    void watch::event_update(void* e) noexcept {
        inotify_event* event = (inotify_event*)e;
        if (event->mask & IN_Q_OVERFLOW) {
            enqueue(notify::flag::rescan, {});
            return;
        }

        auto it = m_fd_path.find(event->wd);
        if (it == m_fd_path.end()) return;
        const bool new_dir = m_recursive && (event->mask & IN_ISDIR) && (event->mask & (IN_CREATE | IN_MOVED_TO));
        auto filename      = it->second;
        if (event->len > 1) {
            filename += "/";
            filename += event->name;
        }
        if (new_dir) add(filename);
        if (event->mask & (IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO)) {
            enqueue(notify::flag::rename, std::move(filename));
        } else if (event->mask & (IN_MOVE_SELF | IN_ATTRIB | IN_CLOSE_WRITE | IN_MODIFY)) {
            enqueue(notify::flag::modify, std::move(filename));
        }

        if (event->mask & (IN_IGNORED | IN_DELETE_SELF)) {
            m_fd_path.erase(event->wd);
        }
        if (event->mask & IN_MOVE_SELF) {
            inotify_rm_watch(m_inotify_fd, event->wd);
            m_fd_path.erase(event->wd);
        }
    }

    void watch::poll() noexcept {
        if (m_inotify_fd < 0) return;
        alignas(inotify_event) std::byte buf[16 * 1024];
        ssize_t n;
        do {
            n = read(m_inotify_fd, buf, sizeof buf);
        } while (n < 0 && errno == EINTR);
        if (n < 0) {
            if (errno != EAGAIN && errno != EWOULDBLOCK) enqueue(notify::flag::rescan, {});
            return;
        }
        for (std::byte* p = buf; p < buf + n;) {
            auto* event = reinterpret_cast<inotify_event*>(p);
            event_update(event);
            p += sizeof(*event) + event->len;
        }
    }

    bool watch::arm() noexcept {
        return !m_fd_path.empty() && m_loop->submit_poll(m_inotify_fd, m_id);
    }
}
