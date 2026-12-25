#pragma once

#include <bee/thread/atomic_semaphore.h>
#include <bee/thread/spinlock.h>

#include <string_view>

namespace bee::task {

    // Each push appends a whole record. The single consumer reads complete blocks.
    class mpsc_queue {
    public:
        mpsc_queue() noexcept = default;
        ~mpsc_queue() noexcept;

        mpsc_queue(const mpsc_queue &)            = delete;
        mpsc_queue &operator=(const mpsc_queue &) = delete;

        bool try_push(std::string_view record) noexcept;
        // The view is valid until the next call. False means closed and drained.
        bool wait_pop(std::string_view &data) noexcept;
        // Called after the last producer has finished.
        void close() noexcept;

    private:
        struct block;

        bee::atomic_semaphore ready_ { 0 };
        bee::spinlock lock_;
        block *head_    = nullptr;
        block *tail_    = nullptr;
        block *spare_   = nullptr;
        block *current_ = nullptr;
        bool waiting_   = false;
        bool closed_    = false;
    };

}  // namespace bee::task
