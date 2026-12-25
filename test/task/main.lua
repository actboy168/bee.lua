-- Run from the Bee repository with build/bin/bootstrap test/task/main.lua <script>.
local task <const> = require "bee.task"
package.path = "lualib/?.lua;" .. package.path
local script <const> = require("bee.filesystem").path(assert(arg[1], "Missing script path"))
local code <const> = task.run {
    worker = 6, -- The flow-control test needs five workers to make progress.
    service_path = "service/?.lua;" .. (script:parent_path() / "?.lua"):string() .. ";benchmark/task/?.lua",
    bootstrap = {
        { name = script:stem():string(), args = arg },
    },
}
os.exit(code, true)
