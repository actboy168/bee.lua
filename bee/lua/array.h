#pragma once

#include <bee/lua/udata.h>
#include <bee/utility/span.h>

#include <cstddef>
#include <limits>
#include <memory>
#include <type_traits>

namespace bee::lua {
    // The Lua stack owns the storage. Keep the userdata on the stack for
    // the lifetime of this view, including while checking later arguments.
    template <typename T>
    span<T> newarray(lua_State* L, size_t n) {
        static_assert(std::is_trivial_v<T> && alignof(T) <= lua_maxalign);
        if (n > (std::numeric_limits<size_t>::max)() / sizeof(T)) {
            luaL_error(L, "array size overflow");
        }
        auto* data = static_cast<T*>(lua_newuserdatauv(L, n * sizeof(T), 0));
        std::uninitialized_default_construct_n(data, n);
        return { data, n };
    }
}
