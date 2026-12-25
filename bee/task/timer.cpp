#include <bee/task/timer.h>
#include <bee/time.h>

#include <cassert>

namespace bee::task {

    timer::timer() noexcept
        : init_mono_(bee::time::monotonic_ms())
        , start_wall_ms_(bee::time::wall_ms()) {
    }

    void
    timer::place(unsigned i, timer_entry *entry) noexcept {
        // Fill the hole from above or below. Every moved entry must keep
        // its own index so cancellation never needs a search.
        auto put = [this](unsigned pos, timer_entry *e) {
            heap_[pos] = e;
            e->index   = pos;
        };
        const unsigned start = i;
        while (i > 0) {
            const unsigned parent = (i - 1) / 2;
            if (!entry->before(heap_[parent]))
                break;
            put(i, heap_[parent]);
            i = parent;
        }
        if (i == start) {
            for (unsigned child = 2 * i + 1; child < heap_.size(); child = 2 * i + 1) {
                if (child + 1 < heap_.size() && heap_[child + 1]->before(heap_[child]))
                    ++child;
                if (!heap_[child]->before(entry))
                    break;
                put(i, heap_[child]);
                i = child;
            }
        }
        put(i, entry);
    }

    void
    timer::arm(timer_entry &entry, uint64_t deadline) {
        if (entry.deadline == deadline)
            return;
        if (!entry.deadline) {
            heap_.push_back(&entry);
            entry.index = static_cast<unsigned>(heap_.size() - 1);
        } else {
            assert(entry.index < heap_.size() && heap_[entry.index] == &entry);
        }
        entry.deadline = deadline;
        if (deadline) {
            place(entry.index, &entry);
        } else {
            auto *last = heap_.back();
            heap_.pop_back();
            if (last != &entry)
                place(entry.index, last);
        }
        const auto next = heap_.empty() ? 0 : heap_.front()->deadline;
        const auto prev = deadline_.exchange(next);
        // An earlier deadline must interrupt a longer or indefinite wait.
        if (next && (!prev || next < prev))
            notify();
    }

    unsigned
    timer::pop_due(uint64_t now) {
        if (heap_.empty() || heap_.front()->deadline > now)
            return 0;
        auto &entry = *heap_.front();
        arm(entry, 0);
        return entry.id;
    }

    std::optional<uint64_t>
    timer::next_expire_ms() const noexcept {
        const uint64_t next = deadline_.load(std::memory_order_acquire);
        if (!next)
            return std::nullopt;
        const uint64_t now = bee::time::monotonic_ms();
        return next <= now ? 0 : next - now;
    }

    void
    timer::notify() noexcept {
        waiter_.notify();
    }

    void
    timer::wait(int timeout_ms) noexcept {
        waiter_.wait(timeout_ms);
    }

    uint64_t
    timer::now_ms() const noexcept {
        const uint64_t now = bee::time::monotonic_ms();
        return start_wall_ms_ + (now >= init_mono_ ? now - init_mono_ : 0);
    }

}  // namespace bee::task
