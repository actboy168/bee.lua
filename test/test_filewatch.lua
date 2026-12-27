local lt = require "ltest"
local platform = require "bee.platform"
local filewatch = require "bee.filewatch"
local fs = require "bee.filesystem"
local thread = require "bee.thread"
local supported = require "supported"

local test_fw = lt.test "filewatch"

local function create_file(filename, content)
    fs.remove(filename)
    local f <close> = assert(io.open(filename:string(), "wb"))
    if content ~= nil then
        f:write(content)
    end
end

local function test(f)
    local root = fs.absolute("./temp/"):lexically_normal()
    pcall(fs.remove_all, root)
    fs.create_directories(root)
    local fw = filewatch.create()
    fw:set_recursive(true)
    fw:set_follow_symlinks(true)
    fw:set_filter(function ()
        return true
    end)
    fw:add(root:string())
    f(fw, root)
    pcall(fs.remove_all, root)
end

function test_fw:test_1()
    test(function ()
    end)
end

function test_fw:test_2()
    test(function (fw, root)
        fs.create_directories(root / "dir")
        create_file(root / "file_1")
        fs.rename(root / "file_1", root / "file_2")
        fs.remove(root / "file_2")
        local function equal(a, b)
            return a:match "^(.-)/?$" == b:match "^(.-)/?$"
        end
        local function has(t, a)
            for _, v in ipairs(t) do
                if equal(v, a) then
                    return true
                end
            end
        end
        local retry <const> = 5
        local list = {}
        local n = retry
        while true do
            local w, v = fw:select()
            if w then
                n = retry
                if not has(list, v) and not equal(v, root:string()) then
                    list[#list+1] = v
                end
            else
                n = n - 1
                if n < 0 then
                    break
                end
                thread.sleep(20)
            end
        end
        lt.assertEquals(list, {
            (root / "dir"):string(),
            (root / "file_1"):string(),
            (root / "file_2"):string(),
        })
    end)
end

-- test unexist symlink link to self
-- test directory symlink link to parent
function test_fw:test_symlink()
    if not supported "symlink" then
        return
    end

    local root = fs.absolute("./temp/"):lexically_normal()
    pcall(fs.remove_all, root)
    fs.create_directories(root)
    fs.create_symlink(root / "test1", root / "test1")
    fs.create_symlink(root, root / "child")

    local fw = filewatch.create()
    fw:set_recursive(true)
    fw:set_follow_symlinks(true)
    fw:add(root:string())
    pcall(fs.remove_all, root)
end

function test_fw:test_invalid_path()
    local fw = filewatch.create()
    lt.assertError(fw.add, fw, "a\0b")
    if platform.os == "windows" then
        lt.assertError(fw.add, fw, "\xFF")
    end
end

local async = require "bee.async"
local time = require "bee.time"

local function next_event(as)
    local op, token, status, bytes, err = as:wait(3000)()
    assert(op == async.OP_EVENT and status == async.SUCCESS and bytes == 0 and err == 0)
    return token
end

function test_fw:test_async_batch()
    test(function (_, root)
        local as <close> = assert(async.create(1))
        local sub <close> = assert(filewatch.watch(as, root:string()))
        assert(sub:changes()() == nil)
        assert(as:poll()() == nil)
        create_file(root / "first", "a")
        local iter = as:wait(3000)
        assert(sub:changes()() == nil)
        local op, token = iter()
        assert(op == async.OP_EVENT and token == sub)
        local first = sub:changes()
        assert(sub:changes()() == nil)
        -- A detached batch must survive another wait and subscription close.
        create_file(root / "second", "b")
        local seen = false
        local limit = time.monotonic() + 3000
        repeat
            assert(next_event(as) == sub)
            for action, path in sub:changes() do
                assert(action == "rename" or action == "modify")
                if path:match("second$") then seen = true end
            end
        until seen or time.monotonic() > limit
        assert(seen)
        sub:close()
        for kind, path in first do
            if kind and path:match("first$") then return end
        end
        error("previous batch did not retain its record")
    end)
end

function test_fw:test_async_burst()
    test(function (_, root)
        local as <close> = assert(async.create(1))
        local token = {}
        local sub <close> = assert(filewatch.watch(as, root:string(), token))
        for i = 1, 8 do
            create_file(root / ("item%d"):format(i), "data")
        end
        local seen, count = {}, 0
        local limit = time.monotonic() + 3000
        repeat
            assert(next_event(as) == token)
            for _, path in sub:changes() do
                local name = path:match("(item%d+)$")
                if name and not seen[name] then
                    count = count + 1
                    seen[name] = true
                end
            end
        until count == 8 or time.monotonic() > limit
        assert(count == 8)
    end)
end

function test_fw:test_async_mixed()
    test(function (_, root)
        local as <close> = assert(async.create(1))
        local ev = async.event()
        assert(as:associate(ev, "mail"))
        local a <close> = assert(filewatch.watch(as, root:string(), false))
        local b <close> = assert(filewatch.watch(as, root:string(), nil))
        create_file(root / "queued")
        assert(ev:set())
        local seen = {}
        for _ = 1, 3 do
            local token = next_event(as)
            seen[tostring(token)] = true
        end
        assert(seen.mail and seen["false"] and seen["nil"])
        assert(a:changes()() and b:changes()())
    end)
end

function test_fw:test_async_close()
    test(function (_, root)
        local as <close> = assert(async.create(1))
        local weak = setmetatable({}, { __mode = "v" })
        local iter
        do
            local sub <close> = assert(filewatch.watch(as, root:string()))
            weak[1] = sub
            create_file(root / "closed")
            iter = as:wait(3000)
        end
        assert(iter() == nil)
        collectgarbage "collect"
        collectgarbage "collect"
        assert(weak[1] == nil)
        local sub = assert(filewatch.watch(as, root:string()))
        assert(as:stop())
        assert(not filewatch.watch(as, root:string()))
        sub:close()
        sub:close()
        assert(sub:changes()() == nil)
    end)
end

function test_fw:test_async_stale_batch()
    test(function (_, root)
        local as <close> = assert(async.create(1))
        local ev = async.event()
        assert(as:associate(ev, ev))
        do
            local sub <close> = assert(filewatch.watch(as, root:string()))
            create_file(root / "stale")
            as:wait(3000)  -- Leave the completion in the previous iterator.
        end
        assert(ev:set())
        assert(next_event(as) == ev)
    end)
end

function test_fw:test_async_cancel()
    test(function (_, root)
        local as <close> = assert(async.create(1))
        for i = 1, 16 do
            local sub <close> = assert(filewatch.watch(as, root:string(), i))
            assert(as:poll()() == nil)
        end
        local sub <close> = assert(filewatch.watch(as, root:string(), "live"))
        local writer = thread.create([[
            local path = ...
            require("bee.thread").sleep(30)
            local f <close> = assert(io.open(path, "wb"))
        ]], (root / "delayed"):string())
        local deadline <const> = time.monotonic() + 3000
        local op, token = as:wait(3000)()
        thread.wait(writer)
        while op do
            lt.assertEquals(op, async.OP_EVENT)
            lt.assertEquals(token, "live")
            local changed = false
            for _, path in sub:changes() do
                changed = true
                if path:match("[/\\]delayed$") then return end
            end
            assert(changed, "live subscription returned an empty batch")
            local remaining <const> = deadline - time.monotonic()
            if remaining <= 0 then break end
            op, token = as:wait(remaining)()
        end
        error("live subscription did not report delayed")
    end)
end

function test_fw:test_async_legacy()
    test(function (fw, root)
        local as <close> = assert(async.create(1))
        local sub <close> = assert(filewatch.watch(as, root:string(), 1))
        create_file(root / "both")
        assert(next_event(as) == 1)
        assert(sub:changes()())
        local limit = time.monotonic() + 3000
        repeat
            local kind, name = fw:select()
            if kind then
                assert(kind == "rename" or kind == "modify")
                if name:match("both$") then return end
            end
            thread.sleep(5)
        until time.monotonic() > limit
        error("standalone filewatch did not receive the file")
    end)
end

function test_fw:test_async_gc()
    test(function (_, root)
        local weak = setmetatable({}, { __mode = "v" })
        do
            local as = assert(async.create())
            local sub = assert(filewatch.watch(as, root:string(), { as }))
            weak[1], weak[2] = as, sub
            create_file(root / "collect")
        end
        collectgarbage "collect"
        collectgarbage "collect"
        assert(not weak[1] and not weak[2])
    end)
end

function test_fw:test_async_invalid_path()
    local as <close> = assert(async.create())
    local sub, err = filewatch.watch(as, "test/test_filewatch.lua")
    assert(sub == nil and type(err) == "string")
    lt.assertError(filewatch.watch, as, "a\0b")
    if platform.os == "windows" then
        lt.assertError(filewatch.watch, as, "\xFF")
    end
    local ev = async.event()
    assert(as:associate(ev, 42))
    assert(ev:set())
    assert(next_event(as) == 42)
end
