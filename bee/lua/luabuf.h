#pragma once

#include <lua.hpp>

#include <cstddef>
#include <utility>

namespace bee::lua {
    // A buffer allocated with Lua's allocator. When ownership passes to a
    // Lua 5.5 external string, Lua frees it even if the header allocation fails.
    struct luabuf {
        void* ud = nullptr;
        lua_Alloc alloc = nullptr;
        char* buf = nullptr;
        size_t size = 0;

        luabuf() = default;
        luabuf(lua_Alloc alloc, void* ud, size_t len)
            : ud(ud)
            , alloc(alloc)
            , buf(static_cast<char*>(alloc(ud, nullptr, 0, len + 1)))
            , size(len + 1) {}
        luabuf(const luabuf&) = delete;
        luabuf& operator=(const luabuf&) = delete;
        ~luabuf() {
            reset();
        }
        void reset() noexcept {
            if (buf) alloc(ud, std::exchange(buf, nullptr), size, 0);
        }
#if LUA_VERSION_NUM >= 505
        char* release(size_t len) {
            // Match the size Lua passes back to the allocator on a short read.
            if (size != len + 1) {
                auto* p = static_cast<char*>(alloc(ud, buf, size, len + 1));
                if (!p) return nullptr;
                buf = p;
            }
            buf[len] = '\0';
            return std::exchange(buf, nullptr);
        }
#endif
    };
}
