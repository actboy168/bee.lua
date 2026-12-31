#pragma once

#include <bee/async/event.h>
#include <bee/task/message.h>
#include <bee/task/spsc_queue.h>
#include <bee/task/timer.h>
#include <bee/utility/flatmap.h>

#include <atomic>
#include <cstdint>
#include <memory>
#include <queue>
#include <vector>

struct lua_State;

namespace bee::task {

    inline constexpr unsigned kServiceIdHost = 0;
    inline constexpr unsigned kServiceIdRoot = 1;
    inline constexpr session_t kHostSession  = 1;

    enum class service_status {
        uninitialized,
        active,
        exiting,
        dead,
    };

    enum class receipt : unsigned char { accepted = 0,
                                         dead     = 1,
                                         busy     = 2 };

    // The worker and scheduler take turns owning this request. Only one
    // operation can be in progress because it suspends the entire VM.
    enum class service_op { none,
                            wait_receipt,
                            allocate,
                            allocate_foreground,
                            activate,
                            rollback };
    struct service_request {
        service_op op {};
        service_id target {};
        message::ptr out;
        receipt result {};
        bool runnable = false;
        service_id consumed {};
    };

    class scheduler;

    class service {
    public:
        const service_id id;
        bool main_thread = false;
        // The scheduler and worker hand off the request and VM via ready/done.
        service_request request;

        service_status status() const noexcept {
            return status_;
        }

        // Only the owning worker runs the VM and consumes its inbox.
        bool init(scheduler &sched, lua_State *from);
        void resume();
        int recv_message(lua_State *L);
        bool add_timer(session_t session, unsigned delay_ms, bool immediate);
        void cancel_timers(lua_State *L);

        // The scheduler serializes event access and changes to the ready queue.
        bool wakeup() noexcept;
        void mark_idle() noexcept {
            idle_ = true;
        }
        bool has_message() const noexcept {
            return !inbox_.empty() || !timer_replies_.empty();
        }
        bool set_event(async::event &ev) noexcept;
        void interrupt() noexcept;
        void update_timer(timer &timers);
        void timer_expired();

    private:
        friend class service_pool;
        service(service_id address, bool foreground, std::atomic<unsigned> &live_id) noexcept;

        bool has_room(unsigned count = 1) const noexcept {
            return inbox_.size() + reserved_.size() + count <= kQueueCapacity;
        }
        void post_alarm();
        bool cancel_timer(session_t session) noexcept;
        void enqueue(message::ptr &&msg) noexcept;

        struct close_vm {
            void operator()(lua_State *L) const noexcept;
        };

        struct alarm {
            uint64_t deadline;
            uint64_t sequence;
            session_t session;
            bool operator<(const alarm &other) const noexcept;
        };

        struct timer_reply {
            uint32_t after;
            session_t session;
            service_id from;
        };

        struct pending_sessions {
            session_t first = 0;
            bee::flatset<session_t> others;

            bool insert(session_t session);
            void erase(session_t session);
        };

        // Owned by the caller's session map and linked into the callee's list.
        struct reservation {
            service *caller;
            service *callee;
            session_t session;
            reservation **prev = nullptr;
            reservation *next  = nullptr;

            reservation(service *from, service *to, session_t session) noexcept;
            reservation(reservation &&other) noexcept;
            void link(reservation **position, reservation *successor) noexcept;
            void unlink() noexcept;
        };

        static constexpr uint32_t kQueueCapacity = 4096;
        const bool foreground_;
        service_status status_ = service_status::uninitialized;
        bool received_         = false;
        // The slot outlives this VM. Withdraw its ID as soon as resume exits.
        std::atomic<unsigned> &live_id_;
        std::unique_ptr<lua_State, close_vm> vm_;
        lua_State *reporter_ = nullptr;  // pinned below the service entry frame
        int nargs_ = 0;
        spsc_queue<message::ptr, kQueueCapacity> inbox_;

        // Only the scheduler touches idle, inflight and the intrusive caller list.
        bool idle_            = true;
        bool interrupted_     = false;
        uint32_t inflight_    = 0;
        reservation *callers_ = nullptr;
        timer_entry wakeup_;

        // The scheduler can access alarms only while the worker has yielded or the service is idle.
        uint64_t sequence_ = 0;
        std::vector<alarm> alarms_;
        session_t immediate_ = 0;
        std::queue<timer_reply> timer_replies_;

        // Only the owner changes pending. The scheduler matches replies against
        // reserved even while the caller is running.
        pending_sessions pending_;
        bee::flatmap<session_t, reservation> reserved_;
        // The scheduler lock protects this pointer. The VM owns the event.
        async::event *event_ = nullptr;
    };

}  // namespace bee::task
