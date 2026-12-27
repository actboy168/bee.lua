#if defined(__NetBSD__) && !defined(_NETBSD_SOURCE)
#    define _NETBSD_SOURCE 1
#endif

#include <bee/task/log_writer.h>
#include <bee/thread/setname.h>

#if defined(_WIN32)
#    include <bee/win/console.h>
#else
#    include <cerrno>
#    include <fcntl.h>
#    include <signal.h>
#    include <unistd.h>
#endif

namespace bee::task {

#if !defined(_WIN32)
    // Suppress SIGPIPE when the log thread writes to a disconnected stdout.
    static void
    setup_stdout_sigpipe() noexcept {
#if defined(F_SETNOSIGPIPE)
        // A per-fd switch keeps the signal from being raised at all, so a
        // process-directed SIGPIPE cannot reach another unblocked thread.
        if (::fcntl(STDOUT_FILENO, F_SETNOSIGPIPE, 1) == 0)
            return;
#elif defined(O_NOSIGPIPE)
        const int flags = ::fcntl(STDOUT_FILENO, F_GETFL);
        if (flags >= 0 && ::fcntl(STDOUT_FILENO, F_SETFL, flags | O_NOSIGPIPE) == 0)
            return;
#endif
        // Fallback where the descriptor cannot disable SIGPIPE.
        sigset_t signals;
        sigemptyset(&signals);
        sigaddset(&signals, SIGPIPE);
        pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    }
#endif

    bool
    log_writer::start() noexcept {
        if (thread_)
            return false;
        thread_ = bee::thread_create([](void *ud) noexcept {
#if !defined(NDEBUG)
            bee::thread_setname("bee.task!log");
#endif
#if !defined(_WIN32)
            setup_stdout_sigpipe();
#endif
            static_cast<log_writer *>(ud)->run();
        },
                                     this);
        return thread_ != nullptr;
    }

    log_writer::~log_writer() noexcept {
        if (!thread_)
            return;
        // All workers and service VM finalizers have finished by now.
        queue_.close();
        bee::thread_wait(thread_);
    }

    void
    log_writer::run() noexcept {
#if defined(_WIN32)
        HANDLE out = nullptr;
        bool console = false;
#endif
        std::string_view text;
        while (queue_.wait_pop(text)) {
#if defined(_WIN32)
            const HANDLE current = GetStdHandle(STD_OUTPUT_HANDLE);
            if (!current || current == INVALID_HANDLE_VALUE)
                continue;
            if (current != out) {
                out = current;
                DWORD mode;
                console = GetConsoleMode(out, &mode) != 0;
            }
            if (console) {
                win::write_console_utf8(out, text);
                continue;
            }
#endif
            // Keep failed writes out of the stdio buffer flushed at process exit.
            while (!text.empty()) {
#if defined(_WIN32)
                const DWORD size = text.size() < MAXDWORD ? static_cast<DWORD>(text.size()) : MAXDWORD;
                DWORD n;
                if (!WriteFile(out, text.data(), size, &n, nullptr) || n == 0)
                    break;
#else
                const auto n = ::write(STDOUT_FILENO, text.data(), text.size());
                if (n < 0 && errno == EINTR)
                    continue;
                if (n <= 0)
                    break;
#endif
                text.remove_prefix(static_cast<size_t>(n));
            }
        }
    }

}  // namespace bee::task
