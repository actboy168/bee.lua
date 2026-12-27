-- Run with build/bin/bootstrap test/task/main.lua test/task/socket.lua
local task <const> = require "bee.task"
local socket <const> = require "socket"
local host <const> = "127.0.0.1"

local listener <const> = assert(socket.listen("tcp", host, 0))
local client <const> = assert(socket.connect("tcp", host, listener.port))
local peer <const> = assert(listener:accept())

do
    local duplicate, err = socket.listen("tcp", host, listener.port)
    assert(not duplicate and err.kind == "listen" and err.code ~= 0 and math.type(err.code) == "integer")
    assert(getmetatable(err) == nil and type(err.message) == "string")
end

-- The TCP request is already in flight before the caller waits for it.
do
    local conn <close> = socket.open("tcp", host, listener.port)
    local server <close> = assert(listener:accept())
    assert(conn:connect() == conn)
    assert(conn:write("ok"))
    assert(server:read(2) == "ok")
end

-- Closing without collecting a successful connect must release its handle.
do
    local conn <close> = socket.open("tcp", host, listener.port)
    local server <close> = assert(listener:accept())
    conn:close()
    local result, err = conn:connect()
    assert(not result and err.kind == "closed")
    assert(server:read() == nil)
end

-- A client can end its request with FIN and still receive the reply.
do
    local fd <close> = assert(require("bee.socket").create("tcp"))
    assert(fd:connect(host, listener.port) ~= nil)
    local conn <close> = assert(listener:accept())
    assert(fd:status())
    assert(fd:send("?") == 1)
    assert(fd:shutdown("w"))
    assert(conn:read(2) == nil)
    assert(conn:read() == "?")
    assert(conn:read() == nil)
    assert(conn:write("!"))
    conn:close()
    local select <const> = require "bee.select"
    local poll <close> = select.create()
    assert(poll:event_add(fd, select.SELECT_READ))
    assert(poll:wait(5000)())
    assert(fd:recv(1) == "!")
end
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
local eof, err = client:read()
assert(eof == nil and err == nil)
client:close()

-- Buffered bytes are still available after a short read.
do
    local failure = { kind = "read", message = "interrupted", code = 23 }
    local source = setmetatable({ data = "abc" }, socket.stream(function() return nil, failure end))
    local result, reason = source:read(5)
    assert(not result and reason == failure)
    assert(source:read() == "abc")
    local _, again = source:read()
    assert(again.kind == "read" and again.code == 23 and again.message == "interrupted")
end

-- Drive the TLS record boundary independently of the platform's trust store.
local tls_listener <close> = assert(socket.listen("tcp", host, 0))
local session <const> = {}
function session:handshake(data)
    if not data then return "H" end
    assert(data == "S")
    self.ready = true
end
function session:finished()
    return self.ready
end
function session:read(data)
    if not self.ack then
        self.ack = true
        return "", "A"
    end
    if data == "K" then return "", "R" end
    if data == "F" then return "end", nil, true end
    assert(data == "")
    return ""
end
function session:close()
    self.closed = true
end
package.loaded["bee.tls"] = {
    newctx = function() return {} end,
    newtls = function() return session end,
}
-- Cancel while the server is withholding its handshake reply.
do
    local conn <close> = socket.open("tls", host, tls_listener.port)
    group:fork(function()
        local server <close> = assert(tls_listener:accept())
        assert(server:read(1) == "H")
        conn:close()
        assert(server:read() == nil)
    end)
    local ok <const>, err <const> = conn:connect()
    assert(not ok and err.kind == "closed", err)
    group:wait()
    assert(session.closed)
    session.closed = false
end

group:fork(function()
    local conn <close> = assert(tls_listener:accept())
    assert(conn:read(1) == "H")
    assert(conn:write("S"))
    assert(conn:read(1) == "A")
    assert(conn:write("K"))
    assert(conn:read(1) == "R")
    assert(conn:write("F"))
    -- The TCP connection stays open until the client sees TLS EOF.
    assert(conn:read() == nil)
end)
local tls_client <const> = assert(socket.connect("tls", host, tls_listener.port))
assert(tls_client:read(4) == nil)
assert(tls_client:read() == "end")
assert(tls_client:read() == nil)
tls_client:close()
group:wait()

session.closed = false
function session:handshake()
    error("handshake sentinel")
end
local failed <const>, reason <const> = socket.connect("tls", host, tls_listener.port)
assert(not failed and reason.kind == "tls" and reason.message:find("handshake sentinel", 1, true) and session.closed)
io.write("socket: OK\n")
