local lm = require "luamake"
local fs = require "bee.filesystem"

lm:required_version "1.6"

lm:executable "densemap_test" {
    rootdir = fs.current_path():string(),
    cxx = "c++17",
    includes = { "../.." },
    sources = "densemap_test.cpp",
}

local exe <const> = lm.os == "windows" and ".exe" or ""
lm:rule "densemap_run" {
    args = { "$bin/densemap_test" .. exe },
    description = "Run densemap tests.",
    pool = "console",
}
lm:build "densemap_run" {
    rule = "densemap_run",
    deps = "densemap_test",
    outputs = "$obj/densemap_run.stamp",
}
