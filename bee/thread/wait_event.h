#pragma once

#include <bee/thread/atomic_sync.h>
#include <bee/thread/spinlock.h>

#include <atomic>

namespace bee {

    // One waiter at a time. Notifications coalesce, including before wait().
    class wait_event {
    public:
        wait_event() noexcept = default;
#if defined(_WIN32)
        ~wait_event();
#endif

        wait_event(const wait_event &)            = delete;
        wait_event &operator=(const wait_event &) = delete;

        void notify() noexcept {
            const auto previous = phase_.exchange(pending, std::memory_order_acq_rel);
            if (previous == sleeping)
                bee::atomic_sync::wake(raw(), false);
#if defined(_WIN32)
            else if (previous == timed)
                wake_timed();
#endif
        }

        void wait() noexcept {
            if (!poll() && try_sleep(sleeping)) {
                int ctx = 0;
                while (phase_.load(std::memory_order_relaxed) == sleeping)
                    bee::atomic_sync::wait(ctx, raw(), sleeping);
            }
            finish_wait();
        }

        // A negative timeout waits indefinitely; zero consumes a pending notification.
        void wait(int timeout_ms) noexcept {
            if (timeout_ms < 0)
                return wait();
            if (timeout_ms > 0 && phase_.load(std::memory_order_relaxed) == idle)
                wait_timed(timeout_ms);
            finish_wait();
        }

    private:
        using value                     = bee::atomic_sync::value_type;
        static constexpr value idle     = 0;
        static constexpr value pending  = 1;
        static constexpr value sleeping = 2;

        void wait_timed(int timeout_ms) noexcept;

        bool try_sleep(value mode) noexcept {
            value expected = idle;
            return phase_.compare_exchange_strong(expected, mode, std::memory_order_release);
        }

        void finish_wait() noexcept {
            // The waiter rechecks work and deadlines on return, including when
            // a notification races with a timeout. A later notify stays pending.
            phase_.exchange(idle, std::memory_order_acquire);
        }

        // After four misses, skip polling for the rest of this 32-wait cycle.
        bool poll() noexcept {
            if (misses_ < 4) {
                for (int i = 0; i < 512; ++i) {
                    if (phase_.load(std::memory_order_relaxed) == pending) {
                        misses_ = 0;
                        return true;
                    }
                    bee::cpu_relax();
                }
            }
            misses_ = (misses_ + 1) % 32;
            return false;
        }

        const value *raw() const noexcept {
            return reinterpret_cast<const value *>(&phase_);
        }

        std::atomic<value> phase_ { idle };
        unsigned misses_ = 0;  // Only the current waiter accesses this.

#if defined(_WIN32)
        // Publishing this phase also publishes the lazily created event handle.
        static constexpr value timed = 3;
        bool open_timer() noexcept;
        void wait_on_timer(int timeout_ms) noexcept;
        void wake_timed() noexcept;
        void *event_ = nullptr;
        void *timer_ = nullptr;
#endif
    };

}  // namespace bee
