local lm = require "luamake"

lm:required_version "1.6"

local windows <const> = lm.os == "windows"
lm:executable "lock_test" {
    cxx = "c++17",
    rootdir = "../..",
    includes = { "." },
    sources = {
        "test/lock/lock_test.cpp",
        "bee/thread/spinlock.cpp",
        "bee/thread/atomic_sync.cpp",
        windows and "bee/thread/simplethread_win.cpp" or "bee/thread/simplethread_posix.cpp",
    },
    windows = {
        defines = "_WIN32_WINNT=0x0602",
        links = { "ntdll", "synchronization" },
    },
    ldflags = not windows and "-pthread",
}

lm:rule "lock_run" {
    args = { windows and "$bin/lock_test.exe" or "$bin/lock_test" },
    description = "Run lock tests.",
    pool = "console",
}
lm:build "lock_run" {
    rule = "lock_run",
    deps = "lock_test",
    outputs = "$obj/lock_run.stamp",
}
