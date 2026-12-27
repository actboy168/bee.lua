-- Run with build/bin/bootstrap test/task/main.lua test/task/wait.lua
local task <const> = require "bee.task"

-- No notification is saved for future waiters. A fork can use its own token.
local token <const> = {}
assert(not task.wakeup(token) and not task.interrupt(token, "unused"))
local single
local co <const> = task.fork(function()
    single = table.pack(task.wait())
end)
task.sleep(0)
assert(task.wakeup(co, nil))
task.sleep(0)
assert(single.n == 1 and single[1] == nil)

-- A completed fork's handle cannot wake its successor, even after a yield.
do
    local result
    local next_co <const> = task.fork(function()
        result = task.wait()
        return true -- A return value is not a scheduler yield.
    end)
    task.sleep(0)
    assert(not task.wakeup(co, "stale") and not task.interrupt(co, "stale"))
    assert(next_co ~= co and task.wakeup(next_co, "current"))
    task.sleep(0)
    assert(result == "current")
end

-- Only nil selects the implicit thread token.
do
    local result
    local waiter <const> = task.fork(function()
        result = task.wait(false)
        local ok <const>, err <const> = pcall(task.wait, false)
        assert(not ok and tostring(err):find("stop", 1, true))
        result = "interrupted"
    end)
    task.sleep(0)
    assert(not task.wakeup(waiter) and task.wakeup(false, "ready"))
    task.sleep(0)
    assert(result == "ready" and task.interrupt(false, "stop"))
    task.sleep(0)
    assert(result == "interrupted")
end

-- Keep pending arguments alive across GC, then release them after dispatch.
do
    local weak <const> = setmetatable({}, { __mode = "v" })
    local function check(...)
        local args <const> = table.pack(...)
        assert(args.n == 4 and args[1] == nil and args[2] == weak[1])
        assert(args[3] == false and args[4] == nil)
        assert(task.wakeup(token))
    end
    local function submit()
        local payload <const> = {}
        weak[1] = payload
        task.fork(check, nil, payload, false, nil)
    end
    submit()
    collectgarbage("collect")
    assert(weak[1])
    task.wait(token)
    collectgarbage("collect")
    assert(weak[1] == nil)
end

-- New forks join the tail even while the original batch is draining.
do
    local width <const> = 256
    local seen = 0
    local function step(i)
        assert(i == seen + 1)
        seen = i
        if i <= width then
            task.fork(step, i + width)
        elseif i == 2 * width then
            assert(task.wakeup(token))
        end
    end
    for i = 1, width do task.fork(step, i) end
    task.wait(token)
    assert(seen == 2 * width)
end

-- Wait again on the same token and receive independent errors in the next round.
local order <const>, errors <const> = {}, {}
for id = 1, 8 do
    task.fork(function()
        local values <const> = table.pack(task.wait(token))
        order[#order + 1] = { id, values }
        local ok <const>, err <const> = pcall(task.wait, token)
        if not ok then errors[id] = err end
    end)
end
task.sleep(0)
assert(task.wakeup(token, "ready", nil, false, 4, nil))
assert(#order == 0 and not task.wakeup(token))
task.sleep(0)
assert(task.interrupt(token, "cancelled"))
assert(not task.interrupt(token, "duplicate"))
task.sleep(0)
for i = 1, 8 do
    assert(order[i][1] == i)
    local values <const> = order[i][2]
    assert(values.n == 5 and values[1] == "ready" and values[2] == nil)
    assert(values[3] == false and values[4] == 4 and values[5] == nil)
    local err <const> = errors[i]
    assert(tostring(err):find("cancelled", 1, true) and not err.checked)
    err.checked = true
end

-- The loader yields so the other callers join it. A failed load can be retried.
local module <const>, gate <const> = {}, {}
local loads = 0
package.preload.wait_test = function()
    loads = loads + 1
    task.wait(gate)
    if loads == 1 then error("loader sentinel") end
    return module
end
for round = 1, 2 do
    local results <const> = {}
    for i = 1, 4 do
        task.fork(function()
            results[i] = table.pack(pcall(require, "wait_test"))
        end)
    end
    task.sleep(0)
    assert(loads == round and task.wakeup(gate))
    task.sleep(0)
    for i = 1, 4 do
        local result <const> = results[i]
        if round == 1 then
            assert(not result[1] and result[2] == results[1][2])
            assert(result[2]:find("loader sentinel", 1, true))
        else
            assert(result[1] and result[2] == module)
        end
    end
end

-- Match Lua's loader result, loader data and cache rules even across yields.
do
    package.preload.registered = function(name)
        task.sleep(0)
        package.loaded[name] = module
    end
    local first <const> = table.pack(require "registered")
    assert(first.n == 2 and first[1] == module and first[2] == ":preload:")
    assert(select("#", require "registered") == 1 and require "registered" == module)
    package.preload.no_result = function() end
    assert(require "no_result" == true)
    local count = 0
    package.preload.reload = function()
        count = count + 1
        task.sleep(0)
        return false
    end
    assert(require "reload" == false and require "reload" == false and count == 2)
    local group <const> = task.async()
    for _ = 1, 4 do
        group:fork(function() assert(require "reload" == false) end)
    end
    group:wait()
    assert(count == 3)
    package.preload.recursive = function() require "recursive" end
    assert(not pcall(require, "recursive"))
end

-- Each resumed RPC needs the service's one outgoing slot for its reply.
local count = 0
task.dispatch {
    pending = function(id)
        assert(task.wait(token) == "go")
        count = count + 1
        assert(count == id)
    end,
    release = function()
        assert(task.wakeup(token, "go"))
    end,
}
local batch <const> = task.async()
do
    assert(not pcall(batch.timer, batch, -1))
    assert(batch:select() == nil)
    local first <const> = batch:timer(0)
    local second <const> = batch:timer(0)
    assert(select("#", batch:wait(second)) == 0)
    assert(batch:select() == first)
    batch:timer(0)
    batch:wait()
    assert(batch:select() == nil)
end

-- Closing a group wakes a suspended waiter and leaves local jobs runnable.
do
    local waiter, ran
    do
        local g <close> = task.async()
        g:timer(60000)
        task.fork(function() waiter = table.pack(pcall(g.select, g)) end)
        task.sleep(0)
        assert(not waiter)
        g:fork(function() ran = true end)
    end
    task.sleep(0)
    assert(ran and not waiter[1] and tostring(waiter[2]):find("closed", 1, true))
end

-- Check before any outside waiter joins, so the single-waiter guard cannot
-- mask a task waiting for its own completion.
do
    local done = 0
    local function cannot_wait(group)
        local owner <const> = group or batch
        local ok <const>, err <const> = pcall(owner.wait, owner)
        assert(not ok and tostring(err):find("own group", 1, true))
        assert(not pcall(owner.select, owner))
        done = done + 1
    end
    batch:fork(function()
        local other <const> = task.async()
        other:fork(task.sleep, 0)
        other:wait()
        cannot_wait()
    end)
    batch:fork(cannot_wait)
    -- Adjacent jobs must each see their own group, even on the same coroutine.
    local second <const> = task.async()
    second:fork(cannot_wait, second)
    task.dispatch { cannot_wait = cannot_wait }
    batch:call(task.id, "cannot_wait")
    task.sleep(0)
    task.sleep(0)
    assert(done == 4)
    second:wait()
    batch:wait()
end
for id = 1, 64 do
    batch:call(task.id, "pending", id)
end
task.send(task.id, "release")
local other
task.fork(function()
    other = table.pack(pcall(batch.wait, batch))
end)
batch:wait()
assert(count == 64 and not other[1] and other[2]:find("already has a waiter", 1, true))

-- Group jobs, independent forks and resumed waiters share one FIFO.
do
    local order <const> = {}
    local function mark(id)
        order[#order + 1] = id
    end
    local function wait_for_gate(id)
        mark(id)
        mark(task.wait(gate) .. id)
    end
    batch:fork(mark, "A")
    task.fork(mark, "B")
    batch:fork(wait_for_gate, "C")
    batch:fork(wait_for_gate, "D")
    task.fork(task.wakeup, gate, "+")
    batch:fork(mark, "E")
    -- Check before joining so a missed broadcast fails without hanging.
    task.sleep(0)
    assert(table.concat(order) == "ABCDE+C+D", table.concat(order))
    batch:wait()
end

-- A yielding task must let its siblings run. Capture the result locally
-- and preserve nil arguments across both the task and the RPC.
local values
task.dispatch {
    echo = function(...) return ... end,
}
batch:fork(function(...)
    assert(task.wait(gate) == "go")
    values = table.pack(task.call(task.id, "echo", ...))
end, nil, 42, nil)
batch:fork(function() assert(task.wakeup(gate, "go")) end)
batch:call(task.id, "echo", "discarded")
assert(select("#", batch:wait()) == 0)
assert(values.n == 3 and values[1] == nil and values[2] == 42 and values[3] == nil)

-- A later job can finish first. Waiting for a particular result leaves
-- earlier and later completions in order, including nil and empty returns.
do
    local blocked <const> = batch:fork(task.wait, gate)
    local first <const> = batch:fork(function() return nil, false, nil end)
    local middle <const> = batch:fork(function() return "middle" end)
    local last <const> = batch:fork(function() end)
    assert(batch:wait(middle) == "middle")
    local result <const> = table.pack(batch:select())
    assert(result.n == 5 and result[1] == first and result[2])
    assert(result[3] == nil and result[4] == false and result[5] == nil)
    assert(not pcall(batch.wait, batch, first))
    assert(not pcall(batch.wait, batch, middle))
    assert(not pcall(batch.wait, task.async(), blocked))
    assert(select("#", batch:wait(last)) == 0)
    local added <const> = batch:fork(function()
        assert(not pcall(batch.select, batch))
        assert(task.wakeup(gate, "released"))
        return "added"
    end)
    assert(batch:wait(blocked) == "released")
    local id <const>, ok <const>, value <const> = batch:select()
    assert(id == added and ok and value == "added")
    assert(batch:select() == nil)
end

-- A join drops buffered results before the remaining tasks finish and
-- reports only the first error that the caller has not already consumed.
do
    local weak <const> = setmetatable({}, { __mode = "v" })
    local handled <const> = batch:fork(error, "handled")
    batch:fork(function()
        local value <const> = {}
        weak[1] = value
        return value
    end)
    batch:fork(error, "first remaining")
    task.sleep(0)
    local id <const>, ok <const>, err <const> = batch:select()
    assert(id == handled and not ok and tostring(err):find("handled", 1, true))
    collectgarbage("collect")
    assert(weak[1])
    local released
    batch:fork(function()
        collectgarbage("collect")
        released = weak[1] == nil
        error("last remaining")
    end)
    local joined <const>, why <const> = pcall(batch.wait, batch)
    assert(released and not joined and tostring(why):find("first remaining", 1, true))
    assert(batch:select() == nil)
    batch:wait()
end

-- An async reply completes the group without waking users of the group as a token.
local notified = false
task.fork(function()
    task.wait(batch)
    notified = true
end)
batch:call(task.id, "echo")
assert(task.traceback():find("pending async call", 1, true))
batch:wait()
assert(not task.traceback():find("pending async call", 1, true))
assert(not notified and task.wakeup(batch))
task.sleep(0)
assert(notified)

-- The last task queues the original waiter behind this competing coroutine.
-- It cannot take the error, but can add work before the waiter resumes.
local finished = false
batch:fork(error, "original failure")
task.fork(function()
    other = table.pack(pcall(batch.wait, batch))
    batch:fork(function() finished = true end)
end)
local ok <const>, err <const> = pcall(batch.wait, batch)
assert(not ok and tostring(err):find("original failure", 1, true))
assert(finished and not other[1] and other[2]:find("already has a waiter", 1, true))

-- Work added after completion must not leave a duplicate wakeup behind.
do
    local added = false
    batch:fork(function() end)
    batch:fork(function() end)
    task.fork(function()
        batch:fork(function() added = true end)
    end)
    batch:wait()
    assert(added)
    task.fork(task.wakeup, gate, "once")
    assert(task.wait(gate) == "once")
end

-- Check when a suspended task can release its arguments.
do
    local weak <const> = setmetatable({}, { __mode = "v" })
    local started, finished = 0, 0
    local function drop(data, id)
        assert(data[1] == id)
        weak[id] = data
        data = nil
        started = started + 1
        assert(task.wait(gate) == "resume")
        finished = finished + 1
    end
    task.dispatch { drop = drop }
    task.fork(drop, { 1 }, 1)
    batch:fork(drop, { 2 }, 2)
    batch:call(task.id, "drop", { 3 }, 3)
    task.send(task.id, "drop", { 4 }, 4)
    task.sleep(0)
    assert(started == 4)
    collectgarbage("collect")
    assert(weak[1] == nil and weak[2] == nil, "suspended fork retained its argument")
    -- Debug disables tail calls, so request keeps its varargs until the handler returns.
    if not require("bee.platform").DEBUG then
        assert(weak[3] == nil and weak[4] == nil, "suspended request retained its argument")
    end
    assert(task.wakeup(gate, "resume"))
    batch:wait()
    task.sleep(0)
    assert(finished == 4)
    collectgarbage("collect")
    assert(next(weak) == nil, "completed task retained its argument")
end

-- Reuse the group after an error, including tasks added by another task.
local completed = 0
local function increment()
    completed = completed + 1
end
batch:fork(function() batch:fork(increment) end)
for _ = 1, 4095 do batch:fork(increment) end
batch:wait()
assert(completed == 4096)
task.quit()
io.write("wait: OK\n")
