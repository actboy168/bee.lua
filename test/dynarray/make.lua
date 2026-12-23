local lm = require "luamake"

lm:required_version "1.6"

lm:conf {
    rootdir = "../..",
    cxx = "c++17",
}

lm:executable "dynarray_test" {
    includes = { "." },
    sources = "test/dynarray/dynarray_test.cpp",
}

local exe <const> = lm.os == "windows" and ".exe" or ""
lm:rule "dynarray_run" {
    args = { "$bin/dynarray_test" .. exe },
    description = "Run dynarray tests.",
    pool = "console",
}
lm:build "dynarray_run" {
    rule = "dynarray_run",
    deps = "dynarray_test",
    outputs = "$obj/dynarray_run.stamp",
}
