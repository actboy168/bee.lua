local lm = require "luamake"

lm:required_version "1.6"

lm.compile_commands = "$builddir"

lm.lua = lm.lua or "55"

lm.lua_unwind = lm.lua_unwind or "throw"
if lm.lua_unwind == "fast" then
    if lm.compiler ~= "msvc" or lm.sanitize then error("-lua_unwind fast requires MSVC without ASan") end
elseif lm.lua_unwind ~= "longjmp" and lm.lua_unwind ~= "throw" then
    error("Expected -lua_unwind longjmp, fast or throw")
end

-- 补丁注册表：补丁文件约定为 3rd/lua-patch/<dir>/lua<ver>.patch；
-- flag 是可选的命令行开关（luamake -<flag>），省略则始终启用。
local lua_patches <const> = {
    { flag = "optchain", dir = "optchain" },
}
-- C++ selects Lua's own LUAI_THROW / LUAI_TRY in ldo.c. The VM can
-- return directly for a plain coroutine.yield without crossing C frames.
if lm.lua_unwind == "throw" then
    lua_patches[#lua_patches+1] = { dir = "returnyield" }
end

-- 官方 Lua 源码整树复制 + 按序 git apply，实现见 compile/apply_patch.lua
require("compile.apply_patch").setup("3rd/lua"..lm.lua, lua_patches)
lm.luacore = lm.lua_unwind == "throw" and lm:path("3rd/lua-patch/onelua_cpp.cpp") or lm.luadir / "onelua.c"

local function macos_version()
    local cxx = lm.cxx or "c++17"
    local version = cxx:match "^c%+%+(.+)$"
    if version == "17" then
        return "macos10.15"
    else
        return "macos13.3"
    end
end

lm:conf {
    c = "c11",
    cxx = "c++17",
    rtti = "off",
    windows = {
        defines = "_WIN32_WINNT=0x0602",
    },
    msvc = {
        -- Allow C++ exceptions to cross Lua's extern "C" declarations.
        flags = { "/utf-8", lm.lua_unwind == "throw" and "/EHsc-" },
        ldflags = lm.mode == "debug" and lm.arch == "x86_64" and {
            "/STACK:"..0x160000
        },
    },
    macos = {
        flags = "-Wunguarded-availability",
        sys = macos_version(),
    },
    linux = {
        crt = "static",
        flags = "-fPIC",
        ldflags = {
            "-Wl,-E",
            "-static-libgcc",
        },
    },
    netbsd = {
        crt = "static",
        ldflags = "-Wl,-E",
    },
    freebsd = {
        crt = "static",
        ldflags = "-Wl,-E",
    },
    openbsd = {
        crt = "static",
        ldflags = "-Wl,-E",
    },
    android = {
        ldflags = "-Wl,-E",
    },
}

if lm.sanitize then
    lm:conf {
        mode = "debug",
        flags = "-fsanitize=address",
        clang_cl = {
            mode = "release",
        },
        gcc = {
            ldflags = "-fsanitize=address"
        },
        clang = {
            ldflags = "-fsanitize=address"
        }
    }
    lm:msvc_copydll "sanitize-dll" {
        type = "asan",
        outputs = "$bin"
    }
end

lm:source_set "source_lua" {
    objdeps = "apply_lua_patch",
    includes = {
        lm.luadir,
        "3rd/lua-patch",
    },
    sources = lm.luacore,
    defines = "MAKE_LIB",
    visibility = "default",
    windows = {
        defines = "LUA_BUILD_AS_DLL",
    },
    macos = {
        defines = "LUA_USE_MACOSX",
    },
    linux = {
        defines = "LUA_USE_LINUX",
    },
    netbsd = {
        -- Lua sets _XOPEN_SOURCE, so NetBSD needs _ISOC99_SOURCE for LLONG_MAX in C++.
        defines = { "LUA_USE_LINUX", "_ISOC99_SOURCE" },
    },
    freebsd = {
        defines = "LUA_USE_LINUX",
    },
    openbsd = {
        defines = "LUA_USE_LINUX",
    },
    android = {
        defines = "LUA_USE_LINUX",
    },
    msvc = lm.lua_unwind == "fast" and {
        defines = "BEE_FAST_SETJMP",
        sources = ("3rd/lua-patch/fast_setjmp_%s.s"):format(lm.arch),
    }
}

lm:source_set "source_bee" {
    sources = "3rd/fmt/format.cc",
}

local OS = {
    "win",
    "posix",
    "osx",
    "linux",
    "bsd",
}

local function need(lst)
    local map = {}
    if type(lst) == "table" then
        for _, v in ipairs(lst) do
            map[v] = true
        end
    else
        map[lst] = true
    end
    local t = {}
    for _, v in ipairs(OS) do
        if not map[v] then
            t[#t+1] = "!bee/**/*_"..v..".cpp"
            t[#t+1] = "!bee/"..v.."/**/*.cpp"
        end
    end
    return t
end

lm:source_set "source_bee" {
    objdeps = "apply_lua_patch",
    includes = {
        ".",
        lm.luadir,
    },
    sources = "bee/**/*.cpp",
    msvc = lm.analyze and {
        flags = "/analyze",
    },
    gcc = lm.analyze and {
        flags = {
            "-fanalyzer",
            "-Wno-analyzer-use-of-uninitialized-value"
        },
    },
    windows = {
        sources = need "win"
    },
    macos = {
        sources = {
            need {
                "osx",
                "posix",
            },
            lm.async_backend == "kqueue" and {
                "!bee/async/async_osx.cpp",
                "bee/async/async_bsd.cpp"
            },
        },
        defines = lm.async_backend == "kqueue" and "BEE_ASYNC_BACKEND_KQUEUE",
    },
    ios = {
        sources = {
            "!bee/filewatch/**/",
            need {
                "osx",
                "posix",
            }
        }
    },
    linux = {
        sources = {
            "!bee/crash/linux/**/",
            need {
                "linux",
                "posix",
            },
            lm.async_backend == "epoll" and {
                "!bee/async/async_uring_linux.cpp",
            },
        },
        defines = lm.async_backend == "epoll" and "BEE_ASYNC_BACKEND_EPOLL",
    },
    android = {
        sources = need {
            "linux",
            "posix",
        }
    },
    netbsd = {
        sysincludes = "/usr/pkg/include",
        sources = need {
            "bsd",
            "posix",
        }
    },
    freebsd = {
        sysincludes = "/usr/local/include",
        sources = need {
            "bsd",
            "posix",
        }
    },
    openbsd = {
        sysincludes = "/usr/local/include/inotify",
        sources = need {
            "bsd",
            "posix",
        }
    }
}

lm:source_set "source_bee" {
    objdeps = "apply_lua_patch",
    includes = {
        ".",
        lm.luadir,
    },
    defines = {
        lm.EXE ~= "lua" and "BEE_STATIC",
    },
    sources = {
        "binding/*.cpp",
        "3rd/lua-patch/bee_newstate.c",
    },
    msvc = lm.analyze and {
        flags = "/analyze",
    },
    gcc = lm.analyze and {
        flags = {
            "-fanalyzer",
            "-Wno-analyzer-use-of-uninitialized-value"
        },
    },
    windows = {
        defines = "_CRT_SECURE_NO_WARNINGS",
        sources = {
            "binding/port/lua_windows.cpp",
        },
        links = {
            "advapi32",
            "ntdll",
            "ws2_32",
            "ole32",
            "user32",
            "version",
            "synchronization",
            "secur32",
            "crypt32",
            "ncrypt",
            lm.arch == "x86" and "dbghelp",
        },
    },
    mingw = {
        links = {
            "uuid",
            "stdc++fs"
        }
    },
    linux = {
        ldflags = "-pthread",
        links = {
            "stdc++fs",
            "ssl",
            "crypto",
            --"unwind",
            --"bfd",
        }
    },
    macos = {
        frameworks = {
            "Foundation",
            "CoreFoundation",
            "CoreServices",
            "Security",
        }
    },
    ios = {
        sources = {
            "!binding/lua_filewatch.cpp",
            "!binding/lua_tls.cpp",
        },
        frameworks = "Foundation",
    },
    android = {
        sources = "!binding/lua_tls.cpp",
    },
    netbsd = {
        links = { ":libinotify.a", "ssl", "crypto" },
        linkdirs = "/usr/pkg/lib",
        ldflags = "-pthread"
    },
    freebsd = {
        links = { "inotify", "ssl", "crypto" },
        linkdirs = "/usr/local/lib",
        ldflags = "-pthread"
    },
    openbsd = {
        links = { ":libinotify.a", "ssl", "crypto" },
        linkdirs = "/usr/local/lib/inotify",
        ldflags = "-pthread"
    },
}

if lm.os == "windows" then
    lm:source_set "bee_utf8_crt" {
        includes = ".",
        sources = "3rd/lua-patch/bee_utf8_crt.cpp",
    }
end
