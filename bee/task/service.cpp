#include <bee/task/service.h>
#include <bee/time.h>

#include <cassert>
#include <cstdlib>
#include <utility>

namespace bee::task {

    service::service(service_id address, bool foreground, std::atomic<unsigned> &live_id) noexcept
        : id(address)
        , foreground_(foreground)
        , live_id_(live_id) {
        wakeup_.id = id.value;
    }

    bool
    service::alarm::operator<(const alarm &other) const noexcept {
        if (deadline != other.deadline)
            return deadline > other.deadline;
        return sequence > other.sequence;
    }

    service::reservation::reservation(service *from, service *to, session_t session) noexcept
        : caller(from)
        , callee(to)
        , session(session) {
    }

    // A flatmap can move a live reservation on insertion, erasure or
    // growth. Its neighbours must follow the node to its new address.
    service::reservation::reservation(reservation &&other) noexcept
        : reservation(other.caller, other.callee, other.session) {
        if (other.prev) {
            link(other.prev, other.next);
            other.prev = nullptr;
        }
    }

    void
    service::reservation::link(reservation **position, reservation *successor) noexcept {
        prev  = position;
        next  = successor;
        *prev = this;
        if (next)
            next->prev = &next;
    }

    void
    service::reservation::unlink() noexcept {
        assert(prev && *prev == this);
        *prev = next;
        if (next)
            next->prev = prev;
        prev = nullptr;
    }

    // Keep the common single outstanding call inline. A session remains
    // in use until the caller consumes its response or timer.
    bool
    service::pending_sessions::insert(session_t session) {
        assert(session != 0);
        if (!first && others.empty()) {
            first = session;
            return true;
        }
        return first != session && others.insert(session);
    }

    void
    service::pending_sessions::erase(session_t session) {
        if (first == session) {
            first = 0;
        } else {
            const bool erased = others.erase(session);
            (void)erased;
            assert(erased);
        }
    }

    // Timer registration and inbound delivery may race for the last slot.
    // Acquiring a returned slot must also observe the consumer's head advance.
    bool
    service::claim() noexcept {
        auto n = occupied_.load(std::memory_order_relaxed);
        while (n < kQueueCapacity) {
            if (occupied_.compare_exchange_weak(n, n + 1, std::memory_order_acquire, std::memory_order_relaxed))
                return true;
        }
        return false;
    }

    // The scheduler is the sole producer. Admission already accounted for
    // this slot and the consumer can only make more room.
    void
    service::enqueue(message::ptr &&msg) noexcept {
        if (!msg || !inbox_.try_push(std::move(msg)))
            std::abort();
    }

    message::ptr
    service::pop_message() {
        if (received_)
            return nullptr;
        auto m = inbox_.try_pop();
        if (!m)
            return nullptr;
        received_ = true;
        occupied_.fetch_sub(1, std::memory_order_release);
        if (m->type == message_type::request)
            request.consumed = m->from;
        else
            pending_.erase(m->session);
        return m;
    }

    bool
    service::add_timer(session_t session, unsigned delay_ms, bool immediate) {
        if (!session || (immediate && immediate_) || !claim())
            return false;
        if (!pending_.insert(session)) {
            --occupied_;
            return false;
        }
        if (immediate) {
            // Only sleep(0) posts a reply directly on the next handoff.
            immediate_ = message::empty_response(id, session);
            if (!immediate_) {
                pending_.erase(session);
                --occupied_;
                return false;
            }
        } else {
            alarms_.push({ bee::time::monotonic_ms() + delay_ms, sequence_++, session });
        }
        return true;
    }

    void
    service::post_alarm() {
        assert(!alarms_.empty());
        const auto session = alarms_.top().session;
        alarms_.pop();
        enqueue(message::empty_response({}, session));
    }

    void
    service::timer_expired() {
        // An active worker may be registering another alarm. Its next handoff
        // will post the response. An idle service can receive it right now.
        if (idle_)
            post_alarm();
    }

    void
    service::update_timer(timer &timers) {
        auto deadline = alarms_.empty() ? 0 : alarms_.top().deadline;
        if (deadline && deadline <= bee::time::monotonic_ms()) {
            // One reply keeps the service runnable without draining the heap
            // under the global scheduler lock.
            post_alarm();
            deadline = 0;
        }
        timers.arm(wakeup_, deadline);
        if (immediate_)
            enqueue(std::move(immediate_));
    }

    bool
    service::wakeup() noexcept {
        if (!idle_) {
            if (event_)
                event_->set();
            return false;
        }
        idle_ = false;
        return true;
    }

    bool
    service::set_event(async::event &ev) noexcept {
        if (event_ || live_id_.load(std::memory_order_acquire) != id.value)
            return false;
        event_ = &ev;
        if (interrupted_)
            ev.set();
        return true;
    }

    void
    service::interrupt() noexcept {
        // Shutdown can precede event registration on a running worker.
        interrupted_ = true;
        if (event_)
            event_->set();
    }

}  // namespace bee::task
