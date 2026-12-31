-- Isolated host configurations for test/task/root_startup.lua.
local boot <const> = require "bee.task"
assert(type(boot.run) == "function" and boot.id == nil and boot.call == nil)
assert(not pcall(require, "bee.task.bootstrap"))
local case <const> = ...
if case == "defaults" then
    require("bee.filesystem").current_path("test/task")
    package.path = "host/?.lua"
    local config <const> = {
        worker = 2,
        bootstrap = {
            { name = "startup_args", args = table.pack("main", nil, false, nil) },
        },
    }
    local ok <const>, err <const> = pcall(boot.run, config)
    assert(not ok and err:find("service.lua", 1, true), err)
    package.path = "../../lualib/?.lua"
    assert(boot.run(config) == 0)
    assert(config.service_source == nil and config.initfunc == nil)
    config.lua_path = "override/?.lua"
    config.bootstrap = {
        { name = "startup_args", unique = true, args = table.pack("unique", nil) },
        { name = "startup_args", args = { "query" } },
    }
    assert(boot.run(config) == 0)
    -- One ordinary worker still services RPCs when the caller runs the unique service.
    config.worker = 1
    config.bootstrap[1].main_thread = true
    assert(boot.run(config) == 0)
    print("defaults OK")
    return
end
package.path = "lualib/?.lua;" .. package.path
local runtime <close> = assert(io.open("lualib/service.lua"))
local config <const> = {
    worker = 2,
    service_source = runtime:read "a",
    service_chunkname = "@service.lua",
    service_path = "test/task/?.lua",
    bootstrap = {},
}

local function add(name, unique, role)
    table.insert(config.bootstrap, {
        name = name, unique = unique, args = { role or name },
    })
end

-- Observe the host's first request without replacing the built-in root.
local function probe_root(code)
    config.service_source = ([[
        local native <const> = ...
        if native.id == 1 then
            local unpack <const> = native.unpack_payload
            function native.unpack_payload(msg)
                native.unpack_payload = unpack
                local config <const> = unpack(msg)
                local task <const> = require "bee.task"
                %s
                return config
            end
        end
    ]]):format(code) .. config.service_source
end

if case == "single" or case == "chain" then config.worker = 1 end
if case == "creation" or case == "background" then config.worker = 3 end
if case == "explicit_exit" then
    local channel <const> = require "bee.channel"
    local events <const> = channel.create("exit-events")
    local host_exit <const> = os.exit
    local function check(mode, expected, close)
        config.bootstrap = { { name = "root_startup", args = { "exit", mode }, main_thread = mode == "success" } }
        local status <const>, flag <const> = boot.run(config)
        assert(status == expected and flag == close, mode)
        assert(os.exit == host_exit)
        assert(select(2, events:pop()) == "closed")
        assert(select(2, events:pop()) == "finalized")
        assert(not events:pop())
    end
    check("startup", 0, true)
    check("rpc", 17, false)
    check("default", 0, false)
    check("success", 0, false)
    check("failure", 1, false)
    if _VERSION == "Lua 5.5" then check("handler", 1, true) end
    channel.destroy("exit-events")
    config.bootstrap = {}
    local result <const> = table.pack(boot.run(config))
    assert(result.n == 1 and result[1] == 0)
    print("explicit exit OK")
    return
elseif case == "native" then
    config.service_source = string.dump(assert(loadfile("test/task/service/native.lua")))
    config.service_chunkname = "@test/task/service/native.lua"
elseif case == "native_error" then
    config.service_source = "for i=1,3 do collectgarbage(); coroutine.yield(true) end error({}, 0)"
elseif case == "empty" then
    config.service_path = "missing/?.lua"
    config.initfunc = [[error("unexpected external root loader")]]
elseif case == "missing" then
    config.service_path = "missing/?.lua"
    add("missing")
elseif case == "entry" then
    config.service_path = "missing/?.lua"
    config.bootstrap = {
        { name = "app|empty" },
        { name = "app|args", args = { "one", false, "three" } },
    }
    config.initfunc = [[
        local name <const>, path <const> = ...
        assert(name == require("bee.task").name and path == "missing/?.lua")
        return function(...)
            print(name, select("#", ...), ...)
        end
    ]]
elseif case == "loader_error" then
    config.service_path = "test/task/root_startup.lua"
    config.initfunc = [[return nil, "loader rejected " .. (...)]]
    add("reject")
elseif case == "direct" then
    probe_root [[
        assert(not pcall(require, "bee.task.root"))
        assert(task.id == 1 and config.worker == 2)
        assert(task.config == nil and task.ready == nil and task.service_exists(1))
        -- A different ID mapping to the same pool slot must not match.
        assert(not task.service_exists(1 + 65536))
        local request <const> = task.current_session()
        assert(request.from == 0 and request.session == 1)
        assert(task.run == nil and task.recv_message == nil and task.timer_add == nil)
        -- The host session does not consume a local timer or a reply slot.
        local function expired() error("stale timer") end
        for _ = 1, 4096 do task.timeout(60000, expired) end
        assert(not pcall(task.timeout, 60000, expired))
        for _ = 1, 4096 do task.send(task.id, "put") end
        assert(not pcall(task.send, task.id, "put"))
        io.write("all slots free\n")
    ]]
elseif case == "release" then
    probe_root [[
        -- The host's init session survives yields and is independent of local timers.
        task.sleep(0)
        local resumed <const> = task.current_session()
        assert(resumed.from == 0 and resumed.session == 1)
        local weak <const> = setmetatable({ config }, { __mode = "v" })
        task.dispatch {
            released = function()
                assert(task.name == "root")
                collectgarbage "collect"
                return weak[1] == nil
            end,
        }
    ]]
    config.service_path = "test/task/root_startup.lua"
    add("release")
elseif case == "log" or case == "broken" then
    if package.config:sub(1, 1) == "\\" then
        assert(require("bee.windows").filemode(io.stdout, "b"))
    end
    if case == "broken" then assert(io.read(1) == "x") end
    probe_root [[
        -- Keep this object reachable until service_destroy closes the VM.
        _G.on_close = setmetatable({}, { __gc = function() print("closing root VM") end })
        task.log("inside root")
    ]]
elseif case == "rollback" then
    assert(not pcall(boot.run))
    local function rejected(t, field)
        local ok <const>, err <const> = pcall(boot.run, t)
        assert(not ok and err:find(field, 1, true), err)
    end
    rejected({ worker = -2 }, "worker")
    rejected({ worker = "2" }, "worker")
    rejected({ worker = 1.5 }, "worker")
    rejected({ use_main_thread = 0, bootstrap = {} }, "use_main_thread")
    local ui <const> = { name = "ui", main_thread = true }
    rejected({ use_main_thread = false, bootstrap = { ui } }, "use_main_thread")
    rejected({ bootstrap = { ui, ui } }, "Only one service")
    rejected({}, "bootstrap")
    rejected({ service_source = false }, "service_source")
    rejected({ service_chunkname = 42 }, "service_chunkname")
    config.invalid = runtime
    assert(not pcall(boot.run, config))
    config.invalid = nil
    rejected({ service_source = "function(", service_chunkname = "@broken" }, "broken")
    -- An entry may exit before taking ownership of its first request.
    assert(boot.run { worker = 1, service_source = "return" } == 1)
    -- An error reply must end startup even if the VM has no further work.
    assert(boot.run {
        worker = 1, use_main_thread = false, service_chunkname = "@failed",
        service_source = [[
            local native <const> = ...
            local from, session, _, msg = native.recv_message()
            native.discard_payload(msg)
            native.send_message(from, session, 3, "failed")
            coroutine.yield()
        ]],
    } == 1)
elseif case == "rerun" then
    probe_root [[
        assert(config.worker == task.worker_count)
        task.sleep(1)
        config.worker = -1
    ]]
    config.worker = nil
    assert(boot.run(config) == 0)
    local default <const> = config.worker
    local cpus <const> = require("bee.platform").cpu_count
    assert(math.type(cpus) == "integer" and cpus > 0)
    assert(default == math.min(256, math.max(1, cpus - 1)))
    -- The worker count is independent of the caller's participation.
    config.service_source = string.dump(assert(load(config.service_source, config.service_chunkname)))
    config.use_main_thread = false
    config.worker = 0
    assert(boot.run(config) == 0 and config.worker == default)
    config.worker = 1
    assert(boot.run(config) == 0 and config.worker == 1)
    config.use_main_thread = true
elseif case == "children" or case == "only" then
    -- A bytecode loader is inherited by ordinary and unique services.
    config.service_path = "missing/?.lua"
    config.lua_path = "test/task/?.lua"
    config.initfunc = string.dump(assert(load([[
        local task <const> = require "bee.task"
        assert(task.id ~= 1 and task.name == (...) and package.path == "test/task/?.lua")
        return loadfile("test/task/root_startup.lua")
    ]])))
    if case == "children" then
        add("first")
        for _ = 1, 8 do add("short") end
    end
    add("a", true)
    add("b", true)
elseif case == "async_event" then
    config.service_path = "test/task/service/?.lua"
    add(case)
elseif case == "restart" or case == "chain" or case == "background" or case == "pending" then
    config.service_path = "test/task/service/creation.lua"
    if case == "chain" then add("anchor", true, "instance") end
    add(case)
elseif case == "creation" or case == "single" or case == "full" then
    config.lua_path = "test/task/?.lua"
    probe_root [[assert(loadfile("test/task/service/creation.lua"))("root")]]
    add("service.creation", false, case)
elseif case == "fail" then
    -- The runtime must still report startup errors if a service replaces print.
    probe_root [[print = function() end]]
    config.service_path = "test/task/root_startup.lua"
    add("fail")
end

if case == "log" then io.write("before run\n") io.flush() end
local code <const> = boot.run(config)
if case == "rollback" then print("recovered") end
if case == "rerun" then assert(config.worker == 1) end
if case ~= "broken" then print("run returned") end
os.exit(code, true)
