-- Fixtures for the isolated child processes in test/task/root_startup.lua.
local task <const> = require "bee.task"
local channel <const> = require "bee.channel"
local thread <const> = require "bee.thread"
local role <const>, requester <const> = ...
local capacity <const> = 4096

-- The parent process enforces a timeout. Block a worker only for the root
-- and finalizer gates, so a successful handshake proves other work ran.
local function wait(name, sleep)
    local ch <const> = channel.query(name)
    while not ch:pop() do sleep(1) end
end

local function expect_exit(address, command)
    local ok <const>, err <const> = pcall(task.call, address, command)
    assert(not ok and tostring(err):find("has been quit", 1, true), tostring(err))
end

local function abandon()
    task.quit()
    task.wait() -- Exit before the handler can reply.
end

local function fill_timers()
    local function expired() error("stale timer") end
    for _ = 1, capacity do task.timeout(60000, expired) end
    assert(not pcall(task.timeout, 60000, expired))
end

local function concurrent_unique(name, role)
    local group <const> = task.async()
    local address
    local function check(f, ...)
        local result = f(...)
        assert(result and (not address or address == result))
        address = result
    end
    group:fork(check, task.queryservice, name)
    for i = 1, 8 do
        group:fork(check, task.uniqueservice, name, role)
    end
    group:wait()
    assert(task.uniqueservice(name) == address)
    return address
end

if role == "root" then
    channel.create("ready")
    channel.create("release")
    task.dispatch {
        fill = fill_timers,
        hold = function()
            channel.query("ready"):push(true)
            wait("release", thread.sleep)
        end,
    }
    return
elseif role == "restart" then
    task.fork(function()
        local first <const> = task.uniqueservice("a", "instance")
        expect_exit(first, "abandon")
        local second <const> = task.uniqueservice("a", "instance")
        assert(second ~= first and task.queryservice("a") == second)
        expect_exit(second, "abandon")
        local third <const> = concurrent_unique("a", "instance")
        assert(third ~= second and task.call(third, "ping") == third)
        task.call(third, "quit")
        print("restart OK")
        task.quit()
    end)
    return {}
elseif role == "instance" then
    return {
        ping = function() return task.id end,
        abandon = abandon,
        quit = function()
            print("explicit quit")
            task.quit()
        end,
    }
elseif role == "chain" or role == "child" or role == "grandchild" then
    -- A single worker must release the parent's VM before the child proceeds.
    local closed <const> = role ~= "grandchild" and channel.create(role)
    _G.on_close = setmetatable({}, { __gc = function()
        print(role .. " closed")
        if closed then closed:push(true) end
    end })
    if role == "chain" then
        task.spawn("child", "child", role)
        return
    end
    task.fork(function()
        wait(requester, task.sleep)
        local anchor <const> = task.queryservice("anchor")
        assert(task.call(anchor, "ping") == anchor)
        if role == "child" then
            task.spawn("grandchild", "grandchild", role)
        else
            print("grandchild finished")
        end
        task.quit()
    end)
    return {}
elseif role == "background" then
    channel.create("polled")
    channel.create("shutdown")
    local support <const> = task.uniqueservice("support", "support")
    assert(task.call(support, "start"))
    wait("polled", task.sleep)
    wait("polled", task.sleep)
    print("helpers ready")
    return
elseif role == "support" then
    assert(task.current_session().from == 1)
    return {
        start = function()
            -- The creator is a background service, even during a foreground RPC.
            return task.spawn("helper", "helper")
        end,
    }
elseif role == "helper" then
    task.spawn("guard", "late")
    local async <const> = require "bee.async"
    local asfd <const> = assert(async.create(1))
    local mailbox <const> = async.event()
    assert(asfd:associate(mailbox))
    task.set_event(mailbox)
    -- The init reply and the first idle turn must both leave this service runnable.
    local polls = 0
    task.idle_handler(function(from, session)
        assert(from == 0 and session == 0)
        polls = polls + 1
        if polls == 2 then
            task.idle_handler(nil)
            channel.query("polled"):push(true)
            -- Shutdown must interrupt a background service blocked in wait().
            local op, token = asfd:wait()()
            assert(op == async.OP_EVENT and token == nil)
            channel.query("shutdown"):push(true)
        end
    end)
    _G.on_close = setmetatable({}, { __gc = function()
        assert(polls == 2 and asfd:poll()() == nil)
        print("helper closed")
    end })
    return {}
elseif role == "late" then
    local async <const> = require "bee.async"
    task.idle_handler(function()
        task.idle_handler(nil)
        channel.query("polled"):push(true)
        -- The other worker has already received the shutdown notification.
        wait("shutdown", thread.sleep)
        local asfd <close> = assert(async.create(1))
        local mailbox <const> = async.event()
        assert(asfd:associate(mailbox))
        task.set_event(mailbox)
        assert(asfd:wait(1000)() == async.OP_EVENT)
        print("late event OK")
    end)
    return {}
elseif role == "guard" then
    return {}
elseif role == "pending" then
    task.fork(function()
        task.uniqueservice("delayed", "delayed", task.id)
    end)
    return {
        quit = function()
            print("requester retired")
            task.quit()
        end,
    }
elseif role == "delayed" then
    _G.on_close = setmetatable({}, { __gc = function() print("unfinished VM closed") end })
    print("initializing")
    task.call(requester, "quit")
    task.wait({})
elseif role == "full" then
    -- Send our init reply before using all of root's reply slots.
    task.fork(function()
        local watcher <const> = task.uniqueservice("service.creation", "watcher")
        task.call(1, "fill")
        for _, address in ipairs { 1, watcher } do
            local ok <const>, err <const> = pcall(task.send, address, "put")
            assert(not ok and tostring(err):find("busy", 1, true), tostring(err))
        end
        print("background mailboxes full")
        task.quit()
    end)
    return {}
elseif role == "watcher" then
    fill_timers()
    return {}
end

local creator <const> = task.current_session().from
if role == "older" then
    -- Acquire all channel handles before VM shutdown so Lua finalizes them.
    local closing <const> = channel.query("closing")
    local ack <const> = channel.query("ack")
    local closed <const> = channel.query("closed")
    _G.on_close = setmetatable({}, { __gc = function()
        closing:push(true)
        while not ack:pop() do thread.sleep(1) end
        closed:push(true)
    end })
    return {
        check = function()
            assert(not pcall(require, "bench_worker"))
            local ok <const>, err <const> = pcall(task.spawn, "creation", "probe", task.id)
            assert(not ok and tostring(err):find("service not found", 1, true))
        end,
        abandon = abandon,
    }
elseif role == "peer" or role == "probe" then
    assert(creator == requester and _G.custom_init)
    assert(require("bench_worker").ping(42) == 42)
    if role == "probe" then return end
    return {
        probe = function() return task.spawn("creation", "probe", task.id) end,
        quit = task.quit,
    }
elseif role == "unique" then
    assert(creator == 1 and _G.custom_init)
    assert(not pcall(require, "bench_worker"))
    task.sleep(2)
    return {}
elseif role == "retire" then
    -- Hold root until this VM has sent its init reply and exited.
    local release <const> = channel.query("release")
    _G.on_close = setmetatable({}, { __gc = function() release:push(true) end })
    task.send(1, "hold")
    wait("ready", task.sleep)
    return
elseif role == "fail" then
    -- This helper keeps its background status even when its creator fails.
    task.spawn("service.creation", "guard")
    error("expected init failure")
end

assert(creator == 1 and _G.custom_init)
channel.create("closing")
channel.create("ack")
channel.create("closed")
local older <const> = task.spawn("service.creation", "older")
if role == "single" then
    assert(task.worker_count == 1)
    -- On Linux the thread calling boot.run in this executable has the process ID.
    local stat <close> = io.open("/proc/thread-self/stat")
    if stat then assert(stat:read("n") == require("bee.subprocess").get_id()) end
    -- With one worker, the exit reply must run before __gc takes the worker.
    expect_exit(older, "abandon")
    channel.query("ack"):push(true)
    wait("closing", task.sleep)
    wait("closed", task.sleep)
    print("exit RPC OK")
    return
end

assert(role == "creation")
task.send(1, "hold")
wait("ready", task.sleep)
task.addservice("test/task/service")
task.addlualib("benchmark/task")
assert(require("bench_worker").ping(42) == 42)
package.loaded.bench_worker = "private"
task.call(older, "check")
local peer <const> = task.spawn("creation", "peer", task.id)
-- The caller must receive the exit error before it can release __gc.
expect_exit(older, "abandon")
wait("closing", task.sleep)
assert(not task.service_exists(older) and task.service_exists(peer))
task.send(older, "check")
local called <const>, why <const> = pcall(task.call, older, "check")
assert(not called and tostring(why):find("dead", 1, true), tostring(why))
assert(task.call(peer, "probe"))
channel.query("ack"):push(true)
wait("closed", task.sleep)
channel.query("release"):push(true)
task.call(peer, "quit")

-- Root's path has not changed. A failed init must allow a later retry.
local ok <const>, err <const> = pcall(task.uniqueservice, "creation", "unique")
assert(not ok and tostring(err):find("service not found", 1, true))
local name <const> = "service.creation"
local started <const>, reason <const> = pcall(task.uniqueservice, name, "fail")
assert(not started and tostring(reason):find("expected init failure", 1, true))
local group <const> = task.async()
local function fails(f, ...)
    local ok, err = pcall(f, ...)
    assert(not ok and tostring(err):find("exited before registration", 1, true), tostring(err))
end
group:fork(fails, task.queryservice, name)
group:fork(fails, task.uniqueservice, name, "retire")
group:wait()
concurrent_unique(name, "unique")
print("creation OK")
