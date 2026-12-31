-- Run with build/bin/bootstrap test/task/main.lua test/task/root_startup.lua
local task <const> = require "bee.task"
local role <const> = ...

assert(package.loaded["bee.task"] == task and package.preload["bee.task"] == nil)
assert(task.run == nil and not pcall(require, "bee.task.bootstrap"))
assert(type(task.exit) == "function" and os.exit == task.exit)
for _, name in ipairs {
    "self", "label", "allocate_service", "load_service", "send_message", "recv_message",
    "timer_add", "timer_sleep", "pack", "unpack", "unpack_payload", "discard_payload",
} do
    assert(task[name] == nil, name)
end
assert(math.type(task.id) == "integer" and type(task.name) == "string")
assert(math.type(task.worker_count) == "integer")
for _, name in ipairs { "service_exists", "now", "set_event", "rawlog" } do
    assert(type(task[name]) == "function", name)
end

-- Services launched by the isolated bootstrap below.
if select(2, ...) == "--check-argv" then
    local script <const>, _, value <const>, option <const> = ...
    assert(task.name == "root_startup" and task.current_session().from == 1)
    assert(script == "test/task/root_startup.lua" and value == "a b" and option == "--key=value")
    print("argv OK")
    return
elseif role == "first" then
    local request <const> = task.current_session()
    assert(request.from == 1 and request.session == 1)
    assert(task.service_exists(1) and task.service_exists(task.id))
    assert(not task.service_exists(0) and not task.service_exists(-1))
    assert(not task.service_exists(1 + 0x100000000))
    assert(task.config == nil and task.ready == nil and not pcall(require, "bee.task.root"))
    -- The incoming init RPC and the child's first timer can both use ID 1.
    task.timeout(60000, function() error("stale timeout") end)
    assert(task.worker_count == 2)
    local trace
    task.fork(function() trace = task.traceback() end)
    task.sleep(0)
    assert(trace:find("Session : 1\npending timeout", 1, true))
    assert(trace:find("Session : 2\nstack traceback:", 1, true))
    for _, name in ipairs { "init", "quit", "memory", "traceback" } do
        local ok <const>, err <const> = pcall(task.call, 1, name)
        assert(not ok and tostring(err):find("Unknown request message : " .. name, 1, true), tostring(err))
    end
    -- The creator must still be waiting on this exact call after a yield.
    local resumed <const> = task.current_session()
    assert(resumed.from == request.from and resumed.session == request.session)
    -- These names share the entire prefix that used to fit in the C++ label.
    for _, suffix in ipairs { "a", "b" } do
        local name <const> = string.rep("x", 31) .. suffix
        task.spawn(name, "check-name", name)
    end
    print("first child ready")
    return
elseif role == "check-name" then
    assert(task.name == select(2, ...))
    return
elseif role == "short" then
    return
elseif role == "release" then
    task.fork(function()
        assert(task.call(1, "released"))
        print("config released")
        task.quit()
    end)
    return {}
elseif role == "exit" then
    local mode <const> = select(2, ...)
    local events <const> = require("bee.channel").query("exit-events")
    local function finish()
        local guard <close> = setmetatable({}, { __close = function() events:push("closed") end })
        if mode == "startup" then os.exit(0, true) end
        if mode == "child" then pcall(os.exit, 17) end
        if mode == "default" then os.exit() end
        if mode == "success" then task.exit(true) end
        if mode == "failure" then os.exit(false) end
        if mode == "handler" then xpcall(error, function() os.exit(false, true) end, "fail") end
        events:push("continued")
    end
    if mode == "child" then return { stop = finish } end
    _G.finalizer = setmetatable({}, { __gc = function() events:push("finalized") end })
    assert(not pcall(os.exit, "invalid"))
    if mode == "startup" then return finish() end
    if mode == "rpc" then
        task.call(task.spawn("root_startup", "exit", "child"), "stop")
        events:push("resumed")
        return
    end
    task.fork(function() task.sleep(1) finish() end)
    return {}
elseif role == "a" or role == "b" then
    assert(task.name == role)
    task.sleep(2)
    if role == "b" then assert(task.queryservice("a")) end
    print("ready " .. role)
    return {
        quit = function()
            print("unexpected automatic quit")
            task.quit()
        end,
    }
elseif role == "fail" then
    print = function() end
    task.log("before failure")
    task.sleep(0)
    error("expected startup failure")
end

-- Run each host configuration in a fresh process.
local sp <const> = require "bee.subprocess"
local exe <const> = require("bee.sys").exe_path()

local function run(case, code, ...)
    local broken <const> = case == "broken"
    local args <const> = case == "argv"
        and { "test/task/main.lua", "test/task/root_startup.lua", "--check-argv", "a b", "--key=value" }
        or { "test/task/service/root_boot.lua", case }
    local proc <const> = assert(sp.spawn {
        exe, args, stdin = broken or nil, stdout = true,
        stderr = broken or "stdout", hideWindow = true,
    })
    if broken then
        proc.stdout:close()
        proc.stdin:write("x"):close()
    end
    assert(sp.select({ proc }, 10000))
    if proc:is_running() then
        proc:kill()
        proc:wait()
        error(case .. " did not terminate")
    end
    local actual <const> = proc:wait()
    local output <const> = (broken and proc.stderr or proc.stdout):read "a"
    proc:detach()
    assert(actual == code, ("%s exited with %d\n%s"):format(case, actual, output))
    assert(not output:find("Unknown response session", 1, true), output)
    if code == 0 then
        assert(not output:find("stack traceback", 1, true), output)
        assert(not output:find("unexpected automatic quit", 1, true), output)
    end
    local pos = 1
    for _, marker in ipairs { ... } do
        local found <const> = output:find(marker, pos, true)
        assert(found, ("%s missing %s\n%s"):format(case, marker, output))
        pos = found + #marker
    end
    return output
end

run("defaults", 0, "defaults OK")
run("explicit_exit", 0, "explicit exit OK")
run("native", 0, "service warning OK", "native API OK")
run("native_error", 1, "Service 1 error: table", "stack traceback:", "service.lua:1", "run returned")
run("entry", 0, "app|empty\t0", "app|args\t3\tone\tfalse\tthree")
run("loader_error", 1, "Root fatal: loader rejected reject")
run("direct", 0, "all slots free")
run("release", 0, "config released")
run("empty", 0)
run("log", 0, "before run\ninside root\nclosing root VM\nrun returned\n")
assert(run("broken", 0) == "")
run("rollback", 0, "recovered")
run("rerun", 0, "run returned")
run("argv", 0, "argv OK")
run("children", 0, "first child ready", "ready a", "ready b")
run("only", 0, "ready a", "ready b")
run("creation", 0, "creation OK")
run("single", 0, "exit RPC OK")
run("restart", 0, "explicit quit", "restart OK")
run("chain", 0, "chain closed", "child closed", "grandchild finished", "grandchild closed", "run returned")
run("background", 0, "helpers ready", "late event OK", "helper closed", "run returned")
run("async_event", 0, "async event OK", "run returned")
run("pending", 0, "initializing", "requester retired", "unfinished VM closed", "run returned")
run("full", 0, "background mailboxes full")
run("missing", 1, "Root fatal:", "service not found: missing", "stack traceback", "Service root(1) is quit.", "run returned")
local failure <const> = run("fail", 1, "before failure", "Root fatal: expected startup failure",
    "stack traceback:", "( service:2 )", "( service:1 )", "Service root(1) is quit.", "run returned")
-- Each service contributes its own stack exactly once.
local _, frames <const> = failure:gsub("%( service:%d+ %)", "")
assert(frames == 2, failure)
io.write("root startup: OK\n")
