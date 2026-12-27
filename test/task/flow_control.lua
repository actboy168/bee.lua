-- Run with build/bin/bootstrap test/task/main.lua test/task/flow_control.lua
-- The gates deliberately stop two receivers without draining their mailboxes.
local task = require "bee.task"
local channel = require "bee.channel"
local time = require "bee.time"
local thread = require "bee.thread"
local capacity = 4096

local function receive(ch)
    local deadline = time.monotonic() + 10000
    repeat
        local ok, value = ch:pop()
        if ok then return value end
        thread.sleep(1)
    until time.monotonic() >= deadline
    error("gate timeout")
end

local function dead(address)
    assert(not task.service_exists(address))
    assert(select("#", task.send(address, "put")) == 0)
    local ok, err = pcall(task.call, address, "count")
    assert(not ok and tostring(err):find("dead", 1, true), tostring(err))
end

local function busy(f, ...)
    local ok, err = pcall(f, ...)
    assert(not ok and tostring(err):find("busy", 1, true), tostring(err))
    return tostring(err)
end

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
    local S = { defer_forever = task.wait }
    function S.park(last)
        if last then channel.query("ready"):push(true) end
        task.wait()
    end
    function S.hold()
        channel.query("ready"):push(true)
        receive(channel.query("release"))
    end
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
    function S.fill(a, b)
        for i = 1, capacity do
            task.send(i % 2 == 0 and a or b, "put")
        end
        busy(task.send, task.id, "put")
        busy(task.send, a, "put")
        busy(task.call, b, "count")
        return true -- a reply must bypass the exhausted sender credit
    end
    function S.abandon()
        task.timeout(60000, function() error("stale timer") end)
        task.quit()
        task.wait() -- Keep this RPC pending until the service exits.
    end
    function S.leave_pending(a, b)
        local pending <const> = task.async()
        for i = 1, 512 do
            pending:call(i % 2 == 0 and a or b, "defer_forever")
        end
    end
    function S.fail(message)
        error(message or "expected failure")
    end
    function S.quit()
        task.quit()
    end
    return S
end

local function spawn()
    return task.spawn("flow_control", "worker")
end
assert(task.worker_count >= 5, "test requires at least 5 workers")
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
local ready, release = channel.create("ready"), channel.create("release")
-- Failed lookups must not leave foreground services keeping the process alive.
for _, create in ipairs { task.spawn, task.uniqueservice } do
    local ok, err = pcall(create, "__task_missing_flow_service")
    assert(not ok and tostring(err):find("service not found", 1, true))
end
local a, b, sender = spawn(), spawn(), spawn()

for round = 1, 3 do
    task.send(a, "hold")
    task.send(b, "hold")
    assert(receive(ready) and receive(ready))
    assert(task.call(sender, "fill", a, b))
    -- A different sender can still use the other half of each inbox.
    for _ = 1, capacity / 2 do
        task.send(a, "put")
    end
    busy(task.send, a, "put")
    busy(task.call, a, "count")
    assert(task.call(sender, "count") == 0)
    release:push(true)
    release:push(true)
    local deadline = time.monotonic() + 10000
    while true do
        local ok, err = pcall(task.send, a, "put")
        if ok then break end
        assert(tostring(err):find("busy", 1, true) and time.monotonic() < deadline, tostring(err))
        task.sleep(1)
    end
    assert(task.call(b, "count") == round * capacity / 2)
    assert(task.call(a, "count") == round * (capacity + 1))
end

task.call(sender, "zero_delay")
-- None of these RPCs will reply until the timer tells us to stop the worker.
do
    local sink <const> = spawn()
    local blocked <const> = task.async()
    for i = 1, capacity do blocked:call(sink, "park", i == capacity) end
    assert(receive(ready))
    busy(task.call, a, "count")
    task.sleep(0)
    local timer <const> = blocked:timer(1)
    local id <const>, ok <const> = blocked:select()
    assert(id == timer and ok)
    busy(task.call, a, "count")
    task.send(sink, "quit")
    local ok, err = pcall(blocked.wait, blocked)
    assert(not ok and tostring(err):find("quit"))
end
local pending = task.async()
for _ = 1, capacity - 1 do
    pending:call(sender, "defer_forever")
end
local ok, err = pcall(task.call, sender, "abandon")
assert(not ok and tostring(err):find("quit"))
ok, err = pcall(pending.wait, pending)
assert(not ok and tostring(err):find("quit"))
dead(sender)

-- Rejection is reported by call itself. The failed submission must not
-- leave a pending reply or prevent reuse after the previous batch failed.
pending:call(a, "count")
ok, err = pcall(pending.call, pending, sender, "count")
assert(not ok and tostring(err):find("dead", 1, true))
pending:wait()

-- While this coroutine is posting requests it never dispatches incoming
-- messages. Both arrived and outstanding replies must count against capacity.
local before_requests = task.call(b, "count")
local requests = task.async()
for i = 1, capacity do
    requests:call(i % 2 == 0 and a or b, "count")
end
busy(requests.call, requests, a, "put")
-- When the creator has no reply slot, the failed init must withdraw the
-- child's published ID even though the child never runs.
local failed <const> = assert(tonumber(busy(spawn):match("{service:(%d+)}")))
dead(failed)
task.send(b, "put") -- receiving and sending are independent
task.sleep(0) -- timers can still run with all reply slots occupied
requests:wait()
assert(task.call(b, "count") == before_requests + 1)
task.call(spawn(), "quit")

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
ok, err = pcall(mixed.wait, mixed)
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

-- send hands off the VM, so the zero timer is ready when its group closes.
-- It counts against the timer limit until the next receive.
do
    local discard <close> = task.async()
    discard:timer(0)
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

-- Interleave two callers in both callees' lists. Retiring the middle
-- caller unlinks its nodes. Retiring a then moves b's still-live entries
-- as the remaining caller erases its reservations.
local other <const> = spawn()
local left <const>, right <const> = task.async(), task.async()
for round = 1, 2 do
    for _ = 1, 256 do
        left:call(a, "defer_forever")
        right:call(b, "defer_forever")
    end
    if round == 1 then task.call(other, "leave_pending", a, b) end
end
task.call(other, "quit")
while task.service_exists(other) do task.sleep(1) end
local function retire(target, batch)
    task.call(target, "quit")
    local ok <const>, err <const> = pcall(batch.wait, batch)
    assert(not ok and tostring(err):find(("Service %d has been quit"):format(target), 1, true), tostring(err))
end
retire(a, left)
retire(b, right)

-- Each sleeper has a distant deadline. Move it earlier, let it expire,
-- then retire alternate services while the distant deadlines are armed.
local sleepers <const> = {}
for i = 1, 32 do
    sleepers[i] = task.spawn("flow_control", "sleeper")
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
io.write("flow control: OK\n")
