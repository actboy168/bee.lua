#pragma once

#include <bee/task/service.h>
#include <bee/utility/dynarray.h>

#include <atomic>
#include <cstdint>
#include <memory>

namespace bee::task {

    inline constexpr uint32_t kMaxService = 65536;

    class service_pool {
    public:
        ~service_pool();

        // Only live() may query another worker's service concurrently.
        bool live(service_id id) const noexcept;
        service *find(service_id id) noexcept;
        bool has_foreground() const noexcept {
            return foreground_count_ != 0;
        }

        service *allocate(const service *parent = nullptr, bool entry = false);
        receipt activate(service &target, service *creator = nullptr);
        void retire(service &s, timer &timers);
        service *fail_next_call(service &s);
        void erase(service &s);

        // Delivery consumes the sender's message only on success.
        receipt deliver(service &from, service &to);
        void release_credit(service_id from) noexcept;

    private:
        // Slots outlive their services. A concurrent lookup only reads the full ID.
        struct slot {
            std::atomic<unsigned> live_id { 0 };
            std::unique_ptr<service> instance;
        };

        bee::dynarray<slot, kMaxService> slots_;
        // Only the scheduler changes the service set and these counters.
        unsigned next_id_          = 1;
        unsigned foreground_count_ = 0;
    };

}  // namespace bee::task
