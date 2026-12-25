-- Run with build/bin/bootstrap test/task/main.lua test/task/socket.lua
local task <const> = require "bee.task"
local socket <const> = require "socket"
local host <const> = "127.0.0.1"

local listener <const> = assert(socket.listen("tcp", host, 0))
local client <const> = assert(socket.connect("tcp", host, listener.port))
local peer <const> = assert(listener:accept())
listener:close()

-- A blocked read still permits a write on the same connection.
local ready <const> = {}
local group <const> = task.async()
group:fork(function()
    task.wakeup(ready)
    assert(client:readline() == "ok")
end)
task.wait(ready)
assert(not pcall(client.read, client, 1))
assert(client:write("hello"))
assert(peer:read(5) == "hello")
assert(peer:write("ok\r\n"))
group:wait()

local line <const> = ("x"):rep(65535)
local body <const> = ("\0abc"):rep(65536)
group:fork(function()
    task.wakeup(ready)
    assert(peer:write(line .. "\r"))
    assert(peer:write("\n\r\nabc.*def.*"))
    assert(peer:write(body))
    assert(peer:write(body))
    assert(peer:write("end"))
    peer:close()
end)
task.wait(ready)
assert(not pcall(peer.write, peer, "concurrent write"))
assert(client:readline() == line)
assert(client:readline() == "")
assert(client:read(3) == "abc")
assert(client:readline(".*") == "")
assert(client:readline(".*") == "def")
assert(client:read(#body * 2) == body .. body)
group:wait()
-- The peer closed with a read already in flight. We must still get EOF.
assert(client:read(4) == nil)
assert(client:read() == "end")
assert(client:read() == nil)
client:close()
io.write("socket: OK\n")
