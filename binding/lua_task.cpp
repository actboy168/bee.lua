#include <bee/lua/binding.h>
#include <bee/lua/error.h>
#include <bee/lua/module.h>
#include <bee/net/socket.h>
#include <bee/task/scheduler.h>
#include <bee/thread/simplethread.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <new>

namespace bee::lua_task {

    static void
    load_runtime(lua_State *L) {
        lua_getglobal(L, LUA_LOADLIBNAME);
        lua_getfield(L, -1, "path");
        const int path = lua_gettop(L);
        lua_getfield(L, -2, "searchpath");
        lua_pushliteral(L, "service");
        lua_pushvalue(L, path);
        lua_call(L, 2, 2);
        if (lua_isnil(L, -2))
            lua_error(L);
        lua_pop(L, 1);

        // Compile once in the host and share the bytecode across services.
        lua_getglobal(L, LUA_STRLIBNAME);
        lua_getfield(L, -1, "dump");
        lua_remove(L, -2);
        if (luaL_loadfile(L, lua_tostring(L, -2)) != LUA_OK)
            lua_error(L);
        lua_call(L, 1, 1);
        luaL_checktype(L, -1, LUA_TSTRING);
        if (lua_getfield(L, 1, "lua_path") == LUA_TNIL) {
            lua_pushvalue(L, path);
            lua_setfield(L, 1, "lua_path");
        }
        lua_pop(L, 1);
    }

    static int
    run_scheduler(lua_State *L) {
        const int type = lua_getfield(L, 2, "use_main_thread");
        if (type != LUA_TNIL && type != LUA_TBOOLEAN)
            return luaL_error(L, ".use_main_thread should be a boolean");
        const bool use_main_thread = type == LUA_TNIL || lua_toboolean(L, -1);
        lua_pop(L, 1);
        auto *sched = lua::tolightud<task::scheduler *>(L, 1);
        if (!use_main_thread && sched->has_main_service())
            return luaL_error(L, "A main service requires use_main_thread");
        auto &root  = sched->create_root(L);
        if (!sched->logs.start()) {
            lua::push_crt_error(L, "Create log thread fail", errno);
            return lua_error(L);
        }
        if (const int err = sched->run_workers(root, use_main_thread)) {
            lua::push_crt_error(L, "Create worker thread fail", err);
            return lua_error(L);
        }
        return 0;
    }

    static bool
    has_main_service(lua_State *L) {
        const int top = lua_gettop(L);
        bool main = false;
        if (lua_getfield(L, 1, "bootstrap") == LUA_TTABLE) {
            for (int i = 1; lua_rawgeti(L, -1, i) == LUA_TTABLE; ++i) {
                lua_getfield(L, -1, "main_thread");
                if (lua_toboolean(L, -1)) {
                    if (main)
                        luaL_error(L, "Only one service can run on the main thread");
                    main = true;
                }
                lua_pop(L, 2);
            }
        }
        lua_settop(L, top);
        return main;
    }

    static int
    run(lua_State *L) {
        luaL_checktype(L, 1, LUA_TTABLE);
        if (lua_getfield(L, 1, "worker") != LUA_TNIL && !lua_isinteger(L, -1))
            return luaL_error(L, ".worker should be an integer");
        auto n = lua_tointeger(L, -1);
        lua_pop(L, 1);
        if (n < 0)
            return luaL_error(L, ".worker cannot be negative");
        if (n == 0)
            n = std::max<int>(1, bee::thread_cpu_count() - 1);
        if (n > task::kMaxWorker)
            n = task::kMaxWorker;
        lua_pushinteger(L, n);
        lua_setfield(L, 1, "worker");

        // Keep both strings on the host stack until all workers and VMs are gone.
        const int name_type = lua_getfield(L, 1, "service_chunkname");
        if (name_type != LUA_TNIL && name_type != LUA_TSTRING)
            return luaL_error(L, ".service_chunkname should be a string");
        const char *chunkname = luaL_optstring(L, -1, "@service.lua");
        const int source_type = lua_getfield(L, 1, "service_source");
        if (source_type == LUA_TNIL) {
            lua_pop(L, 1);
            if (lua_getfield(L, 1, "bootstrap") != LUA_TTABLE)
                return luaL_error(L, ".bootstrap should be a table");
            lua_pop(L, 1);
            load_runtime(L);
        } else if (source_type != LUA_TSTRING) {
            return luaL_error(L, ".service_source should be a string");
        }
        const auto source = lua::checkstrview(L, -1);
        const bool main = has_main_service(L);
        if (!bee::net::socket::initialize()) {
            lua::push_net_error(L, "Init socket fail");
            return lua_error(L);
        }

        // Contain Lua errors so the scheduler is destroyed before rethrowing.
        lua_pushcfunction(L, run_scheduler);
        bool allocation_failed = false;
        try {
            task::scheduler sched(static_cast<int>(n), main, source, chunkname);
            lua_pushlightuserdata(L, &sched);
            lua_pushvalue(L, 1);
            if (lua_pcall(L, 2, 0, 0) == LUA_OK) {
                if (const auto status = sched.requested_exit()) {
                    lua_pushinteger(L, status->code);
                    lua_pushboolean(L, status->close);
                    return 2;
                }
                lua_pushinteger(L, sched.started() ? 0 : 1);
                return 1;
            }
        } catch (const std::bad_alloc &) {
            allocation_failed = true;
        }
        if (allocation_failed)
            return luaL_error(L, "Cannot allocate service pool");
        return lua_error(L);
    }

    static int
    luaopen(lua_State *L) {
        static std::atomic<int> init = 0;
        if (init.fetch_add(1) != 0) {
            return luaL_error(L, "The bee.task startup module can only be loaded once");
        }
        luaL_checkversion(L);
        luaL_Reg l[] = {
            { "run", run },
            { nullptr, nullptr },
        };
        luaL_newlib(L, l);
        return 1;
    }

}  // namespace bee::lua_task

DEFINE_LUAOPEN(task)
