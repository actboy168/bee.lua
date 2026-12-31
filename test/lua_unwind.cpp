#include "lua_lifetime.h"

#include <lua.hpp>

// A C build cannot safely jump over an automatic owner. Only exercise
// these cases when the VM and all bindings use C++ unwinding.
static int continued;
static int finish(lua_State*, int status, lua_KContext) {
    CHECK(status == LUA_YIELD && owner::alive == 0);
    ++continued;
    return 0;
}

static int run(lua_State* L) {
    owner guard;
    switch (lua_tointeger(L, 1)) {
    case 1:
        lua_callk(L, 0, 0, 0, finish);
        break;
    case 2:
        lua_pcallk(L, 0, 0, 0, 0, finish);
        break;
    case 3:
        return lua_yieldk(L, 0, 0, finish);
    case 4:
        return luaL_error(L, "expected");
    case 5:
        lua_getfield(L, 2, "missing");
        break;
    case 6:
        luaL_checktype(L, 2, LUA_TSTRING);
        break;
    case 7:
        lua_call(L, 0, 0);
        break;
    }
    return 0;
}

int main() {
    lua_State* L = luaL_newstate();
    CHECK(L);
    luaL_requiref(L, "_G", luaopen_base, 1);
    luaL_requiref(L, LUA_COLIBNAME, luaopen_coroutine, 1);
    lua_pop(L, 2);
    lua_register(L, "run", run);
    const char* cases[] = {
        "run(1, function() coroutine.yield() end)",
        "run(2, function() coroutine.yield() end)",
        "run(3)",
        "run(4)",
        "run(5, setmetatable({}, {__index=function() error('expected') end}))",
        "run(6, false)",
        "run(7, function() coroutine.yield() end)",
    };
    for (auto source : cases) {
        lua_State* co = lua_newthread(L);
        CHECK(luaL_loadstring(co, source) == LUA_OK);
        int results = 0;
        int status = lua_resume(co, nullptr, 0, &results);
        CHECK(owner::alive == 0);
        if (continued < 3) {
            CHECK(status == LUA_YIELD);
            CHECK(lua_resume(co, nullptr, 0, &results) == LUA_OK);
        } else {
            CHECK(status == LUA_ERRRUN);
        }
        lua_pop(L, 1);
    }
    CHECK(continued == 3);
    lua_close(L);
    std::puts(LUA_VERSION " C++ unwind tests OK");
}
