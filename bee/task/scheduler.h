#pragma once

#include <bee/task/log_writer.h>
#include <bee/task/message.h>
#include <bee/task/service_pool.h>
#include <bee/task/timer.h>
#include <bee/thread/spinlock.h>
#include <bee/thread/wait_event.h>
#include <bee/utility/dynarray.h>

#include <atomic>
#include <bitset>
#include <cstdint>
#include <optional>
#include <string_view>

namespace bee::task {

    inline constexpr int kMaxWorker = 256;

    struct exit_status {
        int code;
        bool close;
    };

    class scheduler {
        static constexpr int kNoWorker = -1;

        // Only the scheduler publishes jobs or reassigns a ready job.
        // A worker claims ready -> running and publishes running -> done.
        // The scheduler collects done before reusing the slot.
        enum class worker_state { idle,
                                  parked,
                                  ready,
                                  running,
                                  done };

        // Local to one dispatch. A worker absent from all three sets is parked.
        struct worker_states {
            std::bitset<kMaxWorker> idle;
            std::bitset<kMaxWorker> ready;
            std::bitset<kMaxWorker> running;
        };

        struct worker_thread {
            scheduler *sched;
            int worker_id;
            service_id job {};
            std::atomic<worker_state> state { worker_state::idle };
            std::atomic<bool> term_signal { false };
            wait_event trigger;

            bool parked() const noexcept {
                return state.load() == worker_state::parked;
            }

            bool ready() const noexcept {
                return state.load() == worker_state::ready;
            }

            // A stealing scheduler competes with this claim. Read job only
            // after acquiring the slot, even when it was reassigned in between.
            service_id take() noexcept {
                auto expected = worker_state::ready;
                if (ready() && state.compare_exchange_strong(expected, worker_state::running))
                    return job;
                return {};
            }
        };

        // Only the scheduler touches this FIFO. Each service occupies at most one slot.
        class ready_queue {
        public:
            void push(service_id id) noexcept;
            bool pop(service_id &id) noexcept;
            uint32_t size() const noexcept {
                return tail_ - head_;
            }

        private:
            bee::dynarray<service_id, kMaxService> jobs_;
            uint32_t head_ = 0;
            uint32_t tail_ = 0;
        };

        bee::dynarray<worker_thread> workers_;
        // When reserved, the caller occupies the slot after the ordinary workers.
        const int worker_count_;
        // Under dispatch_lock_, ordinary workers at or beyond scan_end_ are parked.
        // Only the scheduler can give them work.
        int scan_end_;
        ready_queue ready_;
        std::atomic<int> waiter_ { kNoWorker };
        bee::spinlock dispatch_lock_;
        message_type startup_ = message_type::request;
        service_id main_ready_ {};
        std::optional<exit_status> exit_;

    public:
        scheduler(int n, bool main, std::string_view source, const char *chunkname);

        // The host keeps the configuration on top of its Lua stack.
        service &create_root(lua_State *L);
        // Zero on success, otherwise the worker creation error (errno).
        int run_workers(service &entry, bool use_main_thread);
        void request_exit(exit_status status) noexcept;
        // Only inspected by the host after all workers have returned.
        std::optional<exit_status> requested_exit() const noexcept {
            return exit_;
        }
        bool started() const noexcept {
            return startup_ == message_type::empty_response || startup_ == message_type::response;
        }
        int worker_count() const noexcept {
            return worker_count_;
        }
        bool has_main_service() const noexcept {
            return workers_.size() > static_cast<std::size_t>(worker_count_);
        }
        bool set_event(service &s, async::event &ev) noexcept;

        const std::string_view service_source;
        const char *const service_chunkname;
        timer timers;
        log_writer logs;
        // Destroy the VMs first. Finalizers can still use events and logs.
        service_pool services;

    private:
        void enqueue(service &s);
        void wakeup_service(service &s);
        void dispatch_message(service &from);
        bool dispatch_operation(service &caller);
        bool dispatch_completed(worker_states &states);
        bool assign_next(worker_thread &worker);
        bool steal_job(worker_thread &worker, const worker_states &states);
        bool dispatch(worker_thread &owner);

        void quit_all_workers();
        void handoff_timer();
        void park(worker_thread &worker);
        void worker_loop(worker_thread &worker) noexcept;
    };

}  // namespace bee::task
