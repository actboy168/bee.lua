#pragma once

#include <bee/thread/spinlock.h>

#include <atomic>
#include <cstdint>

namespace bee::async {

    class async;

    // A single pending notification, even before association. Only set()
    // and associated() may be called from another thread. The source must
    // outlive its senders. Destroy an associated source on the loop thread.
    class event {
        friend class async;

    public:
        event() = default;
        ~event() noexcept;

        bool set() noexcept;
        bool associated() const noexcept {
            return m_owner.load(std::memory_order_relaxed) != nullptr;
        }

    private:
        spinlock m_guard;
        std::atomic<bool> m_pending{ false };
        std::atomic<async*> m_owner{ nullptr };
        uintptr_t m_key = 0;
    };

}  // namespace bee::async
