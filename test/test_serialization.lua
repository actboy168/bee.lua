local lt = require "ltest"

local seri = require "bee.serialization"

local function TestEq(...)
    lt.assertEquals(
        table.pack(seri.unpack(seri.pack(...))),
        table.pack(...)
    )
    lt.assertEquals(
        table.pack(seri.unpack(seri.packstring(...))),
        table.pack(...)
    )
end

local function TestErr(msg, ...)
    lt.assertErrorMsgEquals(msg, seri.pack, ...)
    lt.assertErrorMsgEquals(msg, seri.packstring, ...)
end

local test_seri = lt.test "serialization"

function test_seri:test_ok_1()
    TestEq()
    TestEq(nil, false, nil, nil)
    TestEq(1)
    TestEq(0.0001)
    TestEq("TEST")
    TestEq(true)
    TestEq(false)
    TestEq({})
    TestEq({ 1, 2 })
    TestEq(1, { 1, 2 })
    TestEq(1, 2, { A = { B = { C = "D" } } })
    TestEq(1, nil, 2)
end

function test_seri:test_numbers()
    TestEq(math.mininteger, -2147483649, -2147483648, -17, -16, 111, 112,
        255, 256, 65535, 65536, 2147483647, 2147483648, math.maxinteger)
    for _, pack in ipairs { seri.pack, seri.packstring } do
        local i, f, z, inf, nan = seri.unpack(pack(1, 1.0, -0.0, math.huge, 0/0))
        assert(math.type(i) == "integer" and math.type(f) == "float")
        assert(1/z == -math.huge and inf == math.huge and nan ~= nan)
        local p = seri.lightuserdata(io.stdout)
        local addr, func = seri.unpack(pack(p, os.clock))
        assert(addr == p and func == os.clock)
    end
end

function test_seri:test_strings()
    for _, n in ipairs { 0, 31, 32, 255, 256, 4096, 65535, 65536 } do
        local bytes = ("a\0"):rep((n + 1) // 2):sub(1, n)
        TestEq(bytes)
        TestEq(bytes, { bytes, suffix = true }, nil)
        local saved = seri.packstring("write", 123, bytes)
        local _, _, received = seri.unpack(seri.pack("write", 123, bytes))
        collectgarbage "collect"
        assert(received == bytes)
        for _ = 1, 2 do
            local cmd, id, data = seri.unpack(saved)
            assert(cmd == "write" and id == 123 and data == bytes)
        end
    end
end

function test_seri:test_arrays()
    local t = { [-1] = 2, [0] = true, [1.25] = false, label = "array" }
    for _, first in ipairs { 0, -500, 65536, math.mininteger, 0.25 } do
        for i = 1, 96 do
            t[i] = first + i
        end
        TestEq(t)
        t[96] = "end"
        t[90] = math.maxinteger
        t[80] = 3.0
        t[81] = 3
        local result = seri.unpack(seri.pack(t))
        lt.assertEquals(result, t)
        assert(math.type(result[80]) == "float" and math.type(result[81]) == "integer")
        t[17] = nil
        for i = 22, 53 do
            t[i] = nil
        end
        TestEq(t)
    end
    for i = 1, 4097 do
        t[i] = i
    end
    t[4097] = 1.5
    TestEq(t)
end

function test_seri:test_large_map()
    local t = {}
    for i = 1, 511 do
        t["key" .. i] = i
        if i == 254 or i == 255 or i == 256 or i >= 510 then
            TestEq(t)
        end
    end
end

function test_seri:test_err_1()
    TestErr("Only light C function can be serialized", function () end)
    TestErr("Only light C function can be serialized", require)
    TestEq(os.clock)
end

function test_seri:test_err_2()
    TestErr("Unsupport type thread to serialize", coroutine.create(function () end))
end

function test_seri:test_err_3()
    TestErr("Unsupport type userdata to serialize", io.stdout)
end

function test_seri:test_ref()
    local N <const> = 10
    local t = {}
    for i = 1, N do
        t[i] = {}
    end
    for i = 1, N do
        for j = 1, N do
            t[i][j] = t[j]
        end
    end
    local newt = seri.unpack(seri.pack(t))
    for i = 1, N do
        for j = 1, N do
            lt.assertEquals(newt[i][j], newt[j])
        end
    end
end

function test_seri:test_table_keys_and_aliases()
    local root = {}
    root[root] = root
    for i = 1, 64 do
        local key = { id = i, parent = root }
        root[i], root[key] = key, root
    end
    local other = {}
    other[{}] = other
    for _, pack in ipairs { seri.pack, seri.packstring } do
        local t, key, u, alias = seri.unpack(pack(root, root[64], other, other))
        assert(t ~= root and t[t] == t and t[64] == key)
        for i = 1, 64 do
            assert(t[i].id == i and t[i].parent == t and t[t[i]] == t)
        end
        local k, v = next(u)
        assert(u == alias and k ~= u and v == u)
        local a, _, b, c = seri.unpack(pack(root, ("a"):rep(65536), other, other))
        assert(a[a] == a and b == c)
    end
end

function test_seri:test_pairs()
    local calls = 0
    local source = setmetatable({ hidden = 1 }, {
        __pairs = function(t)
            calls = calls + 1
            return function(state, prev)
                local i = prev and prev.id + 1 or 1
                if i <= 20 then
                    collectgarbage "collect"
                    return { id = i }, { owner = state, id = i }
                end
            end, t
        end,
    })
    for _, pack in ipairs { seri.pack, seri.packstring } do
        local t, alias = seri.unpack(pack(source, source))
        assert(t == alias and t.hidden == nil and getmetatable(t) == nil)
        local n = 0
        for k, v in pairs(t) do
            assert(k.id == v.id and v.owner == t)
            n = n + 1
        end
        assert(n == 20)
    end
    assert(calls == 2)

    local bad = setmetatable({}, {
        __pairs = function() error("iterator failed", 0) end,
    })
    -- Exercise both the reference index and the output buffer on unwind.
    local rows = {}
    for i = 1, 32 do rows[i] = {} end
    TestErr("iterator failed", rows, ("z"):rep(4096), bad)
    TestEq({ 1, 2, 3 })
end

function test_seri:test_borrowed_buffer()
    local bytes = ("a\0b"):rep(4096)
    local size = #seri.packstring(bytes)
    local p = seri.pack(bytes)
    local closed = 0
    local closer = setmetatable({}, { __close = function() closed = closed + 1 end })
    local function borrow()
        return p, size, closer
    end
    assert(seri.unpack(borrow) == bytes)
    assert(closed == 1)
    size = size - 1
    lt.assertError(seri.unpack, borrow)
    assert(closed == 2)
    assert(seri.unpack(p) == bytes)
end

function test_seri:test_invalid_packets()
    local data = seri.packstring({ name = "test" })
    for i = 0, #data - 1 do
        lt.assertError(seri.unpack, data:sub(1, i))
    end
    lt.assertError(seri.unpack, data .. "\0")
    lt.assertError(seri.unpack, string.pack("=i4", 0)) -- former empty packet
    lt.assertError(seri.unpack, function() return nil end)
    -- Keep the encoded size intact while corrupting a tag, a reference
    -- target, and a string length.
    local function corrupt(s, i, byte)
        lt.assertError(seri.unpack, s:sub(1, i - 1) .. string.char(byte) .. s:sub(i + 1))
    end
    corrupt(data, 5, 0x1f)
    local t = {}
    local refs = seri.packstring(t, t)
    corrupt(refs, #refs, 255)
    corrupt(seri.packstring("a"), 5, 0x3f)
end

function test_seri:test_depth()
    local t = {}
    for _ = 1, 256 do
        t = { t }
    end
    TestErr("Table nesting too deep", t)
    t[1].self = t[1]
    local result = seri.unpack(seri.pack(t[1]))
    assert(result.self == result)
end
