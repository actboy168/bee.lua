local lt <const> = require "ltest"
local fs <const> = require "bee.filesystem"
local sp <const> = require "bee.subprocess"
local exe <const> = require("bee.sys").exe_path()
local root <const> = fs.absolute(arg[0]):parent_path():parent_path()
local tests <const> = lt.test "task"

-- Isolate worker pools, stdout redirection and shutdown in their own process.
local function run(name)
    local proc <const> = assert(sp.spawn {
        exe, "test/task/main.lua", "test/task/" .. name .. ".lua",
        cwd = root, stdout = true, stderr = "stdout", hideWindow = true,
    })
    assert(sp.select({proc}, 60000))
    local timed_out <const> = proc:is_running()
    if timed_out then
        proc:kill()
    end
    local status <const> = proc:wait()
    local output <const> = proc.stdout:read "a"
    proc:detach()
    if timed_out then
        error(name .. " did not terminate\n" .. output)
    end
    assert(status == 0 and output:find(": OK", 1, true), output)
    assert(not output:find("stack traceback", 1, true), output)
    assert(not output:find("Unknown response session", 1, true), output)
end

for _, name in ipairs {
    "root_startup", "flow_control", "timer", "rpc_dispatch", "wait", "worker_wakeup", "logging", "socket", "httpc",
} do
    tests["test_" .. name] = function()
        run(name)
    end
end
