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
        path_view_ref(lua_State* L, int idx) {
            if (lua_type(L, idx) == LUA_TSTRING) {
                auto str = lua::checkstrview(L, idx);
#if defined(_WIN32)
                if (auto e = check_path(str, str_); e != path_error::none) {
                    error_ = e;
                }
#else
                if (auto e = check_path(str); e != path_error::none) {
                    error_ = e;
                    return;
                }
                view_ = str;
#endif
            } else {
#if defined(_WIN32)
                str_ = lua::checkudata<fs::path>(L, idx).native();
#else
                view_ = lua::checkudata<fs::path>(L, idx).native();
#endif
            }
        }
        operator path_view() const noexcept {
            assert(error_ == path_error::none);
#if defined(_WIN32)
            return str_;
#else
            return view_;
#endif
        }
        path_error error() const noexcept {
            return error_;
        }

    private:
#if defined(_WIN32)
        std::wstring str_;
#else
        path_view view_;
#endif
        path_error error_ = path_error::none;
    };
}
