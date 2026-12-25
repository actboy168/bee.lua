-- Run with build/bin/bootstrap test/task/main.lua benchmark/task.lua [options].
local exe <const> = require("bee.sys").exe_path()
return assert(loadfile("benchmark/task/run.lua"))({
    root = ".",
    launcher = { exe, "test/task/main.lua" },
    lookup = "bench_worker",
}, ...)
