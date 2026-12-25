#include <Windows.h>
#include <bee/thread/simplethread.h>
#include <bee/win/waitable_timer.h>
#include <process.h>

#include <cerrno>
#include <new>

namespace bee {
    int thread_cpu_count() noexcept {
        const DWORD count = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
        return count > 0 ? static_cast<int>(count) : 1;
    }

    struct simplethread {
        thread_func func;
        void* ud;
    };

    static unsigned __stdcall thread_function(void* args) noexcept {
        simplethread* ptr = static_cast<simplethread*>(args);
        simplethread v    = *ptr;
        delete ptr;
        v.func(v.ud);
        _endthreadex(0);
        return 0;
    }

    thread_handle thread_create(thread_func func, void* ud) noexcept {
        simplethread* thread = new (std::nothrow) simplethread;
        if (!thread) {
            errno = ENOMEM;
            return 0;
        }
        thread->func = func;
        thread->ud   = ud;
        auto handle  = _beginthreadex(NULL, 0, thread_function, (LPVOID)thread, 0, NULL);
        if (handle == 0) {
            const int err = errno ? errno : EAGAIN;
            delete thread;
            errno = err;
            return 0;
        }
        return (thread_handle)handle;
    }

    void thread_wait(thread_handle handle) noexcept {
        HANDLE h = (HANDLE)handle;
        WaitForSingleObject(h, INFINITE);
        CloseHandle(h);
    }

    extern "C" NTSTATUS NTAPI NtSetTimerResolution(ULONG RequestedResolution, BOOLEAN Set, PULONG ActualResolution);

    void thread_sleep(int msec) noexcept {
        if (msec < 0) {
            return;
        }
        bool high_resolution;
        HANDLE timer = win::create_waitable_timer(&high_resolution);
        if (!timer) {
            Sleep(static_cast<DWORD>(msec));
            return;
        }
        ULONG actual_res = 0;
        if (!high_resolution)
            NtSetTimerResolution(10000, TRUE, &actual_res);
        if (win::arm_waitable_timer(timer, msec)) {
            WaitForSingleObject(timer, INFINITE);
        } else {
            Sleep(static_cast<DWORD>(msec));
        }
        CloseHandle(timer);
        if (!high_resolution)
            NtSetTimerResolution(10000, FALSE, &actual_res);
    }

    void thread_yield() noexcept {
        SwitchToThread();
    }
}
