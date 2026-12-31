-- Run with build/bin/bootstrap test/task/main.lua test/task/rpc_dispatch.lua
local task <const> = require "bee.task"
local channel <const> = require "bee.channel"

local function rejected(expected, f, ...)
    local ok, err = pcall(f, ...)
    assert(not ok and tostring(err):find(expected, 1, true), tostring(err))
end

if ... == "custom" then
    return {
        init = function(value) return value end,
        stop = task.quit,
    }
elseif ... == "server" then
    local events <const> = channel.query("rpc-events")
    local pending <const> = {}
    local S <const> = { quit = task.quit }

    function S.ping(value)
        return value, nil, value
    end

    function S.echo(...)
        return ...
    end

    function S.yield_echo(...)
        task.sleep(0)
        return ...
    end

    function S.invalid_reply()
        return S.ping
    end

    function S.notify()
        events:push("received")
    end

    function S.fail()
        error("expected handler failure")
    end

    function S.group_error()
        local group <const> = task.async()
        group:fork(error, "ratio 10:30: bad", 0)
        group:wait()
    end

    function S.forward_error(addr)
        task.call(addr, "group_error")
    end

    function S.wait_for_release(id)
        local gate <const> = {}
        pending[id] = gate
        task.wait(gate)
        pending[id] = nil
        return id
    end

    function S.release(id)
        assert(task.wakeup(assert(pending[id])))
        if id == 0 then
            -- Keep local work ready while the reply to the exited caller is rejected.
            task.fork(function() events:push("released") end)
        end
    end

    function S.chain(id, worker, dead)
        task.fork(function()
            -- If a call puts the entire service to sleep, this never runs.
            task.send(worker, "release", id)
        end)
        assert(task.call(worker, "wait_for_release", id) == id)
        rejected("dead", task.call, dead, "ping")
        rejected("expected handler failure", task.call, worker, "fail")
        local a <const>, b <const>, c <const> = task.call(task.id, "ping", id)
        assert(a == id and b == nil and c == id)
        task.fork(function() events:push(id) end)
        return id
    end

    function S.exhaust(worker)
        -- No free slot for a rejection in this service's own mailbox.
        local calls <const> = task.async()
        for _ = 1, 2048 do calls:call(task.id, "echo") end
        rejected("busy", task.call, worker, "ping")
        task.send(worker, "notify")
        task.quit()
        return true
    end

    function S.abandon(worker)
        -- The request must be submitted before the pending quit is handled.
        task.quit()
        task.call(worker, "wait_for_release", 0)
        error("an exiting caller resumed")
    end

    return S
end

local events <const> = channel.create("rpc-events")
-- Only explicitly registered commands are callable, including lifecycle names.
-- Packing can register a timer before the outgoing RPC has a waiter.
local fired = 0
local payload <const> = setmetatable({ value = 42 }, {
    __pairs = function(t)
        task.timeout(0, function() fired = fired + 1 end)
        task.timeout(1, function() fired = fired + 1 end)
        return next, t
    end,
})
local custom <const> = task.spawn("rpc_dispatch", "custom", payload)
rejected("Unknown request message : quit", task.call, custom, "quit")
assert(task.call(custom, "init", payload).value == 42)
local calls <const> = task.async()
calls:call(custom, "init", payload)
calls:wait()
task.sleep(1)
assert(fired == 6)
task.call(custom, "stop")

local function spawn()
    return task.spawn("rpc_dispatch", "server")
end
local a <const>, b <const>, dead <const> = spawn(), spawn(), spawn()

-- Winning the race does not stop the remote call. Its late reply is discarded.
do
    local g <close> = task.async()
    g:call(a, "wait_for_release", 100)
    local timer <const> = g:timer(0)
    local result <const> = table.pack(g:select())
    assert(result.n == 2 and result[1] == timer and result[2])
end
do
    -- The outstanding RPC still owns the last reply slot after timeout.
    local fill <close> = task.async()
    for _ = 1, 4095 do fill:call(b, "ping") end
    rejected("busy", fill.call, fill, b, "ping")
    fill:wait()
end
task.call(a, "release", 100)
assert(task.call(a, "ping", "next") == "next")
assert(not task.traceback():find("pending async call", 1, true))

do
    local g <close> = task.async()
    g:timer(60000)
    local request <const> = g:call(a, "ping", 42)
    local result <const> = table.pack(g:select())
    assert(result.n == 5 and result[1] == request and result[2])
    assert(result[3] == 42 and result[4] == nil and result[5] == 42)
end
assert(not task.traceback():find("pending async call", 1, true))

do
    local ok <const>, err <const> = pcall(task.call, a, "forward_error", b)
    local message <const> = tostring(err)
    assert(not ok and message:find("ratio 10:30: bad", 1, true), message)
    local _, count <const> = message:gsub("%( service:%d+ %)", "")
    assert(count == 2 and message:find("service:" .. a) and message:find("service:" .. b), message)
end

-- Failed serialization must leave the outbox and the async group usable.
local group <const> = task.async()
-- Out-of-range addresses must never alias an existing service.
for _, address in ipairs { a + 0x100000000, a - 0x100000000 } do
    assert(not task.service_exists(address))
    rejected("limit exceeded", task.call, address, "echo")
    rejected("limit exceeded", task.send, address, "echo")
    rejected("limit exceeded", group.call, group, address, "echo")
end
rejected("limit exceeded", task.sleep, 0x100000000)
rejected("Invalid timer", task.sleep, -1)
rejected("serialized", task.call, a, "echo", rejected)
rejected("serialized", task.send, a, "echo", rejected)
rejected("serialized", group.call, group, a, "echo", rejected)
rejected("serialized", task.call, a, "invalid_reply")
rejected("Unknown request message : nil", task.call, a)
rejected("Unknown request message : false", task.call, a, false)
assert(select("#", task.call(a, "echo")) == 0)
local single <const> = table.pack(task.call(a, "echo", nil))
assert(single.n == 1 and single[1] == nil)
local values <const> = table.pack(task.call(a, "echo", nil, false, "a\0b", nil))
assert(values.n == 4 and values[1] == nil and values[2] == false and values[3] == "a\0b" and values[4] == nil)
do
    local bytes <const> = ("a\0b"):rep(8192)
    local id, data = task.call(a, "echo", 42, bytes)
    collectgarbage "collect"
    assert(id == 42 and data == bytes)
    local t = {}
    for i = 1, 1024 do t[i] = i end
    t[t] = t
    local x, y = task.call(a, "echo", t, t)
    assert(x == y and x[x] == x and x[1024] == 1024)
end
-- A yielding handler must preserve holes and a trailing nil in a large reply.
local many <const> = table.pack(task.call(a, "yield_echo", table.unpack({ [2] = false, [63] = 42 }, 1, 64)))
assert(many.n == 64 and many[1] == nil and many[2] == false and many[63] == 42 and many[64] == nil)
group:call(a, "echo")
group:call(a, "echo", nil)
group:call(a, "echo", 42)
group:wait()

-- Mix RPCs and local jobs. select returns the next completion, whereas
-- wait(id) leaves other replies available even if they arrive first.
do
    local slow <const> = group:call(a, "wait_for_release", 19)
    local fast <const> = group:call(b, "yield_echo", nil, false, nil)
    local reply <const> = table.pack(group:select())
    assert(reply.n == 5 and reply[1] == fast and reply[2])
    assert(reply[3] == nil and reply[4] == false and reply[5] == nil)
    local release <const> = group:fork(task.call, a, "release", 19)
    assert(group:wait(slow) == 19)
    assert(select("#", group:wait(release)) == 0)
    local echo <const> = group:call(a, "echo", nil, 42, nil)
    local result <const> = table.pack(group:wait(echo))
    assert(result.n == 3 and result[1] == nil and result[2] == 42 and result[3] == nil)
    local failed <const> = group:call(a, "fail")
    local id <const>, ok <const>, err <const> = group:select()
    assert(id == failed and not ok and tostring(err):find("expected handler failure", 1, true))
    rejected("expected handler failure", group.wait, group, group:call(a, "fail"))
    assert(group:select() == nil)
    group:wait()
end

task.call(dead, "quit")
while task.service_exists(dead) do task.sleep(1) end

-- Finish native sends and report refused requests before queued local work.
local ran = false
task.fork(function() ran = true end)
task.send(a, "echo")
rejected("dead", group.call, group, dead, "echo")
rejected("dead", task.call, dead, "echo")
assert(not ran)
task.sleep(0)
assert(ran)

for i = 1, 64 do
    assert(task.call(a, "chain", i, b, dead) == i)
    -- Do not send another message to a until its queued fork has run.
    while true do
        local ok <const>, value <const> = events:pop()
        if ok then
            assert(value == i)
            break
        end
        task.sleep(1)
    end
end
local caller <const> = spawn()
rejected("quit", task.call, caller, "abandon", b)
task.call(b, "release", 0)
assert(task.call(b, "ping", 42) == 42)
assert(select(2, events:pop()) == "released")
assert(task.call(a, "exhaust", b))
task.call(b, "quit")
local ok, event = events:pop()
assert(ok and event == "received")
io.write("rpc dispatch: OK\n")
