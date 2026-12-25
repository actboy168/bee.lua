#pragma once

namespace bee {
    template <class Mutex>
    class [[nodiscard]] lock_guard {
    public:
        explicit lock_guard(Mutex& m) noexcept
            : mutex_(m) {
            mutex_.lock();
        }

        ~lock_guard() {
            mutex_.unlock();
        }

        lock_guard(const lock_guard&)            = delete;
        lock_guard& operator=(const lock_guard&) = delete;

    private:
        Mutex& mutex_;
    };

    template <class Mutex>
    class [[nodiscard]] try_lock_guard {
    public:
        explicit try_lock_guard(Mutex& m) noexcept
            : mutex_(m.try_lock() ? &m : nullptr) {}

        ~try_lock_guard() {
            if (mutex_)
                mutex_->unlock();
        }

        try_lock_guard(const try_lock_guard&)            = delete;
        try_lock_guard& operator=(const try_lock_guard&) = delete;

        explicit operator bool() const noexcept { return mutex_ != nullptr; }

    private:
        Mutex* mutex_;
    };
}
