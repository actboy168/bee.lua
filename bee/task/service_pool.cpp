#include <bee/task/service_pool.h>

#include <cassert>
#include <cstdio>
#include <new>
#include <utility>

namespace bee::task {

    service_pool::~service_pool() {
        // Finalizers can still look up services. Keep all slots valid until
        // every remaining VM has closed, in the original service slot order.
        for (auto &slot : slots_) {
            if (slot.instance)
                slot.instance->vm_.reset();
        }
    }

    service *
    service_pool::find(service_id id) noexcept {
        auto *s = slots_[id.value % kMaxService].instance.get();
        return s && s->id.value == id.value ? s : nullptr;
    }

    bool
    service_pool::live(service_id id) const noexcept {
        return id && slots_[id.value % kMaxService].live_id.load(std::memory_order_acquire) == id.value;
    }

    service *
    service_pool::allocate(const service *parent, bool entry) {
        unsigned id = parent ? next_id_ : kServiceIdRoot;
        for (unsigned i = 0; i < kMaxService; ++i, ++id) {
            auto &slot = slots_[id % kMaxService];
            if (!id || slot.instance) {
                if (!parent)
                    return nullptr;
                continue;
            }
            const bool foreground = entry || (parent && parent->foreground_);
            slot.instance.reset(new (std::nothrow) service({ id }, foreground, slot.live_id));
            if (!slot.instance)
                return nullptr;
            next_id_ = id == UINT32_MAX ? 1 : id + 1;
            if (foreground)
                ++foreground_count_;
            return slot.instance.get();
        }
        return nullptr;
    }

    void
    service_pool::erase(service &s) {
        auto &slot = slots_[s.id.value % kMaxService];
        assert(slot.instance.get() == &s && !s.wakeup_.deadline && !s.callers_);
        slot.live_id.store(0, std::memory_order_release);
        // Failed activation can leave a VM that never got a worker turn.
        // Close it while its service context is still valid.
        s.vm_.reset();
        if (s.foreground_) {
            assert(foreground_count_ > 0);
            --foreground_count_;
        }
        slot.instance.reset();
    }

    receipt
    service_pool::activate(service &target, service *creator) {
        assert(target.status_ == service_status::uninitialized);
        target.status_ = service_status::active;
        target.live_id_.store(target.id.value, std::memory_order_release);
        if (creator)
            return deliver(*creator, target);

        // The scheduler receives the host's reply directly, without a mailbox.
        auto &init = target.request.out;
        assert(target.id.value == kServiceIdRoot && init->from.value == kServiceIdHost && init->session == kHostSession);
        if (!target.claim())
            return receipt::busy;
        target.enqueue(std::move(init));
        return receipt::accepted;
    }

    receipt
    service_pool::deliver(service &from, service &to) {
        auto &msg = from.request.out;
        assert(msg->from.value == from.id.value);
        if (!live(to.id))
            return receipt::dead;

        if (msg->type != message_type::request) {
            const bool accepted = to.reserved_.erase_if(msg->session, [&from](service::reservation &r) {
                if (r.callee != &from)
                    return false;
                r.unlink();
                return true;
            });
            if (!accepted)
                return receipt::dead;
            to.enqueue(std::move(msg));
            return receipt::accepted;
        }
        // The suspended sender cannot register timers concurrently.
        // A self RPC needs both a request slot and a reply slot.
        const bool rpc = msg->session != 0;
        if (from.inflight_ >= service::kQueueCapacity || !to.claim())
            return receipt::busy;
        if (rpc) {
            if (!from.claim()) {
                --to.occupied_;
                return receipt::busy;
            }
            if (!from.pending_.insert(msg->session)) {
                --to.occupied_;
                --from.occupied_;
                return receipt::dead;
            }
            // pending covers the whole interval up to local delivery.
            // reserved only covers the interval up to the remote reply.
            auto [found, r] = from.reserved_.find_or_insert(msg->session, &from, &to, msg->session);
            (void)found;
            assert(!found);
            r->link(&to.callers_, to.callers_);
        }
        ++from.inflight_;
        to.enqueue(std::move(msg));
        return receipt::accepted;
    }

    void
    service_pool::release_credit(service_id from) noexcept {
        // Full ID check: the original sender may have exited and its slot
        // may already belong to a different service. The host's startup
        // request has no corresponding service or credit to release.
        if (auto *s = find(from)) {
            assert(s->inflight_ > 0);
            --s->inflight_;
        }
    }

    void
    service_pool::retire(service &s, timer &timers) {
        // A worker will close the VM on its next turn. Even a stale job
        // observed during shutdown must no longer signal this event.
        s.event_ = nullptr;
        timers.arm(s.wakeup_, 0);
        for (auto [session, r] : s.reserved_)
            r.unlink();
        s.reserved_.clear();

        while (auto m = s.inbox_.try_pop()) {
            if (m->type == message_type::request)
                release_credit(m->from);
        }
    }

    service *
    service_pool::fail_next_call(service &s) {
        // This covers queued, running and manually deferred requests. The
        // caller already owns a slot, even if its regular mailbox is full.
        while (s.callers_) {
            auto *r            = s.callers_;
            service *caller    = r->caller;
            const auto session = r->session;
            r->unlink();
            caller->reserved_.erase(session);
            if (!live(caller->id))
                continue;
            char error[64];
            const int len = std::snprintf(error, sizeof(error), "Service %u has been quit.", s.id.value);
            caller->enqueue(message::error(s.id, session, error, len));
            return caller;
        }
        return nullptr;
    }

}  // namespace bee::task
