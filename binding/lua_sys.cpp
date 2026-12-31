#include <bee/lua/binding.h>
#include <bee/lua/error.h>
#include <bee/lua/file.h>
#include <bee/lua/module.h>
#include <bee/lua/path_view_ref.h>
#include <bee/nonstd/filesystem.h>
#include <bee/sys/file_handle.h>
#include <bee/sys/path.h>

#include <cerrno>
#include <optional>
#include <utility>

namespace bee::lua {
    fs::path& new_path(lua_State* L);
}

namespace bee::lua_sys {
    static bool assign_path(fs::path& out, std::optional<fs::path> path) {
        if (!path) {
            return false;
        }
        out = std::move(*path);
        return true;
    }

    static int exe_path(lua_State* L) {
        auto& out = lua::new_path(L);
        if (!assign_path(out, sys::exe_path())) {
            return lua::return_sys_error(L, "exe_path");
        }
        return 1;
    }

    static int dll_path(lua_State* L) {
        auto& out = lua::new_path(L);
        if (!assign_path(out, sys::dll_path())) {
            return lua::return_sys_error(L, "dll_path");
        }
        return 1;
    }

    template <file_handle (*open)(path_view)>
    static file_handle open_path(lua_State* L) {
        path_error error;
        {
            path_view_ref path(L, 1);
            error     = path.error();
            if (error == path_error::none) {
                return open(path);
            }
        }
        luaL_argerror(L, 1, path_error_message(error));
        return {};
    }

    static int filelock(lua_State* L) {
        luaL_checkany(L, 1);
        auto& file = lua::newfile(L);
        auto fd    = open_path<file_handle::lock>(L);
        if (!fd) {
            return lua::return_sys_error(L, "filelock");
        }
        file = fd.to_file(file_handle::mode::write);
        if (!file) {
            const int err = errno;
            fd.close();
            lua_pushnil(L);
            lua::push_crt_error(L, "filelock", err);
            return 2;
        }
        return 1;
    }

    static int fullpath(lua_State* L) {
        luaL_checkany(L, 1);
        auto& out = lua::new_path(L);
        auto fd   = open_path<file_handle::open_link>(L);
        if (!fd) {
            return lua::return_sys_error(L, "fullpath");
        }
        const bool ok = assign_path(out, fd.path());
        fd.close();
        if (!ok) {
            return lua::return_sys_error(L, "fullpath");
        }
        return 1;
    }

    static int luaopen(lua_State* L) {
        static luaL_Reg lib[] = {
            { "exe_path", exe_path },
            { "dll_path", dll_path },
            { "filelock", filelock },
            { "fullpath", fullpath },
            { NULL, NULL },
        };
        luaL_newlibtable(L, lib);
        luaL_setfuncs(L, lib, 0);

        return 1;
    }
}

DEFINE_LUAOPEN(sys)
