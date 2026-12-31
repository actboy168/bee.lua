#include "lua_async.h"

#include <bee/filewatch.h>
#include <bee/lua/binding.h>
#include <bee/lua/error.h>
#include <bee/lua/module.h>
#include <bee/lua/path_check.h>
#include <bee/lua/udata.h>
#include <bee/nonstd/filesystem.h>
#include <bee/nonstd/unreachable.h>

namespace bee::lua_filewatch {
    static filewatch::watch& to(lua_State* L, int idx) {
        return lua::checkudata<filewatch::watch>(L, idx);
    }

    static lua_State* get_thread(lua_State* L) {
        lua_getiuservalue(L, 1, 1);
        lua_State* thread = lua_tothread(L, -1);
        lua_pop(L, 1);
        return thread;
    }

    static const filewatch::watch::string_type& checkpath(lua_State* L) {
        auto str   = lua::checkstrview(L, 2);
        auto& path = lua::scoped<filewatch::watch::string_type>(L);
#if defined(_WIN32)
        auto error = check_path(str, path);
#else
        auto error = check_path(str);
        path.assign(str);
#endif
        if (error != path_error::none) {
            luaL_argerror(L, 2, path_error_message(error));
        }
        std::error_code ec;
        path = fs::absolute(path, ec).lexically_normal().generic_string<filewatch::watch::string_type::value_type>();
        if (ec) {
            lua::push_sys_error(L, "fs::absolute", ec.value());
            lua_error(L);
        }
        return path;
    }

    static int add(lua_State* L) {
        to(L, 1).add(checkpath(L));
        return 0;
    }

    static int set_recursive(lua_State* L) {
        auto& self  = to(L, 1);
        bool enable = lua_toboolean(L, 2);
        self.set_recursive(enable);
        lua_pushboolean(L, 1);
        return 1;
    }

    static int set_follow_symlinks(lua_State* L) {
        auto& self  = to(L, 1);
        bool enable = lua_toboolean(L, 2);
        bool ok     = self.set_follow_symlinks(enable);
        lua_pushboolean(L, ok);
        return 1;
    }

    static int set_filter(lua_State* L) {
        auto& self = to(L, 1);
        if (lua_isnoneornil(L, 2)) {
            bool ok = self.set_filter();
            lua_pushboolean(L, ok);
            return 1;
        }
        lua_State* thread = get_thread(L);
        lua_settop(L, 2);
        lua_xmove(L, thread, 1);
        if (lua_gettop(thread) > 1) {
            lua_replace(thread, 1);
        }
        bool ok = self.set_filter([=](const char* path) {
            lua_pushcfunction(thread, [](lua_State* L) {
                lua_pushstring(L, static_cast<const char*>(lua_touserdata(L, 2)));
                lua_replace(L, 2);
                lua_call(L, 1, 1);
                return 1;
            });
            lua_pushvalue(thread, 1);
            lua_pushlightuserdata(thread, const_cast<char*>(path));
            if (LUA_OK != lua_pcall(thread, 2, 1, 0)) {
                lua_pop(thread, 1);
                return true;
            }
            bool r = lua_toboolean(thread, -1);
            lua_pop(thread, 1);
            return r;
        });
        lua_pushboolean(L, ok);
        return 1;
    }

    static void push_flag(lua_State* L, filewatch::notify::flag flag) {
        switch (flag) {
        case filewatch::notify::flag::rescan:
            lua_pushliteral(L, "rescan");
            break;
        case filewatch::notify::flag::modify:
            lua_pushstring(L, "modify");
            break;
        case filewatch::notify::flag::rename:
            lua_pushstring(L, "rename");
            break;
        default:
            std::unreachable();
        }
    }

    static int select(lua_State* L) {
        filewatch::notify::flag flag;
        bool ok;
        {
            auto item = to(L, 1).select();
            if (!item) return 0;
            flag = item->flags;
            ok   = lua::try_push_string(L, item->path);
        }
        if (!ok) return lua_error(L);
        push_flag(L, flag);
        lua_insert(L, -2);
        return 2;
    }

    struct subscription final : lua_async::event_source {
        filewatch::watch watch;
        void stop() noexcept override {
            ready = false;
            watch.stop();
        }
    };

    static int close_subscription(lua_State* L) {
        lua::checkudata<subscription>(L, 1).close(L, 1);
        return 0;
    }

    static int next_change(lua_State* L) {
        auto& batch = lua::checkudata<filewatch::batch>(L, 1);
        if (batch.empty()) return 0;
        const auto& item = batch.front();
        push_flag(L, item.flags);
        lua_pushlstring(L, item.path.data(), item.path.size());
        batch.pop();
        return 2;
    }

    static int changes(lua_State* L) {
        auto& sub   = lua::checkudata<subscription>(L, 1);
        auto& batch = lua::newudata<filewatch::batch>(L);
        if (sub.ready) {
            sub.ready = false;
            if (!sub.watch.changes(batch)) {
                sub.close(L, 1);
                return luaL_error(L, "failed to rearm file watch");
            }
        }
        return 1;
    }

    static int watch(lua_State* L) {
        const bool default_token = lua_isnone(L, 3);
        lua_settop(L, 3);
        const auto& path = checkpath(L);
        std::error_code ec;
        if (!fs::is_directory(path, ec)) {
            if (ec) {
                lua_pushnil(L);
                lua::push_sys_error(L, "filewatch.watch", ec.value());
                return 2;
            }
            return lua::return_error(L, "watch path is not a directory");
        }
        auto& sub  = lua::newudata<subscription>(L);
        auto* loop = sub.bind(L, 1, -1, default_token ? -1 : 3);
        if (!loop) return lua::return_error(L, "async is stopped");
        if (!sub.watch.listen(*loop, sub.id(), path)) {
            sub.close(L, -1);
            return lua::return_error(L, "failed to watch path");
        }
        return 1;
    }

    static int mt_close(lua_State* L) {
        auto& self = to(L, 1);
        self.stop();
        return 0;
    }

    static void metatable(lua_State* L) {
        static luaL_Reg lib[] = {
            { "add", add },
            { "set_recursive", set_recursive },
            { "set_follow_symlinks", set_follow_symlinks },
            { "set_filter", set_filter },
            { "select", select },
            { NULL, NULL }
        };
        luaL_newlibtable(L, lib);
        luaL_setfuncs(L, lib, 0);
        lua_setfield(L, -2, "__index");
        static luaL_Reg mt[] = {
            { "__close", mt_close },
            { NULL, NULL }
        };
        luaL_setfuncs(L, mt, 0);
    }

    static int create(lua_State* L) {
        lua::newudata<filewatch::watch>(L);
        lua_newthread(L);
        lua_setiuservalue(L, -2, 1);
        return 1;
    }

    static int luaopen(lua_State* L) {
        static luaL_Reg lib[] = {
            { "create", create },
            { "watch", watch },
            { NULL, NULL }
        };
        luaL_newlibtable(L, lib);
        luaL_setfuncs(L, lib, 0);
        return 1;
    }
}

DEFINE_LUAOPEN(filewatch)

namespace bee::lua {
    template <>
    struct udata<lua_filewatch::subscription> {
        static inline int nupvalue   = 1;
        static inline auto metatable = [](lua_State* L) {
            lua_pushcfunction(L, lua_filewatch::close_subscription);
            lua_setfield(L, -2, "__close");
            lua_newtable(L);
            lua_pushcfunction(L, lua_filewatch::close_subscription);
            lua_setfield(L, -2, "close");
            lua_pushcfunction(L, lua_filewatch::changes);
            lua_setfield(L, -2, "changes");
            lua_setfield(L, -2, "__index");
        };
    };
    template <>
    struct udata<filewatch::batch> {
        static inline auto metatable = [](lua_State* L) {
            lua_pushcfunction(L, lua_filewatch::next_change);
            lua_setfield(L, -2, "__call");
        };
    };
    template <>
    struct udata<filewatch::watch> {
        static inline int nupvalue   = 1;
        static inline auto metatable = bee::lua_filewatch::metatable;
    };
}
