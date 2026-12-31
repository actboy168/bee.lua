#include <bee/lua/array.h>
#include <bee/lua/file.h>
#include <bee/lua/udata.h>
#include <bee/subprocess/common.h>
#include <bee/utility/hybrid_array.h>

#include "lua_lifetime.h"

static bool fail_init;

template <>
struct bee::lua::udata<owner> {
    static void metatable(lua_State* L) {
        if (fail_init) luaL_error(L, "metatable failure");
    }
};

static int create(lua_State* L) {
    bee::lua::newudata<owner>(L);
    return 1;
}

static int scratch(lua_State* L) {
    bee::lua::scoped<owner>(L);
    CHECK(owner::alive == 1);
    switch (lua_tointeger(L, 1)) {
    case 1:
        return luaL_error(L, "error after construction");
    case 2:
        return lua_yield(L, 0);
    }
    return 0;
}

static void test_userdata(lua_State* L) {
    fail_init = true;
    lua_pushcfunction(L, create);
    CHECK(lua_pcall(L, 0, 1, 0) == LUA_ERRRUN);
    lua_pop(L, 1);
    CHECK(owner::alive == 0);
    fail_init = false;
    lua_pushcfunction(L, create);
    CHECK(lua_pcall(L, 0, 1, 0) == LUA_OK);
    CHECK(owner::alive == 1);
    lua_pop(L, 1);
    lua_gc(L, LUA_GCCOLLECT);
    CHECK(owner::alive == 0);

    for (int mode = 0; mode < 2; ++mode) {
        lua_pushcfunction(L, scratch);
        lua_pushinteger(L, mode);
        CHECK(lua_pcall(L, 1, 0, 0) == (mode ? LUA_ERRRUN : LUA_OK));
        CHECK(owner::alive == 0);
        lua_settop(L, 0);
    }
    // An unreachable suspended thread is collected without running __close.
    lua_State* co = lua_newthread(L);
    lua_pushcfunction(co, scratch);
    lua_pushinteger(co, 2);
    int results = 0;
    CHECK(lua_resume(co, nullptr, 1, &results) == LUA_YIELD);
    CHECK(owner::alive == 1);
    lua_pop(L, 1);
    lua_gc(L, LUA_GCCOLLECT);
    CHECK(owner::alive == 0);
}

static void test_arrays(lua_State* L) {
    using array = bee::hybrid_array<int, 16, int*>;
    static_assert(std::is_trivially_destructible_v<array>);
    static_assert(!std::is_copy_constructible_v<bee::hybrid_array<int, 16>>);
    for (size_t n : { 0, 16, 17 }) {
        array a(n, [L](size_t size) { return bee::lua::newarray<int>(L, size).data(); });
        CHECK(lua_gettop(L) == (n > 16));
        bee::hybrid_array<int, 16> b(n);
        for (size_t i = 0; i < n; ++i) {
            a[i] = b[i] = static_cast<int>(i);
            CHECK(a.data()[i] == b.data()[i]);
        }
        lua_settop(L, 0);
    }
}

// An exception can run every destructor and still leak a duplicated handle.
// After the original writer closes, the reader must see EOF without a GC.
static void test_failed_redirect(lua_State* L) {
    CHECK(luaL_loadstring(L, R"(
        local writer <close> = ...
        local marker = {}
        local args = setmetatable({ "unused", stdout = writer }, {
            __index = function (_, k)
                if k == "stderr" then error(marker, 0) end
            end
        })
        local ok, err = pcall(require("bee.subprocess").spawn, args)
        assert(not ok and err == marker)
    )") == LUA_OK);
    auto& writer = bee::lua::newfile(L);
    auto pipe    = bee::subprocess::pipe::open();
    CHECK(pipe);
    writer = pipe.wr.to_file(bee::file_handle::mode::write);
    CHECK(writer);
    CHECK(bee::subprocess::pipe::peek(pipe.rd) == 0);
    CHECK(lua_pcall(L, 1, 0, 0) == LUA_OK);
    CHECK(bee::subprocess::pipe::peek(pipe.rd) == -1);
    pipe.rd.close();
}

// Track one 64 KiB receive buffer. Deny the string allocation after a
// short read, including Lua's retry following an emergency GC.
struct allocation {
    lua_Alloc real;
    void* ud;
    void* data = nullptr;
    size_t size = 0;
    bool fail;
    int denied = 0;
    int released = 0;
};

static void* allocate(void* ud, void* ptr, size_t oldsize, size_t size) {
    auto& a = *static_cast<allocation*>(ud);
    if (ptr && ptr == a.data) {
        CHECK(a.size == oldsize);
        a.data = a.real(a.ud, ptr, oldsize, size);
        a.size = size;
        if (size == 0) ++a.released;
        return a.data;
    }
    if (!ptr && size == 65537) {
        a.size = size;
        a.data = a.real(a.ud, nullptr, oldsize, size);
        return a.data;
    }
    if (a.fail && a.data && size > oldsize && !ptr) {
        ++a.denied;
        return nullptr;
    }
    return a.real(a.ud, ptr, oldsize, size);
}

enum class completion { success, fail, stop, abandon };

static void test_file_read(completion mode) {
    allocation a {};
    lua_State* L = luaL_newstate();
    CHECK(L);
    luaL_openlibs(L);
    CHECK(luaL_dostring(L, R"(
        local loop = assert(require('bee.async').create(1))
        local file = assert(io.open('test/test_lua.lua', 'rb'))
        assert(loop:associate_file(file))
        return function()
            assert(loop:submit_file_read(file, 65536, 0, 'read'))
            return loop:wait(1000), loop
        end
    )") == LUA_OK);
    a.real = lua_getallocf(L, &a.ud);
    lua_setallocf(L, allocate, &a);
    CHECK(lua_pcall(L, 0, 2, 0) == LUA_OK);
    CHECK(a.data && a.released == 0);
    if (mode == completion::stop) {
        lua_getfield(L, -1, "stop");
        lua_pushvalue(L, -2);
        CHECK(lua_pcall(L, 1, 0, 0) == LUA_OK);
    } else if (mode != completion::abandon) {
        lua_pop(L, 1);
        a.fail = mode == completion::fail;
        int status = lua_pcall(L, 0, 5, 0);
        a.fail = false;
        CHECK(status == (mode == completion::fail ? LUA_ERRMEM : LUA_OK));
        CHECK(mode == completion::fail ? a.denied > 0 : lua_rawlen(L, -2) > 0);
    }
    lua_settop(L, 0);
    lua_gc(L, LUA_GCCOLLECT);
    lua_gc(L, LUA_GCCOLLECT);
    CHECK(a.released == 1);
    lua_close(L);
    CHECK(a.released == 1);
}

#if LUA_VERSION_NUM >= 505
static void test_receive(bool fail) {
    allocation a {};
    lua_State* L = luaL_newstate();
    CHECK(L);
    luaL_openlibs(L);
    CHECK(luaL_dostring(L, R"(
        local from, to = assert(require('bee.socket').pair())
        local poll <close> = require('bee.select').create()
        poll:event_add(to, require('bee.select').SELECT_READ)
        assert(from:send('x') == 1)
        poll:wait(1000)
        return from, to.recv, to, 65536
    )") == LUA_OK);
    a.real = lua_getallocf(L, &a.ud);
    a.fail = fail;
    lua_setallocf(L, allocate, &a);
    int status = lua_pcall(L, 2, 1, 0);
    a.fail = false;
    CHECK(status == (fail ? LUA_ERRMEM : LUA_OK));
    CHECK(fail ? a.denied > 0 : lua_rawlen(L, -1) == 1);
    lua_close(L);
    CHECK(a.released == 1);
}
#endif

int main() {
    lua_State* L = luaL_newstate();
    CHECK(L);
    luaL_openlibs(L);
    test_userdata(L);
    test_arrays(L);
    test_failed_redirect(L);
    lua_close(L);
    CHECK(owner::alive == 0);
    test_file_read(completion::success);
    test_file_read(completion::fail);
    test_file_read(completion::stop);
    test_file_read(completion::abandon);
#if LUA_VERSION_NUM >= 505
    test_receive(false);
    test_receive(true);
#endif
    std::puts(LUA_VERSION " lifetime tests OK");
}
