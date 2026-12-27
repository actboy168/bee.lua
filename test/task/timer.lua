-- Run with build/bin/bootstrap test/task/main.lua test/task/timer.lua
local task <const> = require "bee.task"
local capacity <const> = 4096

if ... == "sleeper" then
    task.timeout(60000, function() error("stale timer") end)
    return {
        pause = function(ms)
            task.sleep(ms)
            return task.id
        end,
        quit = task.quit,
    }
end

if ... == "worker" then
    local count = 0
    local S = { quit = task.quit }
    function S.put()
        count = count + 1
    end
    function S.count()
        return count
    end
    function S.zero_delay()
        -- The second send is delivered before the scheduler checks timers.
        local self <const> = task.id
        for _ = 1, 16 do
            local before <const> = count
            local observed
            task.send(self, "put")
            task.timeout(0, function() observed = count end)
            task.send(self, "put")
            task.sleep(0)
            assert(observed == before + 2 and count == before + 2)
        end

        -- Zero-delay callbacks are registered together and run in order.
        local fired = 0
        task.timeout(0, function() fired = 1 end)
        task.timeout(0, function() fired = fired + 1 end)
        assert(fired == 0)

        -- The fork runs while we sleep, but its message must follow our reply.
        local before <const> = count
        task.fork(task.send, self, "put")
        task.sleep(0)
        assert(count == before)
        task.sleep(0)
        assert(fired == 2 and count == before + 1)
    end
    function S.fail(message)
        error(message or "expected failure")
    end
    return S
end

local function busy(f, ...)
    local ok, err = pcall(f, ...)
    assert(not ok and tostring(err):find("busy", 1, true), tostring(err))
end

-- Reject invalid callbacks before reserving a timer or a reply slot.
for _, value in ipairs { {}, 42, false, "callback" } do
    local ok <const>, err <const> = pcall(task.timeout, 0, value)
    assert(not ok and tostring(err):find("function", 1, true))
end
assert(not pcall(task.timeout, 0, nil))
for _, delay in ipairs { 0, 1 } do
    local token <const> = {}
    task.timeout(delay, function(...)
        task.wakeup(token, select("#", ...))
    end)
    assert(task.wait(token) == 0)
end

local a <const> = task.spawn("timer", "worker")
local b <const> = task.spawn("timer", "worker")
task.call(a, "zero_delay")

-- Local timers do not reduce RPC capacity. A failing RPC still needs its
-- reserved error reply; a self RPC needs two available positions.
local mixed = task.async()
local alarms = 0
for _ = 1, capacity / 2 do
    task.timeout(0, function() alarms = alarms + 1 end)
end
for _ = 1, capacity - 1 do
    mixed:call(b, "count")
end
busy(task.call, task.id, "self")
mixed:call(a, "fail")
busy(task.call, a, "count")
local ok, err = pcall(mixed.wait, mixed)
assert(not ok and tostring(err):find("expected failure"))
while alarms < capacity / 2 do
    task.sleep(1)
end

-- The same async object must still wait after a failed batch, and report
-- the first error even when more responses arrive before wait returns.
mixed:call(a, "fail", "first failure")
mixed:call(a, "fail", "second failure")
local finished = false
mixed:fork(function()
    -- The same target receives this call after both failures.
    task.call(a, "count")
    finished = true
    error("local failure")
end)
ok, err = pcall(mixed.wait, mixed)
assert(finished and not ok and tostring(err):find("first failure", 1, true))
mixed:call(a, "count")
local yielded = false
task.fork(function() yielded = true end)
mixed:wait()
assert(yielded, "async wait returned before processing its reply")
mixed:wait()
task.call(b, "quit")

-- Withdraw timers in arbitrary heap positions, including on error unwind.
do
    local keep <close> = task.async()
    local ok, err = pcall(function()
        local discard <close> = task.async()
        for i = 1, capacity / 2 do
            keep:timer(60000 + i)
            discard:timer(70000 - i)
        end
        busy(discard.timer, discard, 0)
        error("unwind")
    end)
    assert(not ok and tostring(err):find("unwind", 1, true))
    for _ = 1, capacity / 2 do keep:timer(60000) end
    busy(task.sleep, 0)
end

-- The send posts the zero timer. Closing the group must cancel only the
-- other timer and keep the posted reply charged until the next receive.
do
    local discard <close> = task.async()
    discard:timer(0)
    discard:timer(60000)
    task.send(a, "put")
end
do
    local fill <close> = task.async()
    for _ = 1, capacity - 1 do fill:timer(60000) end
    busy(fill.timer, fill, 0)
end
task.sleep(0)
assert(not task.traceback():find("pending async call", 1, true))

local before_timers = task.call(a, "count")
local token, fired = {}, 0
local function tick()
    fired = fired + 1
    if fired == capacity then task.wakeup(token) end
end
for i = 1, capacity do
    task.timeout(i % 2, tick)
end
busy(task.timeout, 1, tick)
busy(task.sleep, 1)
busy(task.timeout, 0, tick)
assert(task.call(a, "count") == before_timers)
task.send(a, "put")
if fired < capacity then task.wait(token) end
assert(fired == capacity)
assert(task.call(a, "count") == before_timers + 1)
task.sleep(0)
task.call(a, "quit")

-- Each sleeper has a distant deadline. Move it earlier, let it expire,
-- then retire alternate services while the distant deadlines are armed.
local sleepers <const> = {}
for i = 1, 32 do
    sleepers[i] = task.spawn("timer", "sleeper")
end
local function wake_sleepers(step)
    local group <const> = task.async()
    local requests <const> = {}
    for i = 1, #sleepers, step do
        local id <const> = group:call(sleepers[i], "pause", i % 5 + 1)
        requests[id] = sleepers[i]
    end
    for id, ok, value in group.select, group do
        assert(ok and requests[id] == value, tostring(value))
        requests[id] = nil
    end
    assert(not next(requests))
end
wake_sleepers(1)
for i = 2, #sleepers, 2 do task.call(sleepers[i], "quit") end
wake_sleepers(2)
for i = 1, #sleepers, 2 do task.call(sleepers[i], "quit") end
io.write("timer: OK\n")
