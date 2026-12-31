#pragma once

#include <lua.hpp>

namespace bee::lua {
    FILE*& newfile(lua_State* L);
    luaL_Stream* tofile(lua_State* L, int idx);
}
