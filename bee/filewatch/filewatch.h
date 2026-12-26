#pragma once

#include <bee/async/event.h>

#include <functional>
#include <optional>
#include <queue>
#include <string>
#include <utility>

#if defined(_WIN32)
#    include <memory>
#    include <vector>
#elif defined(__APPLE__)
#    include <CoreServices/CoreServices.h>

#    include <bee/thread/mutex.h>
#    include <set>
#elif defined(__linux__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
#    include <map>
#else
#    error unsupport platform
#endif

namespace bee::filewatch {
    class task;

    struct notify {
        enum class flag {
            modify,
            rename,
            rescan,
        };
        flag flags;
        std::string path;
        notify(flag flags, std::string path) noexcept
            : flags(flags)
            , path(std::move(path)) {}
    };

    using batch = std::queue<notify>;

    class watch {
    public:
#if defined(_WIN32)
        using string_type = std::wstring;
#else
        using string_type = std::string;
#endif
        using filter                       = std::function<bool(const char*)>;
        static inline filter DefaultFilter = [](const char*) { return true; };

        watch() noexcept;
        ~watch() noexcept;
        watch(const watch&)            = delete;
        watch& operator=(const watch&) = delete;
        void stop() noexcept;
        void add(const string_type& path) noexcept;
        void set_recursive(bool enable) noexcept;
        bool set_follow_symlinks(bool enable) noexcept;
        bool set_filter(filter f = DefaultFilter) noexcept;
        std::optional<notify> select() noexcept;
        bool listen(async::async& loop, uint64_t id, const string_type& path) noexcept;
        bool changes(batch& out) noexcept;
#if defined(__APPLE__)
        void event_update(const char* paths[], const FSEventStreamEventFlags flags[], size_t n) noexcept;
#endif

    private:
        void enqueue(notify::flag flags, std::string path) noexcept;
        void poll() noexcept;
        bool arm() noexcept;
#if defined(_WIN32)
        friend class task;
        void event_update(task& task, size_t bytes, unsigned long error) noexcept;
#elif defined(__APPLE__)
        bool create_stream(CFArrayRef cf_paths) noexcept;
        void destroy_stream() noexcept;
        void update_stream() noexcept;
#elif defined(__linux__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
        void event_update(void* event) noexcept;
#endif

    private:
        batch m_notify;
        bool m_recursive = true;
        async::async* m_loop = nullptr;
        uint64_t m_id        = 0;
#if defined(_WIN32)
        std::vector<std::unique_ptr<task>> m_tasks;
#elif defined(__APPLE__)
        async::event m_signal;
        bee::mutex m_mutex;
        std::set<std::string> m_paths;
        FSEventStreamRef m_stream;
        dispatch_queue_t m_fsevent_queue;
#elif defined(__linux__) || defined(__FreeBSD__) || defined(__NetBSD__) || defined(__OpenBSD__)
        std::map<int, std::string> m_fd_path;
        int m_inotify_fd;
        bool m_follow_symlinks = false;
        filter m_filter        = DefaultFilter;
#endif
    };
}
