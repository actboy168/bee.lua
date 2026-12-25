#pragma once

#include <bee/thread/wait_event.h>

#include <atomic>
#include <cstdint>
#include <optional>
#include <vector>

namespace bee::task {

    // Embedded in the service. Only the scheduler touches the entry.
    struct timer_entry {
        uint64_t deadline = 0;  // Zero means the entry is outside the heap.
        unsigned id       = 0;
        unsigned index    = 0;

        bool before(const timer_entry *other) const noexcept {
            return deadline < other->deadline || (deadline == other->deadline && id < other->id);
        }
    };

    // The scheduler owns the index. Each service contributes at most one
    // deadline, regardless of how many callbacks it has registered.
    class timer {
    public:
        timer() noexcept;
        void arm(timer_entry &entry, uint64_t deadline);
        unsigned pop_due(uint64_t now);

        std::optional<uint64_t> next_expire_ms() const noexcept;
        void notify() noexcept;
        void wait(int timeout_ms) noexcept;
        uint64_t now_ms() const noexcept;

    private:
        void place(unsigned i, timer_entry *entry) noexcept;
        std::vector<timer_entry *> heap_;

        // Only the next deadline and event are shared with the idle waiter.
        std::atomic<uint64_t> deadline_ { 0 };
        wait_event waiter_;
        const uint64_t init_mono_;
        const uint64_t start_wall_ms_;
    };

}  // namespace bee::task
