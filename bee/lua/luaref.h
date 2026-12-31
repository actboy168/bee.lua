#pragma once

#include <lua.hpp>

typedef lua_State* luaref;

// Push the reference thread. The caller keeps it reachable while using it.
luaref luaref_init(lua_State* L);
bool luaref_isvalid(luaref refL, int ref);
int luaref_ref(luaref refL, lua_State* L);
void luaref_unref(luaref refL, int ref);
void luaref_get(luaref refL, lua_State* L, int ref);
void luaref_set(luaref refL, lua_State* L, int ref);
