-- Run with build/bin/bootstrap test/task/main.lua test/task/httpc.lua
local task <const> = require "bee.task"
local socket <const> = require "socket"
local http <const> = require "httpc"
local host <const> = "127.0.0.1"

local listener <close> = assert(socket.listen("tcp", host, 0))
local address <const> = host .. ":" .. listener.port
local group <const> = task.async()

local function request(conn, method, path)
    assert(conn:readline() == method .. " " .. path .. " HTTP/1.1")
    local length
    while true do
        local line <const> = assert(conn:readline())
        if line == "" then
            return length
        end
        length = tonumber(line:match("^Content%-Length: (%d+)$")) or length
    end
end

-- All five requests must share a connection. Each response ends differently.
local data <const> = ("\0abc"):rep(512 * 1024 + 1)
group:fork(function()
    local conn <close> = assert(listener:accept())
    assert(request(conn, "PUT", "/upload") == #data)
    assert(conn:read(#data) == data)
    assert(conn:write("HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok"))

    request(conn, "GET", "/lines")
    assert(conn:write("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n2\r\na\r\r\n"))
    assert(conn:write("6;id=1\r\n\n\nlast\r\n0\r\nX-End: yes\r\n\r\n"))

    request(conn, "HEAD", "/head")
    assert(conn:write("HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\n"))

    request(conn, "GET", "/chunked")
    assert(conn:write("HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\n3\r\nabc\r\n2\r\nde\r\n0\r\n\r\n"))

    request(conn, "GET", "/empty")
    assert(conn:write("HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n"))
    assert(conn:read() == nil)
end)

local writer <const> = http.request_stream_body("PUT", address, "/upload", {}, nil, #data)
writer:write(data)
local status <const>, result <const> = writer:finish()
assert(status == 200 and result == "ok")
local headers <const> = {}
local lines <const> = http.request_stream_response("GET", address, "/lines", headers)
writer:close() -- the connection now belongs to lines
assert(lines.status == 200 and lines.header == headers)
assert(lines:readline() == "a")
assert(lines:readline() == "")
assert(lines:readline() == "last")
assert(lines:readline() == nil and headers["x-end"] == "yes")
local _, empty <const> = http.request("HEAD", address, "/head")
assert(empty == "")
local _, body <const> = http.request("GET", address, "/chunked")
assert(body == "abcde")
assert(http.request("GET", address, "/empty") == 204)
group:wait()

group:fork(function()
    local conn <close> = assert(listener:accept())
    request(conn, "GET", "/abort")
    assert(conn:write("HTTP/1.1 200 OK\r\nContent-Length: 99\r\n\r\nabc"))
    assert(conn:read() == nil)
end)
local partial <close> = http.request_stream_response("GET", address, "/abort")
assert(partial:read(3) == "abc")
partial:close()
group:wait()

local function serve(path, reply)
    local conn <close> = assert(listener:accept())
    request(conn, "GET", path)
    assert(conn:write(reply))
end
group:fork(serve, "/truncated", "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nabc")
assert(not pcall(http.request, "GET", address, "/truncated"))
group:wait()

group:fork(serve, "/large-header", "HTTP/1.1 200 OK\r\nX: " .. ("a"):rep(8192) .. "\r\n\r\n")
assert(not pcall(http.request, "GET", address, "/large-header"))
group:wait()

-- The peer closes its idle end without sending Connection: close.
group:fork(serve, "/stale", "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok")
assert(http.request("GET", address, "/stale") == 200)
group:wait()

group:fork(serve, "/eof", "HTTP/1.0 200 OK\r\n\r\nuntil EOF")
local response <close> = http.request_stream_response("GET", address, "/eof")
local parts <const> = {}
for part in response do
    parts[#parts + 1] = part
end
assert(table.concat(parts) == "until EOF")
group:wait()

-- A malformed reply on a pooled connection must fail without replaying the POST.
group:fork(function()
    local conn <close> = assert(listener:accept())
    listener:close()
    request(conn, "GET", "/reuse")
    assert(conn:write("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"))
    request(conn, "POST", "/bad")
    assert(conn:write("HTTP/1.1 200 OK\r\nbad header\r\n\r\n"))
end)
assert(http.request("GET", address, "/reuse") == 200)
local ok <const>, err <const> = pcall(http.request, "POST", address, "/bad")
assert(not ok and tostring(err):find("Invalid HTTP response header", 1, true))
group:wait()
http.clear_pool()

-- A TLS connection must send a ClientHello and reject a plaintext HTTP reply.
local plain <close> = assert(socket.listen("tcp", host, 0))
group:fork(function()
    local conn <close> = assert(plain:accept())
    local head <const> = assert(conn:read(5))
    assert(head:byte(1) == 22)
    assert(conn:read(string.unpack(">I2", head, 4)))
    assert(conn:write("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"))
end)
local accepted <const>, reason <const> = pcall(http.request, "GET", "https://" .. host .. ":" .. plain.port, "/")
assert(not accepted and tostring(reason):find("TLS handshake", 1, true), reason)
group:wait()
io.write("httpc: OK\n")
