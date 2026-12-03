local lm = require "luamake"

lm:required_version "1.6"

if lm.os ~= "windows" then
    error("wtf8_dfa test is Windows only")
end

lm:conf {
    rootdir = "../..",
    c = "c11",
    cxx = "c++17",
    msvc = {
        flags = "/utf-8",
    },
}

lm:executable "wtf8_dfa_test" {
    includes = { "." },
    sources = {
        "test/wtf8_dfa/wtf8_dfa_test.cpp",
        "bee/win/wtf8.cpp",
    },
}

local exe <const> = ".exe"
local test_exe <const> = lm.workdir .. "/build/bin/wtf8_dfa_test" .. exe

lm:rule "wtf8_dfa_run" {
    args = { test_exe },
    description = "Run WTF-8 DFA test.",
    pool = "console",
}

lm:build "wtf8_dfa_run" {
    rule = "wtf8_dfa_run",
    deps = { "wtf8_dfa_test" },
    outputs = "$obj/wtf8_dfa_run.stamp",
}
