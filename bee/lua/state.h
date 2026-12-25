#pragma once

#include <bee/lua/module.h>

namespace bee::lua {
    // Call inside a protected Lua frame, before loading application code.
    inline void init_state(lua_State* L) {
        luaL_checkversion(L);
        lua_pushboolean(L, 1);
        lua_setfield(L, LUA_REGISTRYINDEX, "LUA_NOENV");
        luaL_openlibs(L);
#if !defined(BEE_STATIC)
        // The static bootstrap already preloads Bee in luaL_openlibs.
        preload_module(L);
#endif
        lua_gc(L, LUA_GCGEN, 0, 0);
    }
}
