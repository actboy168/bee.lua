local subprocess <const> = require "bee.subprocess"
local platform <const> = require "bee.platform"

local luaexe <const> = platform.os == "windows"
    and "./build/bin/bootstrap.exe"
    or "./build/bin/bootstrap"

local process <const> = assert(subprocess.spawn {
    luaexe, "test/test.lua", arg,
    stdout = io.stdout,
    stderr = "stdout",
})

local code <const> = process:wait()
if code ~= 0 then
    os.exit(code, true)
end
