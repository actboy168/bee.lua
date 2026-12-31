local lt = require "ltest"
local socket = require "bee.socket"
local select = require "bee.select"
local thread = require "bee.thread"
local fs = require "bee.filesystem"

local function simple_select(fd, mode)
    local s <close> = select.create()
    if mode == "r" then
        s:event_add(fd, select.SELECT_READ)
        s:wait()
    elseif mode == "w" then
        s:event_add(fd, select.SELECT_WRITE)
        s:wait()
    elseif mode == "rw" then
        s:event_add(fd, select.SELECT_READ | select.SELECT_WRITE)
        local event = 0
        for _, e in s:wait() do
            event = event | e
        end
        return event
    else
        assert(false)
    end
end

local function assertNotThreadError()
    local msg = thread.errlog()
    if msg then
        lt.failure(msg)
    end
end

local function file_exists(filename)
    local f, _, errno = io.open(filename, "r")
    if f then
        f:close()
        return true
    end
    return errno ~= 2
end

local function syncSend(fd, data)
    while true do
        simple_select(fd, "w")
        local n = fd:send(data)
        if not n then
            return n, data
        else
            data = data:sub(n + 1)
            if data == "" then
                return true
            end
        end
    end
end

local function syncRecv(fd, n)
    local res = ""
    while true do
        simple_select(fd, "r")
        local data = fd:recv(n)
        if data == nil then
            return nil, n
        elseif data == false then
        else
            n = n - #data
            res = res..data
            if n <= 0 then
                return res
            end
        end
    end
end

local function syncEcho(from, to, msg)
    lt.assertEquals(syncSend(from, msg), true)
    lt.assertEquals(syncRecv(to, #msg), msg)
end

local test_socket = lt.test "socket"

function test_socket:test_error_code()
    local fd <close> = assert(socket.create "tcp")
    local peer, message, code = fd:info "peer"
    lt.assertNil(peer)
    lt.assertEquals(math.type(code), "integer")
    lt.assertTrue(code ~= 0 and message:find("(net:" .. code .. ")", 1, true) ~= nil)
end

local TestUnixSock = "test.unixsock"

local supportAutoUnlink = false
local function detectAutoUnlink()
    if supportAutoUnlink then
        lt.assertEquals(file_exists(TestUnixSock), false)
    else
        fs.remove(TestUnixSock)
    end
end

function test_socket:test_bind()
    do
        local fd = lt.assertIsUserdata(socket.create "tcp")
        lt.assertIsBoolean(fd:bind("127.0.0.1", 0))
        fd:close()
    end
    do
        local fd = lt.assertIsUserdata(socket.create "udp")
        lt.assertIsBoolean(fd:bind("127.0.0.1", 0))
        fd:close()
    end
    do
        lt.assertErrorMsgEquals([[bad argument #1 to 'bee.socket.create' (invalid option 'icmp')]], socket.create, "icmp")
    end
    do
        fs.remove(TestUnixSock)
        local fd = lt.assertIsUserdata(socket.create "unix")
        lt.assertIsBoolean(fd:bind(TestUnixSock))
        lt.assertEquals(file_exists(TestUnixSock), true)
        fd:close()
    end
    do
        local fd = lt.assertIsUserdata(socket.create "unix")
        lt.assertIsBoolean(fd:bind(TestUnixSock))
        lt.assertEquals(file_exists(TestUnixSock), true)
        fd:close()
        detectAutoUnlink()
    end
end

function test_socket:test_tcp_connect()
    local server = lt.assertIsUserdata(socket.create "tcp")
    lt.assertIsBoolean(server:bind("127.0.0.1", 0))
    lt.assertIsBoolean(server:listen())
    local address, port = server:info "socket":value()
    lt.assertIsString(address)
    lt.assertIsNumber(port)
    for _ = 1, 2 do
        local client = lt.assertIsUserdata(socket.create "tcp")
        lt.assertIsBoolean(client:connect("127.0.0.1", port))
        client:close()
    end
    server:close()
end

function test_socket:test_unix_connect()
    fs.remove(TestUnixSock)
    --TODO: 某些低版本的windows过不了？
    --lt.assertEquals(socket.create "unix":connect(TestUnixSock), nil)
    --lt.assertEquals(file_exists(TestUnixSock), false)

    local server = lt.assertIsUserdata(socket.create "unix")
    lt.assertIsBoolean(server:bind(TestUnixSock))
    lt.assertIsBoolean(server:listen())
    lt.assertEquals(file_exists(TestUnixSock), true)
    for _ = 1, 2 do
        local client = lt.assertIsUserdata(socket.create "unix")
        lt.assertIsBoolean(client:connect(TestUnixSock))
        client:close()
    end
    server:close()
    detectAutoUnlink()
end

function test_socket:test_tcp_accept()
    local server = lt.assertIsUserdata(socket.create "tcp")
    lt.assertIsBoolean(server:bind("127.0.0.1", 0))
    lt.assertIsBoolean(server:listen())
    local address, port = server:info "socket":value()
    lt.assertIsString(address)
    lt.assertIsNumber(port)
    for _ = 1, 2 do
        local client = lt.assertIsUserdata(socket.create "tcp")
        lt.assertIsBoolean(client:connect("127.0.0.1", port))
        simple_select(server, "r")
        simple_select(client, "w")
        local session = lt.assertIsUserdata(server:accept())
        lt.assertEquals(client:status(), true)
        lt.assertEquals(session:status(), true)
        session:close()
        client:close()
    end
    server:close()
end

function test_socket:test_unix_accept()
    fs.remove(TestUnixSock)
    local server = lt.assertIsUserdata(socket.create "unix")
    lt.assertIsBoolean(server:bind(TestUnixSock))
    lt.assertIsBoolean(server:listen())
    lt.assertEquals(file_exists(TestUnixSock), true)
    for _ = 1, 2 do
        local client = lt.assertIsUserdata(socket.create "unix")
        lt.assertIsBoolean(client:connect(TestUnixSock))
        simple_select(server, "r")
        simple_select(client, "w")
        local session = lt.assertIsUserdata(server:accept())
        lt.assertEquals(client:status(), true)
        lt.assertEquals(session:status(), true)
        session:close()
        client:close()
    end
    server:close()
    detectAutoUnlink()
end

function test_socket:test_pair()
    local server, client = assert(socket.pair())
    lt.assertIsUserdata(server)
    lt.assertIsUserdata(client)
    syncEcho(server, client, "ok")
    client:close()
    server:close()
end

if require("bee.platform").os == "windows" then
    function test_socket:test_pair_concurrent()
        local subprocess = require "bee.subprocess"
        local shell = require "shell"
        local dir = fs.current_path() / ("pair-"..subprocess.get_id())
        fs.remove_all(dir)
        lt.assertEquals(fs.create_directory(dir), true)
        local path = (dir / "bee1.tmp"):string()
        local marker = assert(io.open(path, "wb"))
        marker:write "keep"
        marker:close()

        local processes = {}
        for i = 1, 4 do
            processes[i] = shell:runlua([[
                local subprocess = require "bee.subprocess"
                local socket = require "bee.socket"
                local select = require "bee.select"
                local stale_path = os.getenv("TMP") .. "/bee" .. string.format("%x", subprocess.get_id()) .. ".0.tmp"
                local stale = assert(io.open(stale_path, "wb"))
                stale:write "stale"
                stale:close()
                local poll <close> = select.create()
                local tag = assert(io.read(1))
                for _ = 1, 16 do
                    local a, b = assert(socket.pair())
                    poll:event_add(a, select.SELECT_READ)
                    assert(b:send(tag) == 1)
                    poll:wait(1000)
                    assert(a:recv(1) == tag)
                    poll:event_del(a)
                    a:close()
                    b:close()
                end
                local check = assert(io.open(stale_path, "rb"))
                assert(check:read "a" == "stale")
                check:close()
                assert(os.remove(stale_path))
            ]], { stdin = true, env = { TMP = dir:string(), TEMP = dir:string() } })
        end
        for i, process in ipairs(processes) do
            process.stdin:write(tostring(i))
            process.stdin:close()
        end
        local results = {}
        local time = require "bee.time"
        local deadline = time.monotonic() + 5000
        for i, process in ipairs(processes) do
            subprocess.select({ process }, math.max(0, deadline - time.monotonic()))
            if process:is_running() then
                process:kill()
            end
            results[i] = process:wait()
            process:detach()
        end

        local file = io.open(path, "rb")
        local content = file and file:read "a"
        if file then file:close() end
        local removed = fs.remove_all(dir)
        lt.assertEquals(results, { 0, 0, 0, 0 })
        lt.assertEquals(content, "keep")
        lt.assertEquals(removed, 2)
    end
end

function test_socket:test_sendv_argument_error()
    local server, client = assert(socket.pair())
    local parts = {}
    for i = 1, 17 do
        parts[i] = string.char(64 + i)
    end
    for _, n in ipairs { 16, 17 } do
        local last = parts[n]
        parts[n] = false
        lt.assertError(server.sendv, server, table.unpack(parts, 1, n))
        lt.assertEquals(client:recv(1), false)
        parts[n] = last
        simple_select(server, "w")
        lt.assertEquals(server:sendv(table.unpack(parts, 1, n)), n)
        lt.assertEquals(syncRecv(client, n), table.concat(parts, "", 1, n))
    end
    client:close()
    server:close()
end

function test_socket:test_recv_buffer()
    local server, client = assert(socket.pair())
    lt.assertError(client.recv, client, -1)
    lt.assertError(client.recvfrom, client, -1)
    lt.assertEquals(client:recv(65536), false)
    syncEcho(server, client, ("a\0"):rep(2048))
    assert(syncSend(server, "x"))
    simple_select(client, "r")
    lt.assertEquals(client:recv(65536), "x")
    client:close()
    server:close()
end

function test_socket:test_sendv()
    local server, client = assert(socket.pair())
    -- 多个分片拼合后等于预期数据
    local parts = { "hello", ", ", "world", "!" }
    local expected = table.concat(parts)
    simple_select(server, "w")
    local n = server:sendv(table.unpack(parts))
    lt.assertIsNumber(n)
    lt.assertEquals(syncRecv(client, #expected), expected)
    -- 单个分片退化为普通 send
    simple_select(server, "w")
    local n2 = server:sendv("abc")
    lt.assertIsNumber(n2)
    lt.assertEquals(syncRecv(client, 3), "abc")
    client:close()
    server:close()
end

local function createEchoThread(name, ...)
    return thread.create(([[
    -- %s
    local protocol, address, port = ...
    local socket = require "bee.socket"
    local select = require "bee.select"
    local function simple_select(fd, mode)
        local s <close> = select.create()
        if mode == "r" then
            s:event_add(fd, select.SELECT_READ)
            s:wait()
        elseif mode == "w" then
            s:event_add(fd, select.SELECT_WRITE)
            s:wait()
        elseif mode == "rw" then
            s:event_add(fd, select.SELECT_READ | select.SELECT_WRITE)
            local event = 0
            for _, e in s:wait() do
                event = event | e
            end
            return event
        else
            assert(false)
        end
    end

    local client = assert(socket.create(protocol))
    client:connect(address, port)
    simple_select(client, "w")
    assert(client:status())
    local queue = ""
    while true do
        local event = simple_select(client, "rw")
        if event & select.SELECT_READ then
            local data = client:recv()
            if data == nil then
                break
            elseif data == false then
            else
                queue = queue .. data
            end
        end
        if event & select.SELECT_WRITE then
            if #queue == 0 then
                goto continue
            end
            local n = client:send(queue)
            if n == nil then
                break
            elseif n == false then
            else
                queue = queue:sub(n + 1)
            end
        end
        ::continue::
    end
    client:close()
]]):format(name), ...)
end

local function createTcpEchoTest(name, f)
    local server = lt.assertIsUserdata(socket.create "tcp")
    lt.assertIsBoolean(server:bind("127.0.0.1", 0))
    lt.assertIsBoolean(server:listen())
    local _, port = server:info "socket":value()
    lt.assertIsNumber(port)
    local client = createEchoThread(name, "tcp", "127.0.0.1", port)
    simple_select(server, "r")
    local session = lt.assertIsUserdata(server:accept())
    lt.assertEquals(session:status(), true)

    f(session)

    session:close()
    server:close()
    thread.wait(client)
    assertNotThreadError()
end

local function createUnixEchoTest(name, f)
    fs.remove(TestUnixSock)
    local server = lt.assertIsUserdata(socket.create "unix")
    lt.assertIsBoolean(server:bind(TestUnixSock))
    lt.assertIsBoolean(server:listen())
    local client = createEchoThread(name, "unix", (TestUnixSock))
    simple_select(server, "r")
    local session = lt.assertIsUserdata(server:accept())
    lt.assertEquals(session:status(), true)

    f(session)

    session:close()
    server:close()
    thread.wait(client)
    assertNotThreadError()
    detectAutoUnlink()
end

local function testEcho1()
end

local function testEcho2(session)
    syncEcho(session, session, "ok")

    lt.assertEquals(syncSend(session, "ok(1)"), true)
    lt.assertEquals(syncSend(session, "ok(2)"), true)
    lt.assertEquals(syncRecv(session, 10), "ok(1)ok(2)")

    lt.assertEquals(syncSend(session, "1234567890"), true)
    lt.assertEquals(syncRecv(session, 2), "12")
    lt.assertEquals(syncRecv(session, 2), "34")
    lt.assertEquals(syncRecv(session, 2), "56")
    lt.assertEquals(syncRecv(session, 2), "78")
    lt.assertEquals(syncRecv(session, 2), "90")
end

local function testEcho3(session)
    local t = {}
    for _ = 1, 10000 do
        t[#t+1] = tostring(math.random(1, 100000))
    end
    local s = table.concat(t, ",")
    syncEcho(session, session, s)
end

function test_socket:test_tcp_echo_1()
    createTcpEchoTest("tcp_echo_1", testEcho1)
end

function test_socket:test_unix_echo_1()
    createUnixEchoTest("unix_echo_1", testEcho1)
end

function test_socket:test_tcp_echo_2()
    createTcpEchoTest("tcp_echo_2", testEcho2)
end

function test_socket:test_unix_echo_2()
    createUnixEchoTest("unix_echo_2", testEcho2)
end

function test_socket:test_tcp_echo_3()
    createTcpEchoTest("tcp_echo_3", testEcho3)
end

function test_socket:test_unix_echo_3()
    createUnixEchoTest("unix_echo_3", testEcho3)
end

function test_socket:test_dump()
    local server = lt.assertIsUserdata(socket.create "tcp")
    lt.assertIsBoolean(server:bind("127.0.0.1", 0))
    lt.assertIsBoolean(server:listen())
    local bindata = server:detach()
    server = socket.fd(bindata)
    local address, port = server:info "socket":value()
    lt.assertIsString(address)
    lt.assertIsNumber(port)
    for _ = 1, 2 do
        local client = lt.assertIsUserdata(socket.create "tcp")
        lt.assertIsBoolean(client:connect("127.0.0.1", port))
        client:close()
    end
    server:close()
end

function test_socket:test_SIGPIPE()
    local server = lt.assertIsUserdata(socket.create "tcp")
    lt.assertIsBoolean(server:bind("127.0.0.1", 0))
    lt.assertIsBoolean(server:listen())
    local address, port = server:info "socket":value()
    lt.assertIsString(address)
    lt.assertIsNumber(port)
    local client = lt.assertIsUserdata(socket.create "tcp")
    lt.assertIsBoolean(client:connect("127.0.0.1", port))
    server:close()
    for _ = 1, 10 do
        syncSend(client, "test")
    end
    client:close()
end

function test_socket:test_udp()
    local a_fd = lt.assertIsUserdata(socket.create "udp")
    local b_fd = lt.assertIsUserdata(socket.create "udp")
    lt.assertEquals(a_fd:bind("127.0.0.1", 0), true)
    lt.assertEquals(b_fd:bind("127.0.0.1", 0), true)
    local a_ep = a_fd:info "socket"
    local b_ep = b_fd:info "socket"
    for _, MSG in ipairs { "", "123" } do
        while b_fd:recvfrom() do end
        local received = false
        for _ = 1, 100 do
            lt.assertEquals(a_fd:sendto(MSG, b_ep), #MSG)
            simple_select(b_fd, "r")
            local r, r_ep = b_fd:recvfrom()
            if r == MSG then
                lt.assertEquals(a_ep, r_ep)
                received = true
                break
            end
        end
        lt.assertEquals(received, true, "udp packet lost")
    end
    a_fd:close()
    b_fd:close()
end

function test_socket:test_udp_unreachable()
    local a_fd = lt.assertIsUserdata(socket.create "udp")
    local b_fd = lt.assertIsUserdata(socket.create "udp")
    lt.assertEquals(a_fd:bind("127.0.0.1", 0), true)
    lt.assertEquals(b_fd:bind("127.0.0.1", 0), true)
    local b_ep = b_fd:info "socket"
    b_fd:close()
    lt.assertEquals(a_fd:sendto("ping", b_ep), 4)
    lt.assertEquals(a_fd:recvfrom(), false)
    lt.assertEquals(a_fd:recvfrom(), false)
    a_fd:close()
end

function test_socket:test_gethostname()
    lt.assertIsString(socket.gethostname())
end
