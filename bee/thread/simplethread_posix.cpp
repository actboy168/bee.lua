#include <bee/thread/simplethread.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#    include <sys/sysctl.h>
#endif

#include <cassert>
#include <cstdlib>
#include <new>

namespace bee {
    int thread_cpu_count() noexcept {
#if defined(__APPLE__)
        int count   = 0;
        size_t size = sizeof(count);
        if (sysctlbyname("hw.logicalcpu", &count, &size, nullptr, 0) == 0 && count > 0)
            return count;
        size = sizeof(count);
        if (sysctlbyname("hw.ncpu", &count, &size, nullptr, 0) == 0 && count > 0)
            return count;
#endif
        const long n = sysconf(_SC_NPROCESSORS_ONLN);
        return n > 0 ? static_cast<int>(n) : 1;
    }

    struct simplethread {
        thread_func func;
        void* ud;
    };

    static void* thread_function(void* args) noexcept {
        simplethread* ptr = static_cast<simplethread*>(args);
        simplethread v    = *ptr;
        delete ptr;
        v.func(v.ud);
        return NULL;
    }

    thread_handle thread_create(thread_func func, void* ud) noexcept {
        simplethread* thread = new (std::nothrow) simplethread;
        if (!thread) {
            errno = ENOMEM;
            return 0;
        }
        thread->func = func;
        thread->ud   = ud;
        pthread_t id;
        int ret = pthread_create(&id, NULL, thread_function, thread);
        if (ret != 0) {
            delete thread;
            errno = ret;
            return 0;
        }
        return (thread_handle)id;
    }

    void thread_wait(thread_handle handle) noexcept {
        pthread_t pid = (pthread_t)handle;
        pthread_join(pid, NULL);
    }

    void thread_sleep(int msec) noexcept {
        struct timespec timeout;
        int rc;
        timeout.tv_sec  = msec / 1000;
        timeout.tv_nsec = (msec % 1000) * 1000 * 1000;
        do
            rc = nanosleep(&timeout, &timeout);
        while (rc == -1 && errno == EINTR);
        assert(rc == 0);
    }

    void thread_yield() noexcept {
        sched_yield();
    }
}
