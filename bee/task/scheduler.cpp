#include <bee/task/scheduler.h>
#include <bee/thread/lock.h>
#include <bee/time.h>

#include <array>
#include <cassert>
#include <utility>

namespace bee::task {

    void
    scheduler::ready_queue::push(service_id id) noexcept {
        assert(id && size() < kMaxService);
        jobs_[tail_++ % kMaxService] = id;
    }

    bool
    scheduler::ready_queue::pop(service_id &id) noexcept {
        if (head_ == tail_)
            return false;
        id = jobs_[head_++ % kMaxService];
        return true;
    }

    scheduler::scheduler(int n, bool main, std::string_view source, const char *chunkname)
        : workers_(n + main)
        , worker_count_(n)
        , scan_end_(n)
        , service_source(source)
        , service_chunkname(chunkname) {
        for (int i = 0; i < n + main; ++i) {
            workers_[i].sched     = this;
            workers_[i].worker_id = i;
        }
    }

    bool
    scheduler::set_event(service &s, async::event &ev) noexcept {
        // Publish under the same lock that serializes dispatch and shutdown.
        const bee::lock_guard guard(dispatch_lock_);
        return s.set_event(ev);
    }

    void
    scheduler::enqueue(service &s) {
        if (s.main_thread)
            main_ready_ = s.id;
        else
            ready_.push(s.id);
    }

    void
    scheduler::wakeup_service(service &s) {
        if (s.wakeup())
            enqueue(s);
    }

    void
    scheduler::dispatch_message(service &from) {
        auto &request     = from.request;
        auto &msg         = request.out;
        auto *to          = services.find(request.target);
        const auto result = to ? services.deliver(from, *to) : receipt::dead;
        if (result == receipt::accepted) {
            wakeup_service(*to);
        } else if (request.target.value == kServiceIdHost && from.id.value == kServiceIdRoot &&
                   startup_ == message_type::request && msg->session == kHostSession && msg->type != message_type::request) {
            // The host has exactly one outstanding RPC, the root's initialization.
            startup_ = msg->type;
            msg.reset();
        } else if (!request.runnable && msg->type != message_type::request) {
            // A failed reply alone must not wake an idle service.
            msg.reset();
        } else {
            // Leave rejected messages with their sender until the next resume.
            request.result = result;
        }
    }

    // Allocation keeps the packed init RPC in the creator's outbox.
    // Activation submits it with the same wakeup rules as a regular RPC.
    bool
    scheduler::dispatch_operation(service &caller) {
        auto &request = caller.request;
        switch (request.op) {
        case service_op::none:
            if (request.out)
                dispatch_message(caller);
            return request.runnable || request.result != receipt::accepted;
        case service_op::allocate:
        case service_op::allocate_foreground: {
            auto *child    = services.allocate(&caller, request.op == service_op::allocate_foreground);
            request.target = child ? child->id : service_id {};
            // Only a successful load_service can commit the allocation.
            request.op = child ? service_op::rollback : service_op::none;
            if (!child)
                request.out.reset();
            return true;
        }
        case service_op::activate: {
            auto &child    = *services.find(request.target);
            request.result = services.activate(child, &caller);
            request.op     = service_op::none;
            if (request.result == receipt::accepted)
                wakeup_service(child);
            else
                services.erase(child);
            return request.runnable || request.result != receipt::accepted;
        }
        case service_op::rollback:
            request.out.reset();
            services.erase(*services.find(request.target));
            break;
        }
        request.op = service_op::none;
        return true;
    }

    // Return all sender credits before delivering any messages in this batch.
    bool
    scheduler::dispatch_completed(worker_states &states) {
        std::array<service *, kMaxWorker + 1> jobs;
        auto end = jobs.begin();
        const auto collect = [&](worker_thread &worker) {
            worker.state.store(worker_state::idle, std::memory_order_relaxed);
            const auto id = worker.job;
            auto *s       = services.find(id);
            if (id.value == kServiceIdRoot && s->status() == service_status::exiting)
                return false;
            if (auto from = std::exchange(s->request.consumed, {}))
                services.release_credit(from);
            *end++ = s;
            return true;
        };
        int next_end = 0;
        for (int i = 0; i < scan_end_; ++i) {
            auto &worker     = workers_[i];
            const auto state = worker.state.load(std::memory_order_acquire);
            if (state == worker_state::parked)
                continue;
            next_end = i + 1;
            if (state == worker_state::ready) {
                states.ready[i] = true;
                continue;
            }
            if (state == worker_state::running) {
                states.running[i] = true;
                continue;
            }
            // A completed slot becomes idle in this same dispatch.
            states.idle[i] = true;
            if (state == worker_state::done && !collect(worker))
                return false;
        }
        scan_end_ = next_end;
        if (has_main_service()) {
            auto &main = workers_[worker_count_];
            if (main.state.load(std::memory_order_acquire) == worker_state::done)
                collect(main);
        }

        for (auto it = jobs.begin(); it != end; ++it) {
            auto &s           = **it;
            const auto status = s.status();
            if (status == service_status::exiting) {
                // Fail outstanding calls before any finalizer can block.
                // Keep the slot for the VM's last turn.
                services.retire(s, timers);
                while (auto *caller = services.fail_next_call(s))
                    wakeup_service(*caller);
                enqueue(s);
            } else if (status == service_status::dead) {
                services.erase(s);
            } else {
                assert(status == service_status::active);
                const bool resume = dispatch_operation(s);
                s.update_timer(timers);
                if (!resume && !s.has_message())
                    s.mark_idle();
                else
                    enqueue(s);
            }
        }
        return startup_ == message_type::request || (started() && services.has_foreground());
    }

    bool
    scheduler::assign_next(worker_thread &worker) {
        if (!ready_.pop(worker.job))
            return false;
        if (worker.worker_id >= scan_end_)
            scan_end_ = worker.worker_id + 1;
        worker.state.store(worker_state::ready, std::memory_order_release);
        return true;
    }

    bool
    scheduler::steal_job(worker_thread &worker, const worker_states &states) {
        if (states.ready.none())
            return false;
        // Recheck only ready candidates to avoid a costly CAS on jobs
        // claimed since the initial scan.
        for (int i = 0; i < scan_end_; ++i) {
            if (!states.ready[i])
                continue;
            auto &other   = workers_[i];
            auto expected = worker_state::ready;
            if (other.ready() && other.state.compare_exchange_strong(expected, worker_state::idle)) {
                worker.job = other.job;
                worker.state.store(worker_state::ready, std::memory_order_release);
                return true;
            }
        }
        return false;
    }

    // The first request wins, including during the root's startup RPC.
    void
    scheduler::request_exit(exit_status status) noexcept {
        const bee::lock_guard guard(dispatch_lock_);
        if (!exit_)
            exit_ = status;
    }

    // Return whether the owner has a job. Under dispatch_lock_, idle and
    // parked slots remain available until this scheduler assigns them.
    bool
    scheduler::dispatch(worker_thread &owner) {
        worker_states states;
        if (exit_ || !dispatch_completed(states)) {
            quit_all_workers();
            return false;
        }

        const int waiter = waiter_.load();
        // If every worker is busy the next scheduler also checks deadlines.
        if (waiter == kNoWorker || waiter == owner.worker_id) {
            const auto timeout = timers.next_expire_ms();
            if (timeout && *timeout == 0) {
                const auto now = bee::time::monotonic_ms();
                while (const service_id id { timers.pop_due(now) }) {
                    auto &s = *services.find(id);
                    s.timer_expired();
                    wakeup_service(s);
                }
            }
        }
        const auto notify = [&](worker_thread &worker) {
            if (worker.worker_id == waiter)
                timers.notify();
            else
                worker.trigger.notify();
        };
        if (main_ready_) {
            auto &main = workers_[worker_count_];
            const bool parked = main.parked();
            main.job = std::exchange(main_ready_, {});
            main.state.store(worker_state::ready, std::memory_order_release);
            if (parked && &owner != &main)
                notify(main);
        }
        // The main worker still dispatches ordinary work, but cannot claim it.
        const bool on_main  = owner.worker_id == worker_count_;
        const bool assigned = !on_main && states.ready[owner.worker_id];
        const auto keep     = on_main || assigned ? 0u : 1u;
        for (int i = 0; i < worker_count() && ready_.size() > keep; ++i) {
            if (i == owner.worker_id || states.ready[i] || states.running[i])
                continue;
            auto &worker = workers_[i];
            assign_next(worker);
            if (!states.idle[i])
                notify(worker);
        }
        if (on_main)
            return owner.ready();
        if (assigned || assign_next(owner))
            return true;
        // The timer waiter dispatches due work without stealing.
        return states.idle[owner.worker_id] && steal_job(owner, states);
    }

}  // namespace bee::task
