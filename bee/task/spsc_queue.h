#pragma once

#include <array>
#include <atomic>
#include <cassert>
#include <cstdint>

namespace bee::task {

    // Fixed-capacity single-producer/single-consumer ring queue.
    // A successful push transfers ownership until pop or destruction.
    template <typename Ptr, uint32_t Capacity>
    class spsc_queue {
        static_assert(Capacity > 0 && (Capacity & (Capacity - 1)) == 0, "Capacity must be a power of two");
        static_assert(Capacity <= (1u << 31), "Capacity is too large");

    public:
        spsc_queue() noexcept = default;
        ~spsc_queue() {
            while (try_pop()) {
            }
        }

        spsc_queue(const spsc_queue &)            = delete;
        spsc_queue &operator=(const spsc_queue &) = delete;

        bool try_push(Ptr &&value) noexcept {
            assert(value);
            const auto tail = tail_.load(std::memory_order_relaxed);
            if (tail - head_.load(std::memory_order_acquire) == Capacity)
                return false;
            buffer_[tail & kMask] = value.release();
            tail_.store(tail + 1, std::memory_order_release);
            return true;
        }

        Ptr try_pop() noexcept {
            const auto head = head_.load(std::memory_order_relaxed);
            if (head == tail_.load(std::memory_order_acquire))
                return nullptr;
            Ptr value { buffer_[head & kMask] };
            head_.store(head + 1, std::memory_order_release);
            return value;
        }

        uint32_t head() const noexcept {
            return head_.load(std::memory_order_acquire);
        }

        uint32_t tail() const noexcept {
            return tail_.load(std::memory_order_acquire);
        }

        uint32_t size() const noexcept {
            return tail() - head();
        }

        bool empty() const noexcept {
            return size() == 0;
        }

    private:
        static constexpr uint32_t kMask = Capacity - 1;

        std::atomic<uint32_t> tail_ { 0 };
        std::atomic<uint32_t> head_ { 0 };

        // Only occupied slots own objects. Avoid initializing unused slots.
        alignas(64) std::array<typename Ptr::pointer, Capacity> buffer_;
    };

}  // namespace bee::task
