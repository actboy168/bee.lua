#include <bee/lua/binding.h>
#include <bee/lua/module.h>
#include <bee/lua/udata.h>

#include <cstring>

#if defined(_WIN32)
#    include "lua_tls_win.h"
#elif defined(__APPLE__)
#    include "lua_tls_macos.h"
#else
#    include "lua_tls_openssl.h"
#endif

namespace bee::lua_tls {
    static int newctx(lua_State* L) {
        lua::newudata<context>(L).init(L);
        return 1;
    }

    static int set_cert(lua_State* L) {
        auto& ctx        = lua::checkudata<context>(L, 1);
        const char* cert = luaL_checkstring(L, 2);
        const char* key  = luaL_checkstring(L, 3);
        ctx.set_cert(L, cert, key);
        return 0;
    }

    static int newtls(lua_State* L) {
        static const char* modes[] = { "client", "server", nullptr };
        const bool server          = luaL_checkoption(L, 1, nullptr, modes) == 1;
        auto& ctx                  = lua::checkudata<context>(L, 2);
        size_t len;
        const char* host = luaL_optlstring(L, 3, nullptr, &len);
        luaL_argcheck(L, !host || (len != 0 && std::strlen(host) == len), 3, "invalid hostname");
        auto& s = lua::newudata<session>(L);
        // Schannel borrows the credentials for the lifetime of the session.
        lua_pushvalue(L, 2);
        lua_setiuservalue(L, -2, 1);
        s.init(L, ctx, server, host);
        return 1;
    }

    static session& check_session(lua_State* L) {
        auto& s = lua::checkudata<session>(L, 1);
        luaL_argcheck(L, !s.closed(), 1, "TLS session is closed");
        return s;
    }

    static int close(lua_State* L) {
        lua::checkudata<session>(L, 1).close();
        return 0;
    }

    static int finished(lua_State* L) {
        lua_pushboolean(L, check_session(L).finished);
        return 1;
    }

    static int handshake(lua_State* L) {
        auto& s = check_session(L);
        luaL_argcheck(L, !s.finished, 1, "handshake is finished");
        return s.handshake(L, lua_isnoneornil(L, 2) ? std::string_view {} : lua::checkstrview(L, 2));
    }

    static int decrypt(lua_State* L) {
        return lua::toudata<session>(L, 1).read(L, lua::checkstrview(L, 2));
    }

    static int read(lua_State* L) {
        auto& s = check_session(L);
        luaL_argcheck(L, s.finished, 1, "handshake is not finished");
        luaL_checktype(L, 2, LUA_TSTRING);
        if (s.eof) {
            lua_pushliteral(L, "");
        } else {
            lua_pushcfunction(L, decrypt);
            lua_pushvalue(L, 1);
            lua_pushvalue(L, 2);
            if (lua_pcall(L, 2, 1, 0) != LUA_OK) {
                // A failed read can still produce a fatal alert for the peer.
                if (!s.flush(L))
                    return lua_error(L);
                lua_pushnil(L);
                lua_insert(L, -3);
                return 3;
            }
        }
        const int out = s.flush(L);
        if (!s.eof)
            return 1 + out;
        if (!out)
            lua_pushnil(L);
        lua_pushboolean(L, 1);
        return 3;
    }

    static int write(lua_State* L) {
        auto& s = check_session(L);
        luaL_argcheck(L, s.finished, 1, "handshake is not finished");
        const auto data = lua::checkstrview(L, 2);
        if (data.empty()) {
            lua_pushliteral(L, "");
            return 1;
        }
        return s.write(L, data);
    }

    static int luaopen(lua_State* L) {
        static const luaL_Reg lib[] = {
            { "newctx", newctx },
            { "newtls", newtls },
            { nullptr, nullptr },
        };
        luaL_newlib(L, lib);
        return 1;
    }
}

DEFINE_LUAOPEN(tls)

namespace bee::lua {
    template <>
    struct udata<lua_tls::context> {
        static void metatable(lua_State* L) {
            lua_newtable(L);
            lua_pushcfunction(L, lua_tls::set_cert);
            lua_setfield(L, -2, "set_cert");
            lua_setfield(L, -2, "__index");
        }
    };

    template <>
    struct udata<lua_tls::session> {
        static constexpr int nupvalue = 1;
        static void metatable(lua_State* L) {
            static const luaL_Reg lib[] = {
                { "handshake", lua_tls::handshake },
                { "finished", lua_tls::finished },
                { "read", lua_tls::read },
                { "write", lua_tls::write },
                { "close", lua_tls::close },
                { nullptr, nullptr },
            };
            luaL_newlib(L, lib);
            lua_setfield(L, -2, "__index");
            lua_pushcfunction(L, lua_tls::close);
            lua_setfield(L, -2, "__close");
        }
    };
}
