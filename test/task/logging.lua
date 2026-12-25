-- Run with build/bin/bootstrap test/task/main.lua test/task/logging.lua
local task <const> = require "bee.task"
local path <const>, mode <const>, k <const>, n <const> = ...
local payload <const> = ("x"):rep(120)

local function record(id, i)
    local prefix <const> = ("%d:%05d:"):format(id, i)
    -- Cross the shared block boundary with records from competing writers.
    if i <= 5 then
        return prefix .. ("\0"):rep(65536 + i - 3 - #prefix)
    end
    return prefix .. payload:sub(1, i % (#payload + 1))
end

if path == "writer" then
    return {
        emit = function(id, count)
            if id then
                for i = 1, count do
                    task.rawlog(record(id, i))
                end
            else
                local line <const> = payload .. "1234567\n"
                for _ = 1, count do task.rawlog(line) end
            end
        end,
        quit = task.quit,
    }
end

local time <const> = require "bee.time"

local function produce(workers, count, numbered)
    task.addservice(require("bee.filesystem").path(path):parent_path():string())
    local writers <const> = {}
    for i = 1, workers do writers[i] = task.spawn("logging", "writer") end
    local start <const> = time.monotonic_ns()
    local group <const> = task.async()
    for i, addr in ipairs(writers) do
        group:call(addr, "emit", numbered and i, count)
    end
    group:wait()
    local elapsed <const> = (time.monotonic_ns() - start) / 1e6
    if numbered then task.rawlog("end of batch") end
    for _, addr in ipairs(writers) do task.call(addr, "quit") end
    return elapsed
end

if mode == "benchmark" then
    -- benchmark/task/run.lua redirects stdout to the null device.
    io.stderr:write(("%.6f\n"):format(produce(tonumber(k), tonumber(n), false)))
    return
elseif mode == "broken" then
    assert(io.read(1) == "x")
    local batch <const> = ("z"):rep(65536)
    for _ = 1, 4 do task.rawlog(batch) end
    return
end

local workers <const>, count <const> = 4, 1024
local raw <const> = "part2\0end\nnext\r\n"
local large <const> = ("a"):rep(65535) .. "🧪中文\0" .. ("z"):rep(2 * 1024 * 1024)
if mode == "child" then
    local writer <const> = task.uniqueservice("logging", "writer")
    task.rawlog("!")
    assert(io.read(1) == "a")
    task.rawlog("")
    assert(print == task.log)
    task.log()
    task.log(42)
    print("log", 42, nil, true)
    task.rawlog(raw)
    task.rawlog(large)
    assert(io.read(1) == "b")
    -- The parent leaves stdout full until all four services and root respond.
    produce(workers, count, true)
    assert(task.queryservice("logging") == writer)
    io.stderr:write("R")
    io.stderr:flush()
    task.quit()
    task.fork(task.log, "last local task")
    return {}
end

local sp <const> = require "bee.subprocess"
local function spawn(role)
    return assert(sp.spawn {
        require("bee.sys").exe_path(), "test/task/main.lua", path, role,
        stdin = true, stdout = true, stderr = true, hideWindow = true,
    })
end

do
    local proc <const> = spawn "broken"
    proc.stdout:close()
    proc.stdin:write("x"):close()
    assert(sp.select({ proc }, 10000))
    if proc:is_running() then proc:kill() end
    local code <const> = proc:wait()
    local errors <const> = proc.stderr:read "a"
    proc:detach()
    assert(code == 0, "broken pipe killed log child with status " .. code)
    assert(errors == "", errors)
end

local child <const> = spawn "child"
local cleanup <close> = setmetatable({}, {
    __close = function()
        if child:is_running() then
            child:kill()
            child:wait()
        end
        child:detach()
    end,
})
local deadline <const> = time.monotonic() + 10000
local function wait_for(pipe)
    while (sp.peek(pipe) or 0) == 0 do
        assert(child:is_running() and time.monotonic() < deadline, "log child stalled or exited early")
        task.sleep(1)
    end
end

wait_for(child.stdout)
assert(child.stdout:read(1) == "!")
child.stdin:write("a"):flush()
wait_for(child.stdout)
child.stdin:write("b"):close()
wait_for(child.stderr)
assert(child.stderr:read(1) == "R", "root did not respond while stdout was full")

local output <const> = child.stdout:read "a"
assert(child:wait() == 0 and child.stderr:read "a" == "", "log child failed")
local prefix <const> = "\n42\nlog\t42\tnil\ttrue\n" .. raw .. large
assert(output:sub(1, #prefix) == prefix, "log formatting or long record changed")
local pos = #prefix + 1
local seen <const> = {}
for _ = 1, workers * count do
    local id <const> = tonumber(output:sub(pos, pos))
    assert(id and id >= 1 and id <= workers, "bad log source")
    seen[id] = (seen[id] or 0) + 1
    local expected <const> = record(id, seen[id])
    assert(output:sub(pos, pos + #expected - 1) == expected, "interleaved or reordered log")
    pos = pos + #expected
end
for i = 1, workers do assert(seen[i] == count) end
assert(output:sub(pos, pos + 11) == "end of batch", "unexpected extra log data")
local last <const> = assert(output:find("last local task", pos, true))
assert(output:find("Service logging(2) is quit.", last, true), "exit logged before queued tasks finished")
io.write("logging: OK\n")
