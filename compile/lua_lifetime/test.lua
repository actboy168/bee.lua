local fs = require "bee.filesystem"
local compile = require "compile.lua_lifetime.compile"
local review = require "compile.lua_lifetime.review"

-- Compile real examples: Clang must still emit unwind paths for extern "C".
local sources <const> = {
    ["binding/calls.cpp"] = [[
#include <lua.hpp>
struct Owner { ~Owner(); };
extern int helper(lua_State*);
extern void pop_twice(lua_State*);
extern int done(lua_State*, int, lua_KContext);
int raise(lua_State* L) { Owner o; return luaL_error(L, "error"); }
int chained(lua_State* L) { Owner o; return helper(L); }
void nested(lua_State* L) noexcept { pop_twice(L); }
int suspend(lua_State* L) { Owner o; return lua_yield(L, 0); }
int continuation(lua_State* L) { Owner o; return lua_pcallk(L, 0, 0, 0, 42, done); }
int allocate(lua_State* L) { Owner o; lua_pushstring(L, "text"); return 1; }
int terminate(lua_State* L) noexcept { return lua_error(L); }
int caught(lua_State* L) { try { Owner o; return lua_error(L); } catch (...) { return 0; } }
int rethrow(lua_State* L) { Owner o; if (lua_pcall(L, 0, 0, 0)) return lua_error(L); return 0; }
int temporary(lua_State* L) { return (static_cast<void>(Owner{}), lua_error(L)); }
int closing(lua_State* L) { Owner o; lua_settop(L, 1); return 0; }
int twice(lua_State* L) { Owner o; lua_getfield(L, 1, "a"); return lua_getfield(L, 1, "b"); }
int callk(lua_State* L) { Owner o; lua_callk(L, 0, 0, 0, done); return 0; }
int regular_call(lua_State* L) { Owner o; lua_call(L, 0, 0); return 0; }
int ended(lua_State* L) { { Owner o; } return lua_error(L); }
int protected_call(lua_State* L) { Owner o; return lua_pcall(L, 0, 0, 0); }
int resume(lua_State* L) { Owner o; int n; return lua_resume(L, nullptr, 0, &n); }
int light_func(lua_State* L) { Owner o; lua_pushcfunction(L, light_func); return 1; }
int check_first(lua_State* L) { luaL_checkinteger(L, 1); Owner o; return 0; }
void unref(lua_State* L, int ref) { Owner o; luaL_unref(L, 1, ref); }
int unknown(lua_State* L, lua_CFunction f) { Owner o; return f(L); }
]],
    ["binding/helper.cpp"] = [[
#include <lua.hpp>
int helper(lua_State* L) { return lua_getfield(L, 1, "field"); }
void pop_twice(lua_State* L) { lua_pop(L, 1); lua_pop(L, 1); }
]],
}

local function test_database(dir)
    local path = (dir / "test-commands.json"):string()
    local function mode(vm, options)
        do
            local f <close> = assert(io.open(path, "wb"))
            f:write('[\n')
            for file, command in pairs(vm) do
                f:write(('{\n"file": "%s",\n"command": "%s"\n},\n'):format(file, command))
            end
            f:write(('{\n"file": "binding/calls.cpp",\n"command": "cl /std:c++17 %s"\n}\n]\n')
                :format(options or "/EHsc /EHsc-"))
        end
        local _, value = compile.database(path)
        return value
    end
    local c = "build/patched/lua55/onelua.c"
    local cpp = "3rd/lua-patch/onelua_cpp.cpp"
    local vm = { [cpp] = "cl /DMAKE_LIB /EHsc /EHsc-", ["linit.c"] = "cl /DMAKE_LIB", [c] = "cl /DMAKE_LUAC" }
    assert(mode(vm) == "throw")
    assert(mode({ [c] = "cc -DMAKE_LIB" }) == "longjmp")
    assert(mode({ [c] = "cl /DMAKE_LIB /DBEE_FAST_SETJMP" }) == "fast")
    assert(mode({}) == "unknown")
    assert(mode(vm, "/EHsc- -fno-exceptions") == "unknown")
    if require("bee.platform").os == "windows" then
        assert(mode(vm, "/EHsc") == "unknown")
    end
    vm[c] = "cc -DMAKE_LIB"
    assert(mode(vm) == "unknown")
end

return function(opt)
    fs.create_directories(opt.out)
    test_database(fs.absolute(opt.out))
    for _, version in ipairs { "54", "55" } do
        local dir = fs.absolute(fs.path(opt.out) / ("test"..version))
        fs.create_directories(dir / "binding")
        local units = {}
        for name, content in pairs(sources) do
            local f <close> = assert(io.open((dir / name):string(), "wb"))
            f:write(content)
            units[#units+1] = {
                dir = dir:string(), file = name,
                flags = { "-I"..fs.absolute("3rd/lua"..version):string() },
            }
        end
        local expected = {
            raise = "error", chained = "error", suspend = "yield", continuation = "yield",
            allocate = "allocation", terminate = "error", caught = "error", rethrow = "error", temporary = "error",
            closing = "conditional", unknown = "indirect", callk = "yield", regular_call = "error",
        }
        local repeated, nested = 0, 0
        local rows = review.scan(compile.emit({ jobs = opt.jobs, clang = opt.clang, out = dir:string() }, units))
        for _, row in ipairs(rows) do
            if row.caller == "unknown" then
                assert(review.assess(row, "throw") == "indirect")
            elseif row.caller == "terminate" or row.caller == "caught" or row.caller == "nested" then
                assert(review.assess(row, "throw") == "boundary", row.cleanup)
            else
                assert(review.assess(row, "fast") == "longjmp", row.path)
                assert(review.assess(row, "longjmp") == "longjmp", row.path)
                assert(review.assess(row, "throw") == "unwinds", row.path)
                assert(review.assess(row, "unknown") == "unknown", row.path)
            end
            if row.caller == "twice" then
                assert(row.kind == "error")
                repeated = repeated + 1
            elseif row.caller == "nested" then
                assert(row.kind == "conditional" and row.path:find "pop_twice%(.+lua_settop")
                nested = nested + 1
            else
                assert(expected[row.caller] == row.kind, row.kind.." "..row.path)
                expected[row.caller] = nil
            end
            if row.caller == "callk" then assert(row.possible == "yield,error") end
            if row.caller == "raise" then assert(row.cleanup:find "~Owner") end
            if row.caller == "terminate" then assert(row.cleanup:find "terminate") end
            if row.caller == "chained" then assert(row.path:find "helper%(.+lua_getfield") end
        end
        assert(repeated == 2 and nested == 2, "Expected both direct and nested calls on the same line")
        assert(not next(expected), "Missing warning for "..tostring(next(expected)))
        print("Lua "..version..": 12 destructor paths, 4 exception boundaries, 6 clean and 1 indirect call, OK")
    end
end
