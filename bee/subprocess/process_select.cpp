#include <bee/subprocess.h>
#include <bee/subprocess/process_select.h>

#if defined(_WIN32)
#    include <Windows.h>
#else
#    include <bee/thread/simplethread.h>
#    include <bee/time.h>
#    include <errno.h>
#    include <signal.h>
#    include <sys/wait.h>
#    if defined(__linux__)
#        include <bee/utility/dynarray.h>
#        include <poll.h>
#        include <sys/syscall.h>
#        include <unistd.h>
#    endif
#endif

namespace bee::subprocess {
#if defined(__linux__) && defined(SYS_pidfd_open)
    // Only pidfds can be passed to poll. Fall back to waitid if the running
    // kernel lacks pidfd_open or a descriptor cannot be obtained.
    static int poll_children(const span<process_handle>& set, int timeout) noexcept {
        dynarray<pollfd> fds(set.size());
        nfds_t count = 0;
        for (auto pid : set) {
            const int fd = static_cast<int>(::syscall(SYS_pidfd_open, pid, 0));
            if (fd < 0) {
                break;
            }
            fds[count++] = { fd, POLLIN, 0 };
        }
        const int result = count == set.size() ? ::poll(fds.data(), count, timeout) : -1;
        for (nfds_t i = 0; i < count; ++i) {
            ::close(fds[i].fd);
        }
        return result;
    }
#endif

    status process_select(const span<process_handle>& set, int timeout) noexcept {
#if defined(_WIN32)
        if (set.size() >= MAXIMUM_WAIT_OBJECTS) {
            SetLastError(ERROR_INVALID_PARAMETER);
            return status::failed;
        }
        DWORD nfds = (DWORD)set.size();
        DWORD ret  = WaitForMultipleObjects(nfds, set.data(), FALSE, (timeout < 0) ? INFINITE : static_cast<DWORD>(timeout));
        if (ret == WAIT_TIMEOUT) {
            return status::timeout;
        }
        if (ret < WAIT_OBJECT_0 || ret > (WAIT_OBJECT_0 + nfds - 1)) {
            return status::failed;
        }
        return status::success;
#else
        if (set.size() == 0) {
            errno = EINVAL;
            return status::failed;
        }
        const auto start = bee::time::monotonic_ms();
        const bool block = set.size() == 1 && timeout < 0;
#    if defined(__linux__) && defined(SYS_pidfd_open)
        if (!block && timeout != 0) {
            const int result = poll_children(set, timeout);
            if (result >= 0) {
                return result == 0 ? status::timeout : status::success;
            }
        }
#    endif
        // Leave the exit status for process::wait(). Only a single untimed
        // wait can block on one PID without missing another child's exit.
        const int flags = WEXITED | WNOWAIT | (block ? 0 : WNOHANG);
        for (;;) {
            for (auto pid : set) {
                siginfo_t info{};
                if (::waitid(P_PID, pid, &info, flags) == 0) {
                    if (info.si_pid != 0) {
                        return status::success;
                    }
                } else if (errno == ECHILD) {
                    // is_running() may already have collected this child.
                    return status::success;
                } else if (errno != EINTR) {
                    return status::failed;
                }
            }
            if (timeout >= 0 && bee::time::monotonic_ms() - start >= static_cast<uint64_t>(timeout)) {
                return status::timeout;
            }
            bee::thread_sleep(1);
        }
#endif
    }
}
