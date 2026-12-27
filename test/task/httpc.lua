-- Run with build/bin/bootstrap test/task/main.lua test/task/httpc.lua
local task <const> = require "bee.task"
local socket <const> = require "socket"
local http <const> = require "httpc"
local host <const> = "127.0.0.1"

local role <const>, endpoint <const> = ...
if role == "pooled" then
    assert(http.request("GET", endpoint, "/idle") == 200)
    http.clear_pool()
    return
elseif role == "request" then
    return { request = http.request, quit = task.quit }
end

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

-- All requests in this batch must share a connection.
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

    assert(request(conn, "POST", "/zero") == 0)
    assert(conn:write("HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok"))

    request(conn, "GET", "/empty")
    assert(conn:write("HTTP/1.1 204 No Content\r\nConnection: close\r\n\r\n"))
    assert(conn:read() == nil)
end)

-- Reuse the same output table across all three request APIs.
local headers <const> = { ["content-length"] = "1" }
local writer <const> = http.request_stream_body("PUT", address, "/upload", headers, nil, #data)
writer:write(data)
local status <const>, result <const> = writer:finish()
assert(status == 200 and result == "ok" and headers["content-length"] == "2")
local lines <const> = http.request_stream_response("GET", address, "/lines", headers)
writer:close() -- the connection now belongs to lines
assert(lines.status == 200 and lines.header == headers)
assert(headers["content-length"] == nil and headers["transfer-encoding"] == "chunked")
assert(lines:readline() == "a")
assert(lines:readline() == "")
assert(lines:readline() == "last")
assert(lines:readline() == nil and headers["x-end"] == "yes")
local _, empty <const> = http.request("HEAD", address, "/head", headers)
assert(empty == "" and headers["content-length"] == "100")
assert(headers["transfer-encoding"] == nil and headers["x-end"] == nil)
local _, body <const> = http.request("GET", address, "/chunked")
assert(body == "abcde")
local zero <close> = http.request_stream_body("POST", address, "/zero", nil, nil, 0)
local code <const>, text <const> = zero:finish()
assert(code == 200 and text == "ok")
assert(http.request("GET", address, "/empty") == 204)
group:wait()

-- A connection may be established before the first write, with no HTTP bytes sent.
do
    local unsent <close> = http.request_stream_body("POST", address, "/unsent", nil, nil, 3)
    local conn <close> = assert(listener:accept())
    unsent:close()
    assert(conn:read() == nil)
end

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

-- The server waits for the reader to close before finishing the body.
group:fork(function()
    local conn <close> = assert(listener:accept())
    assert(request(conn, "POST", "/stream") == 3 and conn:read(3) == "abc")
    assert(conn:write("HTTP/1.1 200 OK\r\nContent-Length: 9\r\n\r\nxyz"))
    assert(conn:read() == nil)
end)
local upload <close> = http.request_stream_body("POST", address, "/stream", headers, nil, 3)
upload:write("a")
upload:write("bc")
local stream <close> = upload:response()
upload:close()
assert(stream.status == 200 and stream.header == headers and headers["content-length"] == "9")
assert(stream:read(3) == "xyz")
assert(not pcall(upload.finish, upload))
stream:close()
group:wait()

-- The writer still owns the connection while waiting for the status line.
local pending <close> = http.request_stream_body("POST", address, "/cancel", nil, nil, 0)
group:fork(function()
    local conn <close> = assert(listener:accept())
    assert(request(conn, "POST", "/cancel") == 0)
    pending:close()
    assert(conn:read() == nil)
end)
local received <const>, reason <const> = pcall(pending.response, pending)
assert(not received and reason.kind == "closed", reason)
group:wait()

local function serve(path, reply)
    local conn <close> = assert(listener:accept())
    request(conn, "GET", path)
    assert(conn:write(reply))
end
group:fork(serve, "/fold", "HTTP/1.1 200 OK\r\nX-A: foo\r\n  bar\r\n\tbaz\r\nX-B: one\r\nX-B: two\r\n\t three\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
local folded <const> = {}
assert(http.request("GET", address, "/fold", folded) == 200)
assert(folded["x-a"] == "foo bar baz")
assert(folded["x-b"][1] == "one" and folded["x-b"][2] == "two three")
group:wait()

-- Explicitly clearing the child's pool closes its idle connection.
group:fork(function()
    local conn <close> = assert(listener:accept())
    request(conn, "GET", "/idle")
    assert(conn:write("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"))
    assert(conn:read() == nil)
end)
task.spawn("httpc", "pooled", address)
group:wait()

group:fork(serve, "/truncated", "HTTP/1.1 200 OK\r\nContent-Length: 5\r\n\r\nabc")
local complete, truncated = pcall(http.request, "GET", address, "/truncated")
assert(not complete and truncated.kind == "read" and truncated.message == "Incomplete HTTP response body")
group:wait()

group:fork(serve, "/bad-chunk", "HTTP/1.1 200 OK\r\nTransfer-Encoding: chunked\r\n\r\nx\r\n")
local bad <close> = http.request_stream_response("GET", address, "/bad-chunk")
local parsed, malformed = pcall(bad.readsome, bad, 10)
assert(not parsed and malformed.kind == "protocol" and malformed.message == "Invalid HTTP chunk size")
assert(getmetatable(malformed) == nil)
group:wait()

group:fork(serve, "/unavailable", "HTTP/1.1 503 Unavailable\r\nContent-Length: 0\r\nConnection: close\r\n\r\n")
assert(http.request("GET", address, "/unavailable") == 503)
group:wait()

group:fork(serve, "/large-header", "HTTP/1.1 200 OK\r\nX: " .. ("a"):rep(8192) .. "\r\n\r\n")
local valid, oversized = pcall(http.request, "GET", address, "/large-header")
assert(not valid and oversized.kind == "protocol")
group:wait()

-- The peer closes its idle end without sending Connection: close.
group:fork(serve, "/stale", "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nok")
assert(http.request("GET", address, "/stale", headers) == 200)
assert(headers["content-length"] == "2")
group:wait()

group:fork(serve, "/eof", "HTTP/1.0 200 OK\r\n\r\nuntil EOF")
-- The stale connection fails once. Only the caller starts a new request.
assert(not pcall(http.request_stream_response, "GET", address, "/eof"))
local response <close> = http.request_stream_response("GET", address, "/eof", headers)
assert(headers["content-length"] == nil)
local parts <const> = {}
for part in response do
    parts[#parts + 1] = part
end
assert(table.concat(parts) == "until EOF")
group:wait()

-- The server processed the POST but closed before replying. The next
-- connection must start with the caller's GET, never a replay of the POST.
group:fork(function()
    local conn <close> = assert(listener:accept())
    request(conn, "GET", "/reuse")
    assert(conn:write("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"))
    assert(request(conn, "POST", "/order") == 2)
    assert(conn:read(2) == "42")
    conn:close()

    local next_conn <close> = assert(listener:accept())
    listener:close()
    request(next_conn, "GET", "/reuse")
    assert(next_conn:write("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"))
    request(next_conn, "POST", "/bad")
    assert(next_conn:write("HTTP/1.1 200 OK\r\nbad header\r\n\r\n"))
end)
assert(http.request("GET", address, "/reuse") == 200)
local posted <const>, reason <const> = pcall(http.request, "POST", address, "/order", nil, nil, "42")
assert(not posted and reason.kind == "read" and reason.message == "Missing HTTP status line")
assert(http.request("GET", address, "/reuse") == 200)
local ok <const>, err <const> = pcall(http.request, "POST", address, "/bad")
assert(not ok and err.kind == "protocol" and err.message == "Invalid HTTP response header")
group:wait()
http.clear_pool()

-- Bind without listening so the port is unavailable throughout the RPC.
do
    local fd <close> = assert(require("bee.socket").create("tcp"))
    assert(fd:bind(host, 0))
    local _, port = fd:info("socket"):value()
    local service = task.spawn("httpc", "request")
    local ok, err = pcall(task.call, service, "request", "GET", host .. ":" .. port, "/")
    task.send(service, "quit")
    assert(not ok and err.kind == "connect" and math.type(err.code) == "integer" and err.code ~= 0)
    assert(tostring(err):find(err.message, 1, true))
end

local plain <close> = assert(socket.listen("tcp", host, 0))
local https <const> = "https://" .. host .. ":" .. plain.port
local function client_hello(conn)
    local head <const> = assert(conn:read(5))
    assert(head:byte(1) == 22)
    assert(conn:read(string.unpack(">I2", head, 4)))
end

-- Withhold the server handshake until the writer cancels the request.
local tls_writer
group:fork(function()
    local conn <close> = assert(plain:accept())
    client_hello(conn)
    tls_writer:close()
    assert(conn:read() == nil)
end)
tls_writer = http.request_stream_body("POST", https, "/cancel", nil, nil, 1)
local wrote <const>, err <const> = pcall(tls_writer.write, tls_writer, "x")
assert(not wrote and err.kind == "closed", err)
group:wait()

-- A TLS connection must send a ClientHello and reject a plaintext HTTP reply.
group:fork(function()
    local conn <close> = assert(plain:accept())
    client_hello(conn)
    assert(conn:write("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n"))
end)
local accepted <const>, reason <const> = pcall(http.request, "GET", https, "/")
assert(not accepted and reason.kind == "tls" and reason.message:find("TLS handshake", 1, true), reason)
group:wait()
io.write("httpc: OK\n")
