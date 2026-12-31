#pragma once

#include <bee/reflection.h>

#include <cstdint>
#include <lua.hpp>
#include <new>
#include <optional>
#include <type_traits>
#include <utility>

namespace bee::lua {
    union lua_maxalign_t {
        LUAI_MAXALIGN;
    };
    constexpr inline size_t lua_maxalign = std::alignment_of_v<lua_maxalign_t>;
    template <typename T>
    T* udata_align(void* storage) {
        if constexpr (std::alignment_of_v<T> > lua_maxalign) {
            uintptr_t mask = (uintptr_t)(std::alignment_of_v<T> - 1);
            storage        = (void*)(((uintptr_t)storage + mask) & ~mask);
            return static_cast<T*>(storage);
        } else {
            return static_cast<T*>(storage);
        }
    }
    template <typename T>
    T* udata_new(lua_State* L, int nupvalue) {
        if constexpr (std::alignment_of_v<T> > lua_maxalign) {
            void* storage = lua_newuserdatauv(L, sizeof(T) + std::alignment_of_v<T>, nupvalue);
            return udata_align<T>(storage);
        } else {
            void* storage = lua_newuserdatauv(L, sizeof(T), nupvalue);
            return udata_align<T>(storage);
        }
    }
    template <typename T>
    T& toudata(lua_State* L, int arg) {
        return *udata_align<T>(lua_touserdata(L, arg));
    }
    template <typename T>
    T& checkudata(lua_State* L, int arg) {
        return *udata_align<T>(luaL_checkudata(L, arg, reflection::name_v<T>.data()));
    }
    template <typename T>
    int udata_destroy(lua_State* L) {
        toudata<T>(L, 1).~T();
        return 0;
    }

    template <typename T>
    struct udata {};
    template <typename T, typename = void>
    struct udata_has_nupvalue : std::false_type {};
    template <typename T>
    struct udata_has_nupvalue<T, std::void_t<decltype(udata<T>::nupvalue)>> : std::true_type {};

    // Publish only fully initialized metatables. A failed first allocation must
    // not leave a registry entry without its finalizer for the next attempt.
    template <typename Init>
    void getmetatable(lua_State* L, const char* name, Init init) {
        if (luaL_getmetatable(L, name) != LUA_TNIL) {
            return;
        }
        lua_pop(L, 1);
        lua_createtable(L, 0, 3);
        lua_pushstring(L, name);
        lua_setfield(L, -2, "__name");
        init(L);
        lua_pushvalue(L, -1);
        lua_setfield(L, LUA_REGISTRYINDEX, name);
    }
    template <typename T>
    void getmetatable(lua_State* L) {
        getmetatable(L, reflection::name_v<T>.data(), [](lua_State* L) {
            if constexpr (!std::is_trivially_destructible_v<T>) {
                lua_pushcfunction(L, udata_destroy<T>);
                lua_setfield(L, -2, "__gc");
            }
            udata<T>::metatable(L);
        });
    }

    template <typename T, typename... Args>
    T& newudata(lua_State* L, Args&&... args) {
        int nupvalue = 0;
        if constexpr (udata_has_nupvalue<T>::value) {
            nupvalue = udata<T>::nupvalue;
        }
        T* o = udata_new<T>(L, nupvalue);
        getmetatable<T>(L);
        // No allocating Lua call between construction and installing __gc.
        new (o) T(std::forward<Args>(args)...);
        lua_setmetatable(L, -2);
        return *o;
    }

    // For scratch objects that must survive calls into Lua. The slot must
    // stay on the stack until the C function returns. __close releases the
    // value promptly, __gc also covers an abandoned coroutine.
    template <typename T>
    struct scoped_value {
        std::optional<T> value;
    };
    template <typename T>
    struct udata<scoped_value<T>> {
        static int close(lua_State* L) {
            toudata<scoped_value<T>>(L, 1).value.reset();
            return 0;
        }
        static void metatable(lua_State* L) {
            lua_pushcfunction(L, close);
            lua_setfield(L, -2, "__close");
        }
    };
    template <typename T, typename... Args>
    T& scoped(lua_State* L, Args&&... args) {
        auto& slot = newudata<scoped_value<T>>(L);
        lua_toclose(L, -1);
        return slot.value.emplace(std::forward<Args>(args)...);
    }
}
