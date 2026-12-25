-- Runs in a child with two workers and a parent timeout (test/task/root_startup.lua).
local task <const> = require "bee.task"
local async <const> = require "bee.async"
local channel <const> = require "bee.channel"

if ... == "server" then
    local ev <const> = async.event()
    assert(ev:set())
    local asfd = assert(async.create(1))
    local tag <const> = {}
    do
        local other <close> = assert(async.create(1))
        assert(asfd:associate(ev, tag))
        task.set_event(ev)
        assert(not pcall(task.set_event, ev))
        assert(not pcall(task.set_event, async.event()))
        assert(not asfd:associate(ev))
        other:cancel(ev)
        assert(not other:associate(ev))

        -- Lua and the scheduler share an ordinary, coalescing async event.
        local signal = async.event()
        assert(ev:set())
        local op, token = asfd:wait(1000)()
        assert(op == async.OP_EVENT and token == tag)
        assert(asfd:poll()() == nil)
        -- Move only the mailbox. Other events on the original loop stay live.
        assert(asfd:associate(signal, "signal"))
        asfd:cancel(ev)
        assert(other:associate(ev))
        assert(signal:set())
        op, token = asfd:wait(1000)()
        assert(op == async.OP_EVENT and token == "signal")
        asfd:cancel(signal)
        other:cancel(ev)
        other:stop()
        assert(not other:associate(ev))
    end
    -- Keeping the service event alive must not pin an unreachable loop.
    do
        local temp = assert(async.create(1))
        assert(temp:associate(ev, { temp }))
    end
    collectgarbage "collect"
    assert(asfd:associate(ev, tag))

    return {
        start = function()
            local ready <const> = channel.query("waiting")
            task.idle_handler(function()
                ready:push(true)
                local op, token, status = asfd:wait()()
                assert(op == async.OP_EVENT and token == tag and status == async.SUCCESS)
            end)
        end,
        ping = function(i) return i end,
        sleep = task.sleep,
        stop = function()
            task.idle_handler(nil)
            asfd:stop()
            asfd = nil
            collectgarbage "collect"
            -- The same mailbox can move to another loop after stop.
            asfd = assert(async.create(1))
            assert(asfd:associate(ev, tag))
        end,
        quit = task.quit,
    }
end

-- Keep more than the former 16 events registered at once.
local servers <const> = {}
for i = 1, 18 do servers[i] = task.spawn("async_event", "server") end
local ready <const> = channel.create("waiting")
local server <const> = servers[1]
task.call(server, "start")
for i = 1, 4 do
    while not ready:pop() do task.sleep(1) end
    assert(task.call(server, "ping", i) == i)
end
-- No new request wakes the server while the caller waits for the timer.
task.call(server, "sleep", 3)
local group <const> = task.async()
for i = 1, 64 do
    group:fork(function() assert(task.call(server, "ping", i) == i) end)
end
group:wait()
for i, addr in ipairs(servers) do
    task.call(addr, "stop")
    assert(task.call(addr, "ping", i) == i)
    task.call(addr, "quit")
end
print("async event OK")
