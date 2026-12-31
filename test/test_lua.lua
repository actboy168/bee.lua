local lt = require "ltest"

local test_lua = lt.test "lua"

function test_lua:test_stack_overflow_1()
    lt.assertError(function ()
        local function a()
            a()
        end
        a()
    end)
end

function test_lua:test_stack_overflow_2()
    lt.assertError(function ()
        local t = setmetatable({}, {
            __index = function (t)
                local _ = table.concat(t, "", 1, 1)
            end
        })
        print(t[1])
    end)
end

function test_lua:test_protected_call_unwind()
    local function fail(depth)
        if depth == 0 then
            error "protected call"
        end
        return fail(depth - 1)
    end

    for _ = 1, 64 do
        local ok, err = pcall(fail, 32)
        lt.assertEquals(ok, false)
        lt.assertEquals(err:match "protected call", "protected call")
    end
end

function test_lua:test_yield_resume()
    local yield = coroutine.yield
    local co = coroutine.create(function ()
        local a, b, c = yield("first", nil, "last", nil)
        assert(a == 1 and b == nil and c == 3)
        for i = 1, 100 do
            local value = yield(i)
            assert(value == i)
        end
        return yield("tail")
    end)
    lt.assertEquals(table.pack(coroutine.resume(co)), table.pack(true, "first", nil, "last", nil))
    lt.assertEquals(debug.getinfo(co, 0, "f").func, yield)
    lt.assertEquals({ coroutine.resume(co, 1, nil, 3) }, { true, 1 })
    for i = 1, 99 do
        lt.assertEquals({ coroutine.resume(co, i) }, { true, i + 1 })
    end
    lt.assertEquals({ coroutine.resume(co, 100) }, { true, "tail" })
    lt.assertEquals({ coroutine.resume(co, "done") }, { true, "done" })
    lt.assertEquals(coroutine.status(co), "dead")
end

function test_lua:test_yield_protected()
    local marker = {}
    local co = coroutine.create(function ()
        local ok, err = pcall(function ()
            coroutine.yield("pcall")
            error(marker)
        end)
        assert(not ok and err == marker)
        local passed, msg = pcall(string.gsub, "abc", "a", function () coroutine.yield() end)
        assert(not passed and msg:find "yield")
        local guard <close> = setmetatable({}, { __close = function () coroutine.yield("close") end })
        return "done"
    end)
    lt.assertEquals({ coroutine.resume(co) }, { true, "pcall" })
    lt.assertEquals({ coroutine.resume(co) }, { true, "close" })
    lt.assertEquals({ coroutine.resume(co) }, { true, "done" })
end

function test_lua:test_yield_hook_and_close()
    local hooks, closed = 0, 0
    local co = coroutine.create(function ()
        local guard <close> = setmetatable({}, { __close = function () closed = closed + 1 end })
        coroutine.yield("suspended")
    end)
    debug.sethook(co, function () hooks = hooks + 1 end, "crl")
    lt.assertEquals({ coroutine.resume(co) }, { true, "suspended" })
    debug.sethook(co)
    assert(hooks > 0 and closed == 0)
    assert(coroutine.close(co))
    lt.assertEquals(closed, 1)
end

function test_lua:test_os_execute_no_args()
    lt.assertEquals(type(os.execute()), "boolean")
end

function test_lua:test_next()
    local t = {}
    for i = 1, 26 do
        t[string.char(0x40 + i)] = true
    end
    local expected = {
        "Z", "Y", "V", "U", "X", "W", "R", "Q", "T", "S", "N", "M", "P", "O", "J", "I", "L", "K", "F", "E", "H", "G", "B", "A", "D", "C"
    }
    local function checkOK()
        local key
        for i = 1, 26 do
            key = next(t, key)
            lt.assertEquals(key, expected[i])
        end
    end
    checkOK()
end
