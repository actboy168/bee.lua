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

if ... == "worker" then
    local count = 0
    local S = { defer_forever = task.wait, quit = task.quit }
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
    return S
end

local function spawn()
    return task.spawn("flow_control", "worker")
end

assert(task.worker_count >= 5, "test requires at least 5 workers")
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
    assert(busy(task.send, a, "put") == ("{service:%d} is busy"):format(a))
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
assert(not ok and err == ("{service:%d} is dead"):format(sender), tostring(err))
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

io.write("flow control: OK\n")
