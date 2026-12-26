#include <bee/filewatch/filewatch.h>
#if defined(__APPLE__)
#    include <bee/thread/lock.h>
#endif

namespace bee::filewatch {
    bool watch::listen(async::async& loop, uint64_t id, const string_type& path) noexcept {
        if (m_loop) return false;
        m_loop = &loop;
        m_id   = id;
        add(path);
        return arm();
    }

    void watch::enqueue(notify::flag flags, std::string path) noexcept {
        // Only an async subscription opts into the rescan protocol.
        if (m_loop) {
            if (!m_notify.empty() && m_notify.front().flags == notify::flag::rescan) return;
            if (flags == notify::flag::rescan || m_notify.size() >= 4096) {
                m_notify = {};
                m_notify.emplace(notify::flag::rescan, "");
                return;
            }
        } else if (flags == notify::flag::rescan) {
            return;
        }
        m_notify.emplace(flags, std::move(path));
    }

    std::optional<notify> watch::select() noexcept {
#if defined(__APPLE__)
        const bee::lock_guard guard(m_mutex);
#else
        poll();
#endif
        if (m_notify.empty()) return std::nullopt;
        auto item = std::move(m_notify.front());
        m_notify.pop();
        return item;
    }

    bool watch::changes(batch& out) noexcept {
        if (!m_loop) return false;
#if defined(__APPLE__)
        const bee::lock_guard guard(m_mutex);
        m_notify.swap(out);
        return true;
#else
        // The previous request is complete. Hand off the entire batch before
        // rearming so the consumer can keep it across subsequent waits.
        poll();
        m_notify.swap(out);
        return arm();
#endif
    }
}
