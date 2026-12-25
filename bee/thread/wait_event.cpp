#include <bee/thread/wait_event.h>

#include <bee/time.h>

#if defined(_WIN32)
#    include <bee/win/waitable_timer.h>
#endif

namespace bee {

    void
    wait_event::wait_timed(int timeout_ms) noexcept {
#if defined(_WIN32)
        // An event used only for indefinite waits needs no handles.
        if (event_ || open_timer())
            return wait_on_timer(timeout_ms);
#endif
        if (!try_sleep(sleeping))
            return;
        int ctx                 = 0;
        const uint64_t deadline = bee::time::monotonic_ms() + static_cast<uint64_t>(timeout_ms);
        while (phase_.load(std::memory_order_relaxed) == sleeping) {
            const uint64_t now = bee::time::monotonic_ms();
            if (now >= deadline)
                break;
            bee::atomic_sync::wait(ctx, raw(), sleeping, static_cast<int>(deadline - now));
        }
    }

#if defined(_WIN32)
    bool
    wait_event::open_timer() noexcept {
        event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!event_)
            return false;
        timer_ = win::create_waitable_timer();
        return true;
    }

    wait_event::~wait_event() {
        if (timer_)
            CloseHandle(timer_);
        if (event_)
            CloseHandle(event_);
    }

    void
    wait_event::wake_timed() noexcept {
        SetEvent(event_);
    }

    void
    wait_event::wait_on_timer(int timeout_ms) noexcept {
        // A short handoff may finish before we need to arm a kernel timer.
        for (int i = 0; i < 64 && phase_.load(std::memory_order_relaxed) == idle; ++i)
            bee::cpu_relax();
        if (!try_sleep(timed))
            return;

        if (timer_ && win::arm_waitable_timer(timer_, timeout_ms)) {
            HANDLE handles[2] = { event_, timer_ };
            // A one-shot timer is already inactive when it expires.
            if (WaitForMultipleObjects(2, handles, FALSE, INFINITE) != WAIT_OBJECT_0 + 1)
                CancelWaitableTimer(timer_);
            return;
        }
        WaitForSingleObject(event_, static_cast<DWORD>(timeout_ms));
    }
#endif

}  // namespace bee
