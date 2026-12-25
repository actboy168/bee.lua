#pragma once

#include <bee/thread/atomic_semaphore.h>

namespace bee {
    class mutex {
    public:
        void lock() noexcept { ready_.acquire(); }
        bool try_lock() noexcept { return ready_.try_acquire(); }
        void unlock() noexcept { ready_.release(); }

    private:
        atomic_semaphore ready_ { 1 };
    };
}
