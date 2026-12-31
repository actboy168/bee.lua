#include <3rd/lua-patch/bee_newstate.h>
#include <bee/lua/binding.h>
#include <bee/lua/error.h>
#include <bee/lua/serialization.h>
#include <bee/lua/state.h>
#include <bee/thread/lock.h>
#include <bee/thread/setname.h>
#include <bee/thread/simplethread.h>
#include <bee/thread/spinlock.h>

#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <list>
#include <memory>
#include <string>
#include <utility>

namespace bee::lua_thread {
    static const char* errmsg(lua_State* L, int idx) {
        const char* msg = lua_tostring(L, idx);
        if (msg == NULL) {
            msg = lua_pushfstring(L, "(error object is a %s value)", luaL_typename(L, idx));
            lua_replace(L, idx);
        }
        return msg;
    }

    class errlog {
    public:
        void push(const char* message) {
            const bee::lock_guard guard(mutex);
            queue.emplace_back(message);
        }
        int pop(lua_State* L) {
            {
                std::list<std::string> item;
                {
                    const bee::lock_guard guard(mutex);
                    if (queue.empty()) {
                        return 0;
                    }
                    item.splice(item.end(), queue, queue.begin());
                }
                // Lua can allocate or run a hook. Never hold the spin lock
                // across that call. Restore the entry before propagating errors.
                if (lua::try_push_string(L, item.front())) {
                    return 1;
                }
                const bee::lock_guard guard(mutex);
                queue.splice(queue.begin(), item);
            }
            return lua_error(L);
        }

    private:
        std::list<std::string> queue;
        spinlock mutex;
    };

    static errlog g_errlog;
    static std::atomic<int> g_thread_id = -1;
    static int THREADID;

    struct thread_args {
        std::string source;
        int id;
        void* params;
        ~thread_args() {
            std::free(params);
        }
    };

    static int gen_threadid() noexcept {
        for (;;) {
            int id = g_thread_id;
            if (g_thread_id.compare_exchange_weak(id, id + 1)) {
                id++;
                return id;
            }
        }
    }

    static int thread_luamain(lua_State* L) {
        auto& args = *lua::tolightud<std::unique_ptr<thread_args>*>(L, 1);
        lua_pushinteger(L, args->id);
        lua_rawsetp(L, LUA_REGISTRYINDEX, &THREADID);
        lua::init_state(L);
        if (luaL_loadbuffer(L, args->source.data(), args->source.size(), args->source.c_str()) != LUA_OK) {
            return lua_error(L);
        }
        void* params = std::exchange(args->params, nullptr);
        args.reset();
        int n = serialization::unpack_owned(L, params);
        lua_call(L, n, 0);
        return 0;
    }

    static int msghandler(lua_State* L) {
        luaL_traceback(L, L, errmsg(L, 1), 1);
        return 1;
    }

    static void thread_main(void* ud) noexcept {
        std::unique_ptr<thread_args> args(static_cast<thread_args*>(ud));
        lua_State* L = bee_lua_newstate();
        if (!L) {
            g_errlog.push("Cannot allocate Lua state");
            return;
        }
        lua_pushcfunction(L, msghandler);
        lua_pushcfunction(L, thread_luamain);
        lua_pushlightuserdata(L, &args);
        if (lua_pcall(L, 1, 0, 1) != LUA_OK) {
            lua_pushcfunction(L, [](lua_State* L) {
                g_errlog.push(errmsg(L, 1));
                return 0;
            });
            lua_insert(L, -2);
            if (lua_pcall(L, 1, 0, 0) != LUA_OK) {
                g_errlog.push("Cannot format thread error");
            }
        }
        lua_close(L);
    }

    static int lcreate(lua_State* L) {
        auto source          = lua::checkstrview(L, 1);
        void* params         = serialization::pack(L, 1);
        int id               = gen_threadid();
        thread_args* args    = new thread_args { std::string { source.data(), source.size() }, id, params };
        thread_handle handle = thread_create(thread_main, args);
        if (!handle) {
            const int err = errno;
            delete args;
            lua::push_crt_error(L, "thread_create", err);
            return lua_error(L);
        }
        lua_pushlightuserdata(L, handle);
        return 1;
    }

    static int lerrlog(lua_State* L) {
        return g_errlog.pop(L);
    }

    static int lsleep(lua_State* L) {
        int msec = lua::checkinteger<int>(L, 1);
        thread_sleep(msec);
        return 0;
    }

    static int lwait(lua_State* L) {
        thread_handle th = lua::checklightud<thread_handle>(L, 1);
        thread_wait(th);
        return 0;
    }

    static int lsetname(lua_State* L) {
        thread_setname(lua::checkstrview(L, 1));
        return 0;
    }

    static void init_threadid(lua_State* L) {
        if (lua_rawgetp(L, LUA_REGISTRYINDEX, &THREADID) != LUA_TNIL) {
            return;
        }
        lua_pop(L, 1);

        lua_pushinteger(L, gen_threadid());
        lua_pushvalue(L, -1);
        lua_rawsetp(L, LUA_REGISTRYINDEX, &THREADID);
    }

    static int luaopen(lua_State* L) {
        luaL_Reg lib[] = {
            { "create", lcreate },
            { "errlog", lerrlog },
            { "sleep", lsleep },
            { "wait", lwait },
            { "setname", lsetname },
            { "preload_module", lua::preload_module },
            { "id", NULL },
            { NULL, NULL },
        };
        luaL_newlibtable(L, lib);
        luaL_setfuncs(L, lib, 0);
        init_threadid(L);
        lua_setfield(L, -2, "id");
        return 1;
    }
}

DEFINE_LUAOPEN(thread)
