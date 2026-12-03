local lt = require "ltest"
local windows = require "bee.windows"
local fs = require "bee.filesystem"

local test_windows = lt.test "windows"

function test_windows:test_wtf8()
    -- U+10FFFF is the highest valid code point and must round-trip as well
    local str = "ᜄȺy𐞲:𞢢𘴇𐀀'¥3̞[<i$" .. "\xF4\x8F\xBF\xBF"
    io.open(str..".txt", "wb"):close()
    os.remove(str..".txt")
end

function test_windows:test_wtf8_path()
    lt.assertNotNil(fs.path("\xED\xA0\x80"))
    lt.assertNotNil(fs.path("\xED\xBF\xBF"))

    local invalid = {
        "\xE0\x80\x80",
        "\xE0\x9F\xBF",
        "\xF4\x90\x80\x80",
        "\xE0\xA0",
        "\xF0\x90\x80",
    }
    for _, path in ipairs(invalid) do
        lt.assertError(fs.path, path)
    end
end

function test_windows:test_invalid_path()
    lt.assertError(windows.find_file_holders, "a\0b")
    lt.assertError(windows.find_file_holders, "\xFF")
end

function test_windows:test_write_console_invalid_utf8()
    local n, err = windows.write_console(io.stdout, "\xFF")
    lt.assertIsNil(n)
    lt.assertTrue(err ~= nil and err:find("UTF-8", 1, true) ~= nil, err)
end

function test_windows:test_crt_invalid_utf8()
    local f, _, code = io.open("\xFF", "r")
    lt.assertIsNil(f)
    lt.assertEquals(code, 22) -- EINVAL

    local ok, _, rcode = os.remove("\xFF")
    lt.assertIsNil(ok)
    lt.assertEquals(rcode, 22)

    local ok2, _, kcode = os.rename("\xFF", "temp-none")
    lt.assertIsNil(ok2)
    lt.assertEquals(kcode, 22)

    local ok3, _, ecode = os.execute("\xFF")
    lt.assertIsNil(ok3)
    lt.assertEquals(ecode, 22)
end
