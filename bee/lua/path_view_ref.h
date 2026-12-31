#pragma once

#include <bee/lua/binding.h>
#include <bee/lua/path_check.h>
#include <bee/lua/udata.h>
#include <bee/nonstd/filesystem.h>
#include <bee/utility/path_view.h>

#include <lua.hpp>

#include <cassert>

namespace bee {
    class path_view_ref {
    public:
        path_view_ref() noexcept = default;
        path_view_ref(lua_State* L, int idx)
            : path_view_ref(get(L, idx)) {}

        operator path_view() const noexcept {
            assert(error_ == path_error::none);
            return str_;
        }

        path_error error() const noexcept {
            return error_;
        }

    private:
        // Validate Lua arguments before constructing the owning string.
        static path_view_ref get(lua_State* L, int idx) {
            if (lua_type(L, idx) == LUA_TSTRING) {
                return path_view_ref(lua::checkstrview(L, idx));
            }
            return path_view_ref(lua::checkudata<fs::path>(L, idx));
        }
        explicit path_view_ref(const fs::path& path)
            : str_(path.native()) {}
        explicit path_view_ref(std::string_view str) {
#if defined(_WIN32)
            error_ = check_path(str, str_);
#else
            error_ = check_path(str);
            if (error_ == path_error::none) {
                str_.assign(str);
            }
#endif
        }

        // A field returned by __index may no longer be rooted after lua_pop.
        std::basic_string<path_view::value_type> str_;
        path_error error_ = path_error::none;
    };
}
