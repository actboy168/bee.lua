local lm = require "luamake"

lm:src "source_bootstrap" {
    defines = "BEE_STATIC",
    includes = {
        ".",
        lm.luadir,
    },
    objdeps = "apply_lua_patch",
    sources = {
        "bootstrap/main.cpp",
        "bootstrap/bootstrap_init.cpp",
    },
    windows = {
        deps = "bee_utf8_crt",
    },
    macos = {
        defines = "LUA_USE_MACOSX",
        links = { "m", "dl" },
    },
    linux = {
        defines = "LUA_USE_LINUX",
        links = { "m", "dl" }
    },
    netbsd = {
        defines = "LUA_USE_LINUX",
        links = "m",
    },
    freebsd = {
        defines = "LUA_USE_LINUX",
        links = "m",
    },
    openbsd = {
        defines = "LUA_USE_LINUX",
        links = "m",
    },
    android = {
        defines = "LUA_USE_LINUX",
        links = { "m", "dl" }
    },
}

lm:executable "bootstrap" {
    bindir = "$bin",
    deps = {
        "source_bee",
        "source_lua",
        "source_bootstrap",
    },
    windows = {
        sources = "bootstrap/bootstrap.rc",
    },
    msvc = {
        ldflags = "/IMPLIB:$obj/bootstrap.lib"
    },
    mingw = {
        ldflags = "-Wl,--out-implib,$obj/bootstrap.lib"
    },
}

lm:copy "copy_script" {
    inputs = "bootstrap/main.lua",
    outputs = "$bin/main.lua",
    deps = "bootstrap",
}

-- Native tests are explicit build targets. Only the C++ VM may unwind
-- through the automatic objects in lua_unwind.cpp.
lm:executable "lua_lifetime_test" {
    deps = { "source_bee", "source_lua" },
    objdeps = "apply_lua_patch",
    includes = { ".", lm.luadir },
    sources = { "bootstrap/bootstrap_init.cpp", "test/lua_lifetime.cpp" },
    defines = "BEE_STATIC",
    windows = { deps = "bee_utf8_crt" },
    linux = { links = { "m", "dl" } },
    macos = { links = { "m", "dl" } },
}

if lm.lua_unwind == "throw" then
    lm:executable "lua_unwind_test" {
        deps = "source_lua",
        objdeps = "apply_lua_patch",
        includes = lm.luadir,
        sources = "test/lua_unwind.cpp",
        windows = { deps = "bee_utf8_crt" },
        linux = { links = { "m", "dl" } },
        macos = { links = { "m", "dl" } },
    }
end

if not lm.notest then
    local exe = lm.os == "windows" and ".exe" or ""
    local tests = {}
    local fs = require "bee.filesystem"
    local rootdir = fs.path(lm.workdir)
    for _, dir in ipairs { "test", "lualib" } do
        for file in fs.pairs_r(rootdir / dir) do
            if file:extension() == ".lua" then
                tests[#tests+1] = fs.relative(file, rootdir):lexically_normal():string()
            end
        end
    end
    table.sort(tests)

    lm:rule "test" {
        args = { "$bin/bootstrap"..exe, "@test/test.lua", "--touch", "$out" },
        description = "Run test.",
        pool = "console",
    }
    lm:build "test" {
        rule = "test",
        deps = { "bootstrap", "copy_script" },
        inputs = tests,
        outputs = "$obj/test.stamp",
    }
end

lm:default {
    "copy_script",
    not lm.notest and "test",
    lm.compiler == "msvc" and lm.sanitize and "sanitize-dll",
}
