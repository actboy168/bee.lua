#include <bee/lua/module.h>
#include <bee/time.h>

namespace bee::lua_time {
    static int lua_time(lua_State* L) {
        lua_pushinteger(L, static_cast<lua_Integer>(bee::time::wall_ms()));
        return 1;
    }

    static int lua_monotonic(lua_State* L) {
        lua_pushinteger(L, static_cast<lua_Integer>(bee::time::monotonic_ms()));
        return 1;
    }

    static int lua_monotonic_ns(lua_State* L) {
        lua_pushinteger(L, static_cast<lua_Integer>(bee::time::monotonic_ns()));
        return 1;
    }

    static int lua_thread(lua_State* L) {
        lua_pushinteger(L, static_cast<lua_Integer>(bee::time::thread_ms()));
        return 1;
    }

    static int luaopen(lua_State* L) {
        luaL_Reg lib[] = {
            { "time", lua_time },
            { "monotonic", lua_monotonic },
            { "monotonic_ns", lua_monotonic_ns },
            { "thread", lua_thread },
            { NULL, NULL },
        };
        luaL_newlibtable(L, lib);
        luaL_setfuncs(L, lib, 0);
        return 1;
    }
}  // namespace bee::lua_time

DEFINE_LUAOPEN(time)
