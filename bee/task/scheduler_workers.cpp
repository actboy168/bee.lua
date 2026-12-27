#include <bee/task/scheduler.h>
#include <bee/thread/lock.h>
#include <bee/thread/setname.h>
#include <bee/thread/simplethread.h>

#include <cerrno>
#include <cstdio>

namespace bee::task {

    void
    scheduler::quit_all_workers() {
        for (auto &worker : workers_) {
            worker.term_signal = true;
            worker.trigger.notify();
            // Only the scheduler writes job. An idle worker can retain a stale ID.
            if (auto *s = services.find(worker.job))
                s->interrupt();
        }
        timers.notify();
    }

    // The scheduler serializes changes to the waiter. Only the old
    // waiter can hand off the shared wait event, after leaving wait().
    void
    scheduler::handoff_timer() {
        int next = kNoWorker;
        for (auto it = workers_.rbegin(); it != workers_.rend(); ++it) {
            if (it->parked()) {
                next = it->worker_id;
                break;
            }
        }
        waiter_.store(next);
        if (next != kNoWorker)
            workers_[next].trigger.notify();
    }

    void
    scheduler::park(worker_thread &worker) {
        while (!worker.term_signal) {
            // Check state first. A parked worker can become the waiter
            // and receive a job before it observes either wakeup.
            const bool parked = worker.parked();
            if (waiter_.load() != worker.worker_id) {
                if (!parked)
                    return;
                // Assignment, timer handoff and shutdown all notify this worker.
                worker.trigger.wait();
                continue;
            }
            if (parked) {
                auto timeout = timers.next_expire_ms();
                if (!timeout || *timeout > 0) {
                    if (worker.parked() && !worker.term_signal)
                        timers.wait(timeout ? static_cast<int>(*timeout) : -1);
                    continue;
                }
            }
            const bee::try_lock_guard guard(dispatch_lock_);
            if (!guard) {
                bee::thread_yield();
                continue;
            }
            if (!worker.parked() || dispatch(worker))
                handoff_timer();
        }
    }

    void
    scheduler::worker_loop(worker_thread &worker) noexcept {
        while (!worker.term_signal) {
            if (const auto id = worker.take()) {
                services.find(id)->resume();
                worker.state.store(worker_state::done, std::memory_order_release);
                continue;
            }
            // Another scheduler may assign us a job while it holds the lock.
            {
                const bee::try_lock_guard guard(dispatch_lock_);
                if (!guard) {
                    bee::thread_yield();
                    continue;
                }
                if (dispatch(worker))
                    continue;
                worker.state.store(worker_state::parked);
                if (waiter_.load() == kNoWorker)
                    waiter_.store(worker.worker_id);
            }
            park(worker);
        }
    }

    int
    scheduler::run_workers(service &entry, bool use_main_thread) {
        const auto entrypoint = [](void *ud) noexcept {
            auto &worker = *static_cast<worker_thread *>(ud);
#if !defined(NDEBUG)
            char name[32];
            std::snprintf(name, sizeof(name), "bee.task!%02d", worker.worker_id);
            bee::thread_setname(name);
#endif
            worker.sched->worker_loop(worker);
        };

        const std::size_t first = use_main_thread && !has_main_service() ? 1 : 0;
        bee::dynarray<bee::thread_handle> threads(worker_count() - first);
        std::size_t created = 0;
        for (; created < threads.size(); ++created) {
            threads[created] = bee::thread_create(entrypoint, &workers_[created + first]);
            if (!threads[created])
                break;
        }

        // Other workers can already be parked. Publish root only once the pool is complete.
        const int error = created == threads.size() ? 0 : errno;
        {
            const bee::lock_guard guard(dispatch_lock_);
            if (error) {
                quit_all_workers();
            } else {
                wakeup_service(entry);
                // Without the caller, every worker may already be asleep.
                if (const int waiter = waiter_.load(); !use_main_thread && waiter != kNoWorker) {
                    assign_next(workers_[waiter]);
                    timers.notify();
                }
            }
        }
        if (!error && use_main_thread)
            worker_loop(workers_[has_main_service() ? worker_count_ : 0]);

        for (std::size_t i = 0; i < created; ++i)
            bee::thread_wait(threads[i]);
        return error;
    }

}  // namespace bee::task
