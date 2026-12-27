-- Run with build/bin/bootstrap test/task/main.lua test/benchmark/task.lua [options].
local exe <const> = require("bee.sys").exe_path()
return assert(loadfile("test/benchmark/run.lua"))({
    launcher = { exe, "test/task/main.lua", "test/task/logging.lua" },
    lookup = "bench_worker",
}, ...)
