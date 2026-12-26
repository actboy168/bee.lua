#include <bee/lua/binding.h>
#include <bee/lua/module.h>
#include <bee/lua/serialization.h>

namespace bee::lua_serialization {
    static int unpack(lua_State* L) {
        switch (lua_type(L, 1)) {
        case LUA_TLIGHTUSERDATA:
            return serialization::unpack_owned(L, lua_touserdata(L, 1));
        case LUA_TUSERDATA:
            return serialization::unpack(L, lua_touserdata(L, 1), static_cast<size_t>(lua_rawlen(L, 1)));
        case LUA_TSTRING: {
            const auto bytes = lua::checkstrview(L, 1);
            return serialization::unpack(L, bytes.data(), bytes.size());
        }
        case LUA_TFUNCTION: {
            lua_settop(L, 1);
            lua_call(L, 0, 3);
            // Keep both the backing userdata and its optional closer alive.
            lua_toclose(L, 3);
            luaL_argcheck(L, lua_isuserdata(L, 1), 1, "expected a buffer");
            size_t size = lua_islightuserdata(L, 1) ? SIZE_MAX : static_cast<size_t>(lua_rawlen(L, 1));
            if (!lua_isnil(L, 2)) {
                const lua_Integer n = luaL_checkinteger(L, 2);
                luaL_argcheck(L, n >= 0 && static_cast<lua_Unsigned>(n) <= size, 2, "invalid buffer size");
                size = static_cast<size_t>(n);
            }
            return serialization::unpack(L, lua_touserdata(L, 1), size);
        }
        default:
            return luaL_error(L, "unsupported type %s", luaL_typename(L, 1));
        }
    }

    static int pack(lua_State* L) {
        lua_pushlightuserdata(L, serialization::pack(L));
        return 1;
    }
    static int lightuserdata(lua_State* L) {
        luaL_checktype(L, 1, LUA_TUSERDATA);
        lua_pushlightuserdata(L, lua_touserdata(L, 1));
        return 1;
    }
    static int luaopen(lua_State* L) {
        luaL_Reg lib[] = {
            { "unpack", unpack },
            { "pack", pack },
            { "packstring", serialization::packstring },
            { "lightuserdata", lightuserdata },
            { NULL, NULL }
        };
        luaL_newlibtable(L, lib);
        luaL_setfuncs(L, lib, 0);
        return 1;
    }
}

DEFINE_LUAOPEN(serialization)
