local lm = require "luamake"

lm:required_version "1.6"

lm:conf {
    rootdir = "../..",
    cxx = "c++17",
}

lm:executable "flatmap_test" {
    includes = { "." },
    sources = "test/flatmap/flatmap_test.cpp",
}

local exe <const> = lm.os == "windows" and ".exe" or ""
lm:rule "flatmap_run" {
    args = { "$bin/flatmap_test" .. exe },
    description = "Run flatmap tests.",
    pool = "console",
}
lm:build "flatmap_run" {
    rule = "flatmap_run",
    deps = "flatmap_test",
    outputs = "$obj/flatmap_run.stamp",
}
