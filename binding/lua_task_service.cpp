#include <3rd/lua-patch/bee_newstate.h>
#include <bee/lua/binding.h>
#include <bee/lua/serialization.h>
#include <bee/lua/state.h>
#include <bee/lua/udata.h>
#include <bee/task/message.h>
#include <bee/task/scheduler.h>

#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <utility>

namespace bee::task {

    // A service stays at the same address until its VM has closed.
    struct service_context {
        scheduler &sched;
        service &self;
    };

    static const service_context &
    context(lua_State *L) {
        auto *ctx = static_cast<const service_context *>(lua_touserdata(L, lua_upvalueindex(1)));
        assert(ctx);
        return *ctx;
    }

    // The first three arguments are the envelope. Pack all remaining values.
    static inline int
    prepare_message(lua_State *L, service_op op) {
        const service_id to { lua::checkinteger<unsigned>(L, 1) };
        const auto session = lua::checkinteger<session_t>(L, 2);
        const auto kind    = luaL_checkinteger(L, 3);
        luaL_argcheck(L, kind >= static_cast<int>(message_type::request) && kind <= static_cast<int>(message_type::error), 3, "Invalid message type");
        const auto type = static_cast<message_type>(kind);
        if (!lua_isyieldable(L))
            return luaL_error(L, "Can't send message in none-yieldable context");
        const auto &ctx = context(L);
        auto &request   = ctx.self.request;
        if (request.out || request.op != service_op::none)
            return luaL_error(L, "Can't send message");
        request.out = message::pack(L, 3, ctx.self.id, session, type);
        if (!request.out)
            return luaL_error(L, "Can't send message");
        request.target = to;
        request.op     = op;
        return 0;
    }

    static int
    post_message(lua_State *L) {
        return prepare_message(L, service_op::none);
    }

    int
    service::recv_message(lua_State *L) {
        if (received_)
            return 0;
        if (!timer_replies_.empty() && timer_replies_.front().after == inbox_.head()) {
            const auto t = timer_replies_.front();
            timer_replies_.pop();
            received_ = true;
            pending_.erase(t.session);
            lua_pushinteger(L, t.from.value);
            lua_pushinteger(L, t.session);
            lua_pushinteger(L, static_cast<lua_Integer>(message_type::response));
            return 3;
        }

        auto msg = inbox_.try_pop();
        if (!msg)
            return 0;
        received_ = true;
        if (msg->type == message_type::request)
            request.consumed = msg->from;
        else
            pending_.erase(msg->session);
        lua_pushinteger(L, msg->from.value);
        lua_pushinteger(L, msg->session);
        if (msg->type == message_type::empty_response) {
            lua_pushinteger(L, static_cast<lua_Integer>(message_type::response));
            return 3;
        }
        lua_pushinteger(L, static_cast<lua_Integer>(msg->type));
        lua_pushlightuserdata(L, msg.release());
        return 4;
    }

    static int
    recv_message(lua_State *L) {
        return context(L).self.recv_message(L);
    }

    static int
    unpack_payload(lua_State *L) {
        if (lua_isnoneornil(L, 1))
            return 0;
        return serialization::unpack_owned(L, lua::checklightud<void *>(L, 1), sizeof(message));
    }

    static int
    discard_payload(lua_State *L) {
        if (!lua_isnoneornil(L, 1))
            message::deleter {}(lua::checklightud<message *>(L, 1));
        return 0;
    }

    static int
    confirm_delivery(lua_State *L, int, lua_KContext) {
        auto &request = context(L).self.request;
        assert(request.op == service_op::wait_receipt);
        assert((request.out == nullptr) == (request.result == receipt::accepted));
        if (request.result == receipt::accepted) {
            request = {};
            return 0;
        }

        const auto id      = request.target;
        const auto session = request.out->session;
        const auto result  = request.result;
        request            = {};
        if (result == receipt::dead && session == 0)
            return 0;
        return luaL_error(L, "{service:%I} is %s", static_cast<lua_Integer>(id.value), result == receipt::busy ? "busy" : "dead");
    }

    static int
    send_message(lua_State *L) {
        prepare_message(L, service_op::wait_receipt);
        // Drop the arguments before waiting.
        lua_settop(L, 0);
        lua_pushboolean(L, 1);
        return lua_yieldk(L, 1, 0, confirm_delivery);
    }

    static int
    timer_add(lua_State *L) {
        const auto &ctx = context(L);
        const auto ti   = lua::checkinteger<int>(L, 2);
        if (ti < 0)
            return luaL_error(L, "Invalid timer %d", ti);

        const auto session = lua::checkinteger<session_t>(L, 1);
        if (!session)
            return luaL_error(L, "Invalid timer session");
        const bool immediate = lua_toboolean(L, 3);
        if (immediate && !lua_isyieldable(L))
            return luaL_error(L, "sleep(0) requires a yieldable context");
        if (!ctx.self.add_timer(session, static_cast<unsigned>(ti), immediate))
            return luaL_error(L, "Timer busy");
        return 0;
    }

    // Mark only alarms removed from the heap. Already queued replies keep
    // their sessions until recv_message consumes them.
    void
    service::cancel_timers(lua_State *L) {
        lua_pushnil(L);
        if (!lua_next(L, 1))
            return;
        const auto first = lua::checkinteger<session_t>(L, -2);
        lua_pop(L, 1);
        if (!lua_next(L, 1)) {
            // A single RPC timeout only needs one heap removal.
            lua_pushboolean(L, cancel_timer(first));
            lua_rawseti(L, 1, first);
            return;
        }
        lua_pop(L, 2);
        auto end = std::remove_if(alarms_.begin(), alarms_.end(), [this, L](const alarm &a) {
            const bool found = lua_rawgeti(L, 1, a.session) != LUA_TNIL;
            lua_pop(L, 1);
            if (found) {
                pending_.erase(a.session);
                lua_pushboolean(L, 1);
                lua_rawseti(L, 1, a.session);
            }
            return found;
        });
        if (end != alarms_.end()) {
            alarms_.erase(end, alarms_.end());
            std::make_heap(alarms_.begin(), alarms_.end());
        }
    }

    static int
    timer_cancel(lua_State *L) {
        luaL_checktype(L, 1, LUA_TTABLE);
        context(L).self.cancel_timers(L);
        return 0;
    }

    static int
    now(lua_State *L) {
        const auto &ctx = context(L);
        const auto ms   = ctx.sched.timers.now_ms();
        lua_pushinteger(L, static_cast<lua_Integer>(ms / 1000));
        lua_pushinteger(L, static_cast<lua_Integer>(ms));
        return 2;
    }

    static int
    request_exit(lua_State *L) {
        const int code = lua_isboolean(L, 1)
                             ? (lua_toboolean(L, 1) ? EXIT_SUCCESS : EXIT_FAILURE)
                             : static_cast<int>(luaL_optinteger(L, 1, EXIT_SUCCESS));
        context(L).sched.request_exit({ code, lua_toboolean(L, 2) != 0 });
        return 0;
    }

    static int
    rawlog(lua_State *L) {
        if (!context(L).sched.logs.try_push(lua::checkstrview(L, 1)))
            return luaL_error(L, "log error");
        return 0;
    }

    static int
    set_event(lua_State *L) {
        const auto &ctx = context(L);
        auto &ev        = lua::checkudata<async::event>(L, 1);
        if (!ctx.sched.set_event(ctx.self, ev))
            return luaL_error(L, "Cannot register service event");
        lua_pushvalue(L, 1);
        lua_setiuservalue(L, lua_upvalueindex(1), 1);
        return 0;
    }

    static int
    service_exists(lua_State *L) {
        const auto id        = luaL_checkinteger(L, 1);
        const auto &services = context(L).sched.services;
        const bool live      = id > 0 && id <= UINT32_MAX && services.live({ static_cast<unsigned>(id) });
        lua_pushboolean(L, live);
        return 1;
    }

    static int
    yield_operation(lua_State *L, service_op op, lua_KFunction next, lua_KContext arg = 0) {
        if (!lua_isyieldable(L))
            return luaL_error(L, "Operation cannot yield");
        auto &request = context(L).self.request;
        assert(request.op == service_op::none);
        request.op = op;
        lua_pushboolean(L, 1);
        return lua_yieldk(L, 1, arg, next);
    }

    static const char *
    get_error_message(lua_State *L) {
        switch (lua_type(L, -1)) {
        case LUA_TLIGHTUSERDATA:
            return static_cast<const char *>(lua_touserdata(L, -1));
        case LUA_TSTRING:
            return lua_tostring(L, -1);
        default:
            return "Invalid error message";
        }
    }

    // Keep the init message in the outbox across Lua errors and yields.
    static void
    prepare_init(lua_State *L, service_request &request, service_id from, session_t session) {
        if (request.out || request.op != service_op::none)
            luaL_error(L, "Cannot prepare init");
        request.out = message::pack(L, lua_gettop(L) - 1, from, session, message_type::request);
        if (!request.out)
            luaL_error(L, "Cannot allocate init message");
    }

    service &
    scheduler::create_root(lua_State *L) {
        auto *root = services.allocate();
        if (!root)
            luaL_error(L, "Cannot allocate root service");
        prepare_init(L, root->request, { kServiceIdHost }, kHostSession);
        if (!root->init(*this, L))
            luaL_error(L, "Cannot start root: %s", get_error_message(L));
        if (services.activate(*root) != receipt::accepted)
            luaL_error(L, "Cannot activate root service");
        return *root;
    }

    static int
    rollback_service(lua_State *L, int, lua_KContext) {
        return lua_error(L);
    }

    static int
    load_service(lua_State *L, int, lua_KContext main_thread) {
        const auto &ctx = context(L);
        const auto id   = ctx.self.request.target;
        if (!id)
            return luaL_error(L, "Cannot allocate service");
        auto &child       = *ctx.sched.services.find(id);
        child.main_thread = main_thread != 0;
        if (!child.init(ctx.sched, L)) {
            lua_pushfstring(L, "New service fail : %s", get_error_message(L));
            return yield_operation(L, service_op::rollback, rollback_service);
        }
        // Commit activation when the creator suspends for the init reply.
        ctx.self.request.op = service_op::activate;
        lua_pushinteger(L, id.value);
        return 1;
    }

    static int
    start_service(lua_State *L) {
        const auto &ctx    = context(L);
        const auto session = lua::checkinteger<session_t>(L, 1);
        if (!session || !lua_isyieldable(L))
            return luaL_error(L, "Invalid service startup context");
        luaL_checktype(L, 2, LUA_TTABLE);
        const bool root  = ctx.self.id.value == kServiceIdRoot;
        const bool entry = root && lua_toboolean(L, 3);
        const bool main  = root && ctx.sched.has_main_service() && lua_toboolean(L, 4);
        const auto op    = entry ? service_op::allocate_foreground : service_op::allocate;
        lua_settop(L, 2);
        prepare_init(L, ctx.self.request, ctx.self.id, session);
        return yield_operation(L, op, load_service, main);
    }

    static int
    prepare_entry(lua_State *L) {
        const auto &args  = *static_cast<const service_context *>(lua_touserdata(L, 1));
        const auto &sched = args.sched;
        lua::init_state(L);
        // The service runtime installs its own bee.task table.
        luaL_getsubtable(L, LUA_REGISTRYINDEX, LUA_PRELOAD_TABLE);
        lua_pushnil(L);
        lua_setfield(L, -2, "bee.task");
        lua_pop(L, 1);

        // A failed lua_resume leaves L unable to run lua_pcall. Reserve a
        // thread while initialization is still protected, even for an OOM.
        lua_newthread(L);
        // The context keeps the Lua event alive while the scheduler borrows it.
        new (lua_newuserdatauv(L, sizeof(service_context), 1)) service_context(args);
        const int upvalue = lua_gettop(L);
        const auto source = sched.service_source;
#if LUA_VERSION_NUM >= 505
        // The host pins this buffer until every service VM has closed.
        constexpr auto mode = "Bt";
#else
        constexpr auto mode = "bt";
#endif
        if (luaL_loadbufferx(L, source.data(), source.size(), sched.service_chunkname, mode) != LUA_OK)
            return lua_error(L);

        static const luaL_Reg api[] = {
            // Both operations consume the serialized payload.
            { "discard_payload", discard_payload },
            { "unpack_payload", unpack_payload },
            { "start_service", start_service },
            { "send_message", send_message },
            { "post_message", post_message },
            { "recv_message", recv_message },
            { "service_exists", service_exists },
            { "timer_add", timer_add },
            { "timer_cancel", timer_cancel },
            { "now", now },
            { "rawlog", rawlog },
            { "request_exit", request_exit },
            { "set_event", set_event },
            { nullptr, nullptr },
        };

        luaL_newlibtable(L, api);
        lua_pushvalue(L, upvalue);
        luaL_setfuncs(L, api, 1);
        lua_pushinteger(L, args.self.id.value);
        lua_setfield(L, -2, "id");
        lua_pushinteger(L, sched.worker_count());
        lua_setfield(L, -2, "worker_count");
        return 4;  // reporter, context, service.lua, native
    }

    static int
    pushstring(lua_State *L) {
        const char *msg = static_cast<const char *>(lua_touserdata(L, 1));
        lua_settop(L, 1);
        lua_pushstring(L, msg);
        return 1;
    }

    static void
    error_message(lua_State *fromL, lua_State *toL, const char *msg) {
        if (toL == nullptr)
            return;
        if (fromL == nullptr) {
            lua_pushlightuserdata(toL, const_cast<char *>(msg));
        } else {
            const char *err = lua_tostring(fromL, -1);
            lua_pushcfunction(toL, pushstring);
            lua_pushlightuserdata(toL, const_cast<char *>(err));
            if (lua_pcall(toL, 1, 1, 0) != LUA_OK) {
                lua_pop(toL, 1);
                lua_pushlightuserdata(toL, const_cast<char *>(msg));
            }
        }
    }

    // Prepare the entry chunk and its arguments without running service code.
    bool
    service::init(scheduler &sched, lua_State *from) {
        assert(!vm_ && status_ == service_status::uninitialized);
        lua_State *L = bee_lua_newstate();
        if (L == nullptr) {
            error_message(nullptr, from, "Cannot allocate Lua state");
            return false;
        }
        vm_.reset(L);
        service_context args { sched, *this };
        lua_pushcfunction(L, prepare_entry);
        lua_pushlightuserdata(L, &args);
        if (lua_pcall(L, 1, LUA_MULTRET, 0) != LUA_OK) {
            error_message(L, from, "Init lua state error");
            vm_.reset();
            return false;
        }
        // Pin both objects below the entry frame, even if a custom service
        // drops every native closure and runs a full GC before yielding.
        reporter_ = lua_tothread(L, 1);
        assert(reporter_ && lua_isuserdata(L, 2) && lua_isfunction(L, 3));
        nargs_ = lua_gettop(L) - 3;
        return true;
    }

    static void
    write_string_error(const char *msg) {
        std::fprintf(stderr, "%s\n", msg);
        std::fflush(stderr);
    }

    static int
    traceback(lua_State *L) {
        lua_State *failed = static_cast<lua_State *>(lua_touserdata(L, 1));
        const char *msg   = lua_tostring(L, 2);
        lua_pushfstring(L, "Service %d error: %s", static_cast<int>(lua_tointeger(L, 3)), msg ? msg : luaL_typename(L, 2));
        luaL_traceback(L, failed, lua_tostring(L, -1), 0);
        write_string_error(lua_tostring(L, -1));
        return 0;
    }

    static void
    report_error(lua_State *L, lua_State *reporter, service_id id) {
        lua_pushcfunction(reporter, traceback);
        lua_pushlightuserdata(reporter, L);
        lua_xmove(L, reporter, 1);  // original error object
        lua_pushinteger(reporter, id.value);
        if (lua_pcall(reporter, 3, 0, 0) == LUA_OK)
            return;
        std::fprintf(stderr, "Service %u error: traceback unavailable\n", id.value);
        std::fflush(stderr);
    }

    void
    service::resume() {
        if (status_ == service_status::exiting) {
            assert(id.value != kServiceIdRoot);
            vm_.reset();
            status_ = service_status::dead;
            return;
        }
        assert(status_ == service_status::active);
        lua_State *L = vm_.get();
        // A refused RPC owns no reply slot. Resume the Lua dispatcher directly,
        // even when the caller's inbox is full. Never put it back in the FIFO.
        if (request.op == service_op::none && request.result != receipt::accepted) {
            lua_pushinteger(L, request.out->session);
            lua_pushinteger(L, static_cast<lua_Integer>(request.result));
            request = {};
            nargs_  = 2;
        }
        received_    = false;
        int nresults = 0;
        const int r  = lua_resume(L, nullptr, std::exchange(nargs_, 0), &nresults);
        if (r == LUA_YIELD) {
            request.runnable = nresults == 1 && lua_toboolean(L, -1);
            // Only pop the yielded values. Any <close> slots stay in the suspended frame.
            lua_pop(L, nresults);
            return;
        }
        if (r != LUA_OK)
            report_error(L, reporter_, id);
        status_ = service_status::exiting;
        live_id_.store(0, std::memory_order_release);
    }

    void
    service::close_vm::operator()(lua_State *L) const noexcept {
        lua_close(L);
    }

}  // namespace bee::task
