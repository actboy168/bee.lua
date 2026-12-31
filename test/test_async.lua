local lt = require "ltest"
local async = require "bee.async"
local socket = require "bee.socket"
local time = require "bee.time"
local select = require "bee.select"
local platform = require "bee.platform"

local m = lt.test "async"

local SUCCESS <const> = async.SUCCESS
local CLOSE <const> = async.CLOSE
local ERROR <const> = async.ERROR
local CANCEL <const> = async.CANCEL

local function SimpleServer(as, protocol, ...)
    local fd = assert(socket.create(protocol))
    assert(as:associate(fd))
    assert(fd:bind(...))
    assert(fd:listen())
    return fd
end

local function SimpleClient(as, protocol, ...)
    local fd = assert(socket.create(protocol))
    assert(as:associate(fd))
    local ok, err = fd:connect(...)
    assert(ok ~= nil, err)
    return fd
end

local function wait_accept(as, sfd)
    local s <close> = select.create()
    s:event_add(sfd, select.SELECT_READ)
    s:wait()
    local newfd = assert(sfd:accept())
    assert(as:associate(newfd))
    return newfd
end

local function wait_completion(as, timeout)
    timeout = timeout or 1000
    local start = time.monotonic()
    while time.monotonic() - start < timeout do
        for op, token, st, data, errcode in as:wait(100) do
            return op, token, st, data, errcode
        end
    end
    lt.failure("wait_completion timeout")
end

--- 测试创建和基本属性
function m.test_create()
    lt.assertFailed("max_completions is less than or equal to zero.", async.create(-1))
    lt.assertFailed("max_completions is less than or equal to zero.", async.create(0))
    local as <close> = async.create(64)
    lt.assertIsUserdata(as)
end

--- 测试枚举值
function m.test_enum()
    lt.assertIsNumber(SUCCESS)
    lt.assertIsNumber(CLOSE)
    lt.assertIsNumber(ERROR)
    lt.assertIsNumber(CANCEL)
    -- 枚举值应该是不同的
    lt.assertEquals(SUCCESS ~= CLOSE, true)
    lt.assertEquals(SUCCESS ~= ERROR, true)
    lt.assertEquals(SUCCESS ~= CANCEL, true)
    lt.assertEquals(CLOSE ~= ERROR, true)
    lt.assertEquals(CLOSE ~= CANCEL, true)
    lt.assertEquals(ERROR ~= CANCEL, true)
end

function m.test_event()
    local as <close> = assert(async.create(1))
    local other <close> = assert(async.create(1))
    local ev = async.event()
    local tag = {}
    assert(ev:set())
    assert(as:associate(ev, tag))
    assert(not as:associate(ev, "duplicate"))
    assert(not other:associate(ev, "other"))
    other:cancel(ev)
    for i = 1, 3 do
        if i > 1 then
            for _ = 1, 10 do assert(ev:set()) end
        end
        local op, token, status, bytes, errcode = wait_completion(as)
        lt.assertEquals(op, async.OP_EVENT)
        assert(token == tag)
        lt.assertEquals(status, SUCCESS)
        lt.assertEquals(bytes, 0)
        lt.assertEquals(errcode, 0)
        assert(as:poll()() == nil)
    end
    assert(ev:set())
    as:cancel(ev)
    as:cancel(ev)
    assert(as:associate(ev, "new"))
    local op, token = wait_completion(as)
    assert(op == async.OP_EVENT and token == "new")
    assert(as:poll()() == nil)
    assert(ev:set())
    as:stop()
    assert(not as:associate(ev, tag))
    assert(other:associate(ev, false))
    op, token = wait_completion(other)
    assert(op == async.OP_EVENT and token == false)
end

function m.test_event_batch()
    -- A full output span must leave the remaining sources ready.
    local as <close> = assert(async.create(1))
    local events = {}
    for i = 1, 64 do
        local ev = async.event()
        events[i] = ev
        assert(as:associate(ev, i))
        assert(ev:set())
        assert(ev:set())
    end
    for _, i in ipairs { 1, 19, 64 } do
        as:cancel(events[i])
        assert(as:associate(events[i], i + 100))
    end
    local seen = {}
    for _ = 1, 64 do
        local op, token = wait_completion(as)
        assert(op == async.OP_EVENT and not seen[token])
        seen[token] = true
    end
    for i = 1, 64 do
        assert(seen[(i == 1 or i == 19 or i == 64) and i + 100 or i])
    end
    assert(as:poll()() == nil)
end

function m.test_event_rebind()
    local as <close> = assert(async.create(1))
    local ev = async.event()
    -- Keep a single pending notification across descriptor reuse and
    -- cancelled completion packets. Only the last binding may receive it.
    assert(ev:set())
    for i = 1, 128 do
        assert(as:associate(ev, i))
        as:cancel(ev)
    end
    assert(as:associate(ev, "last"))
    local op, token = as:wait(1000)()
    assert(op == async.OP_EVENT and token == "last")
    assert(as:poll()() == nil)
    assert(ev:set())
    op, token = wait_completion(as)
    assert(op == async.OP_EVENT and token == "last")
end

function m.test_event_cancel_iterator()
    local as <close> = assert(async.create(4))
    local ev = async.event()
    assert(as:associate(ev, "old"))
    assert(ev:set())
    local iter = as:wait(1000)
    as:cancel(ev)
    assert(as:associate(ev))
    assert(iter() == nil)
    assert(ev:set())
    local op, token = wait_completion(as)
    assert(op == async.OP_EVENT and token == nil)
end

function m.test_event_cancel_without_token()
    local as <close> = assert(async.create(1))
    local ev = async.event()
    assert(as:associate(ev))
    assert(ev:set())
    as:cancel(ev)
    assert(as:associate(ev, false))
    local op, token = wait_completion(as)
    assert(op == async.OP_EVENT and token == false)
    assert(as:poll()() == nil)
end

function m.test_event_gc()
    local as <close> = assert(async.create(1))
    local weak = setmetatable({}, { __mode = "v" })
    do
        local ev, tag = async.event(), {}
        weak[1], weak[2] = ev, tag
        assert(as:associate(ev, tag))
    end
    collectgarbage "collect"
    assert(weak[1] and weak[2])
    assert(weak[1]:set())
    do
        local op, token = wait_completion(as)
        assert(op == async.OP_EVENT and token == weak[2])
    end
    as:cancel(weak[1])
    collectgarbage "collect"
    collectgarbage "collect"
    assert(not weak[1] and not weak[2])

    local ev = async.event()
    do
        local temp = assert(async.create(1))
        weak[3] = temp
        assert(temp:associate(ev, { temp }))
    end
    collectgarbage "collect"
    collectgarbage "collect"
    assert(not weak[3])
    assert(as:associate(ev, "live"))
end

function m.test_event_io()
    local as <close> = assert(async.create(2))
    local sfd <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local cfd <close> = SimpleClient(as, "tcp", sfd:info "socket")
    local fd <close> = wait_accept(as, sfd)
    local ev = async.event()
    assert(as:associate(ev, "event"))
    assert(as:submit_poll(fd, "poll"))
    assert(cfd:send("x"))
    assert(ev:set())
    local seen = {}
    local start = time.monotonic()
    while not (seen.event and seen.poll) and time.monotonic() - start < 1000 do
        for op, token, status in as:wait(100) do
            assert(status == SUCCESS and not seen[token])
            seen[token] = op
        end
    end
    assert(seen.event == async.OP_EVENT and seen.poll == async.OP_POLL)
    assert(fd:recv(1) == "x")
end

--- 测试 poll 在没有完成事件时返回空
function m.test_poll_empty()
    local as <close> = assert(async.create(64))
    local count = 0
    for _ in as:poll() do
        count = count + 1
    end
    lt.assertEquals(count, 0)
end

--- 测试 wait 超时
function m.test_wait_timeout()
    local as <close> = assert(async.create(64))
    local start = time.monotonic()
    local count = 0
    for _ in as:wait(100) do
        count = count + 1
    end
    local elapsed = time.monotonic() - start
    lt.assertEquals(count, 0)
    -- 只验证确实等待了接近 timeout，避免依赖易抖动的严格上界
    lt.assertEquals(elapsed >= 50, true)
end

--- 测试 TCP write 和 read，token 为字符串
function m.test_tcp_write_read()
    local as <close> = assert(async.create(64))
    local sfd <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local cfd <close> = SimpleClient(as, "tcp", sfd:info "socket")
    local newfd = wait_accept(as, sfd)
    local wb = as:writebuf(cfd, "write_token")
    wb:write("hello")
    lt.assertEquals(wb:submit(), true)
    local op, token, status, bytes = wait_completion(as)
    lt.assertEquals(op, async.OP_WRITE)
    lt.assertEquals(token, "write_token")
    lt.assertEquals(status, SUCCESS)
    lt.assertEquals(bytes, 0) -- writebuf completion always returns 0 bytes

    -- 提交流式读操作，token 为 table
    local read_token = { id = 42 }
    local rb = as:readbuf(newfd, 64, read_token)
    lt.assertEquals(rb:submit(), true)
    op, token, status, bytes = wait_completion(as)
    lt.assertEquals(op, async.OP_READ)
    lt.assertEquals(token, read_token)
    lt.assertEquals(status, SUCCESS)
    lt.assertEquals(bytes, 5)
    -- 从 ring buffer 精确读取
    lt.assertEquals(rb:read(5), "hello")

    newfd:close()
end

--- 测试 TCP accept，token 为 table
function m.test_tcp_accept()
    local as <close> = assert(async.create(64))
    local sfd <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local _, port = sfd:info "socket":value()

    local accept_token = { op = "accept" }
    lt.assertEquals(as:submit_accept(sfd, accept_token), true)

    -- 连接到服务器以触发 accept
    local cfd <close> = SimpleClient(as, "tcp", "127.0.0.1", port)

    local _, token, status, newfd = wait_completion(as)
    lt.assertEquals(token, accept_token)
    lt.assertEquals(status, SUCCESS)
    -- accept 完成后返回新的 socket userdata
    lt.assertIsUserdata(newfd)

    -- 关闭 accepted fd
    newfd:close()
end

--- 测试 TCP connect，token 为数字
function m.test_tcp_connect()
    local as <close> = assert(async.create(64))
    local sfd <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local _, port = sfd:info "socket":value()

    local cfd <close> = assert(socket.create "tcp")
    assert(as:associate(cfd))
    lt.assertEquals(as:submit_connect(cfd, "127.0.0.1", port, 99), true)

    local op, token, status = wait_completion(as)
    lt.assertEquals(op, async.OP_CONNECT)
    lt.assertEquals(token, 99)
    lt.assertEquals(status, SUCCESS)
    as:cancel(cfd)
    assert(as:poll()() == nil)
end

function m.test_unix_accept_connect()
    local path = "test_async.unixsock"
    local cleanup <close> = setmetatable({}, { __close = function() os.remove(path) end })
    local as <close> = assert(async.create(1))
    local server <close> = SimpleServer(as, "unix", path)
    local ep = assert(socket.endpoint("unix", path))
    for _, queued in ipairs { false, true } do
        local client <close> = assert(socket.create "unix")
        assert(as:associate(client))
        if not queued then
            assert(as:submit_accept(server, "accept"))
        end
        assert(as:submit_connect(client, ep, "connect"))
        local accepted, connected
        for _ = 1, 2 do
            local op, token, status, data, err = wait_completion(as)
            assert(status == SUCCESS and err == 0)
            if op == async.OP_ACCEPT then
                assert(token == "accept" and not accepted)
                accepted = lt.assertIsUserdata(data)
            else
                assert(op == async.OP_CONNECT and token == "connect" and not connected)
                connected = true
                if queued then
                    assert(as:submit_accept(server, "accept"))
                end
            end
        end
        local peer <close> = assert(accepted)
        assert(connected and client:status() and peer:status())
        local rb = as:readbuf(peer, 16, "read")
        local wb = as:writebuf(client, "write")
        assert(rb:submit())
        wb:write("x")
        assert(wb:submit())
        local seen = {}
        for _ = 1, 2 do
            local op, token, status = wait_completion(as)
            assert(status == SUCCESS)
            seen[token] = op
        end
        assert(seen.read == async.OP_READ and seen.write == async.OP_WRITE)
        assert(rb:read() == "x")
        assert(as:poll()() == nil)
    end
end

function m.test_unix_connect_error()
    local as <close> = assert(async.create(1))
    local client <close> = assert(socket.create "unix")
    assert(as:associate(client))
    local ep = assert(socket.endpoint("unix", "test_async_missing.unixsock"))
    local ok, _, code = as:submit_connect(client, ep, "missing")
    if ok then
        local op, token, status, _, err = wait_completion(as)
        assert(op == async.OP_CONNECT and token == "missing")
        assert(status == ERROR and err ~= 0)
    else
        assert(code and code ~= 0)
    end
    assert(as:poll()() == nil)
end

function m.test_tcp_connect_cancel()
    local as <close> = assert(async.create(1))
    local listener <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local client <close> = assert(socket.create "tcp")
    assert(as:associate(client))
    assert(as:associate(client))
    local weak <const> = setmetatable({}, { __mode = "v" })
    do
        local ep <const> = listener:info "socket"
        local token <const> = {}
        weak[1], weak[2] = ep, token
        assert(as:submit_connect(client, ep, token))
        as:cancel(client)
        as:cancel(client)
        -- The connection may have completed before cancellation.
        local op, result, status = wait_completion(as)
        assert(op == async.OP_CONNECT and result == token)
        assert(status == CANCEL or status == SUCCESS)
    end
    assert(as:poll()() == nil)
    collectgarbage "collect"
    collectgarbage "collect"
    assert(next(weak) == nil)
end

--- 测试文件读写
function m.test_file_read_write()
    local as <close> = assert(async.create(64))
    local fs = require "bee.filesystem"
    local filepath = fs.current_path() / "test_async_file.txt"

    -- 创建测试文件
    do
        local f = assert(io.open(filepath:string(), "wb"))
        f:write("hello async file io")
        f:close()
    end

    -- 打开文件用于读取，关联到异步实例
    local rf = assert(io.open(filepath:string(), "rb"))
    assert(as:associate_file(rf))

    -- 提交文件读操作，token 为字符串
    lt.assertEquals(as:submit_file_read(rf, 128, 0, "fread"), true)
    local op, token, status, bytes = wait_completion(as)
    lt.assertEquals(op, async.OP_FILE_READ)
    lt.assertEquals(token, "fread")
    lt.assertEquals(status, SUCCESS)
    lt.assertEquals(bytes, "hello async file io")

    rf:close()

    -- 打开文件用于写入，关联到异步实例
    local wf = assert(io.open(filepath:string(), "wb"))
    assert(as:associate_file(wf))
    lt.assertEquals(as:submit_file_write(wf, "written by async", 0, "fwrite"), true)
    op, token, status, bytes = wait_completion(as)
    lt.assertEquals(op, async.OP_FILE_WRITE)
    lt.assertEquals(token, "fwrite")
    lt.assertEquals(status, SUCCESS)
    lt.assertEquals(bytes, 16) -- "written by async" 长度为 16

    wf:close()

    -- 验证写入内容
    local fr = assert(io.open(filepath:string(), "rb"))
    lt.assertEquals(fr:read "*a", "written by async")
    fr:close()

    fs.remove(filepath)
end

function m.test_file_read_stop()
    local as <close> = assert(async.create(1))
    local path = "test_async_stop.tmp"
    assert(io.open(path, "wb")):write("data"):close()
    local file <close> = assert(io.open(path, "rb"))
    assert(as:associate_file(file))
    local weak = setmetatable({}, { __mode = "v" })
    do
        local token = { as }
        weak[1] = token
        assert(as:submit_file_read(file, 65536, 0, token))
    end
    collectgarbage "collect"
    assert(weak[1])
    assert(as:stop())
    collectgarbage "collect"
    collectgarbage "collect"
    lt.assertIsNil(weak[1])
    lt.assertFailed("async is stopped", as:submit_file_read(file, 1, 0, false))
    lt.assertFailed("async is stopped", as:submit_file_write(file, "x", 0, false))
    file:close()
    assert(os.remove(path))
end

--- 测试文件偏移量读写
function m.test_file_read_write_offset()
    local as <close> = assert(async.create(64))
    local fs = require "bee.filesystem"
    local filepath = fs.current_path() / "test_async_offset.txt"

    -- 创建测试文件
    do
        local f = assert(io.open(filepath:string(), "wb"))
        f:write("0123456789ABCDEF")
        f:close()
    end

    -- 从偏移量 10 读取，token 为数字
    local rf = assert(io.open(filepath:string(), "rb"))
    assert(as:associate_file(rf))

    lt.assertEquals(as:submit_file_read(rf, 6, 10, 1), true)
    local _, token, status, bytes = wait_completion(as)
    lt.assertEquals(token, 1)
    lt.assertEquals(status, SUCCESS)
    lt.assertEquals(bytes, "ABCDEF")

    rf:close()
    fs.remove(filepath)
end

--- 测试读取已关闭的连接
function m.test_read_closed()
    local as <close> = assert(async.create(64))
    local sfd <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local cfd <close> = SimpleClient(as, "tcp", sfd:info "socket")
    local newfd = wait_accept(as, sfd)

    -- 关闭客户端
    cfd:close()

    -- 在服务端提交读操作应该收到 close 状态
    local read_token = { op = "read_closed" }
    local rb = as:readbuf(newfd, 64, read_token)
    lt.assertEquals(rb:submit(), true)
    local _, token, status = wait_completion(as)
    lt.assertEquals(token, read_token)
    lt.assertEquals(status, CLOSE)

    newfd:close()
end

--- 测试多个并发请求，token 为循环变量（数字）
function m.test_multiple_requests()
    local as <close> = assert(async.create(64))
    local sfd <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local _, port = sfd:info "socket":value()

    -- 创建多个客户端连接
    local clients = {}
    local servers = {}
    for i = 1, 3 do
        clients[i] = SimpleClient(as, "tcp", "127.0.0.1", port)
        servers[i] = wait_accept(as, sfd)
    end

    -- 提交多个写操作，token 为数字
    local wbs = {}
    for i = 1, 3 do
        wbs[i] = as:writebuf(clients[i], i)
        wbs[i]:write("msg"..i)
        lt.assertEquals(wbs[i]:submit(), true)
    end

    -- 收集所有完成事件
    local results = {}
    local deadline = time.monotonic() + 1000
    while #results < 3 and time.monotonic() < deadline do
        for op, token, status, bytes in as:wait(100) do
            results[#results+1] = { op = op, token = token, status = status, bytes = bytes }
        end
    end
    lt.assertEquals(#results, 3)

    -- 验证所有请求都成功
    for _, r in ipairs(results) do
        lt.assertEquals(r.status, SUCCESS)
        lt.assertEquals(r.bytes, 0) -- writebuf completion always returns 0 bytes
    end

    for i = 1, 3 do
        clients[i]:close()
        servers[i]:close()
    end
end

--- 测试 readbuf 创建和 ring buffer 基本操作
function m.test_readbuf()
    local as <close> = assert(async.create())
    local fd <close> = assert(socket.create "tcp")
    lt.assertErrorMsgEquals("bufsize must be positive", as.readbuf, as, fd, 0, nil)
    lt.assertErrorMsgEquals("bufsize must be positive", as.readbuf, as, fd, -1, nil)

    local rb = as:readbuf(fd, 64, nil)
    lt.assertIsUserdata(rb)

    -- 空 ring buffer：read 返回 nil
    lt.assertEquals(rb:read(1), nil)
    lt.assertEquals(rb:read(), nil)
    fd:close()
    lt.assertFailed("socket is closed", rb:submit())
end

function m.test_buffer_submit()
    local as <close> = assert(async.create())
    local listener <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local client <close> = SimpleClient(as, "tcp", listener:info "socket")
    local peer <close> = wait_accept(as, listener)
    local rb = as:readbuf(peer, 16, false)
    local wb = as:writebuf(client, nil)
    lt.assertEquals(rb:submit(), true)
    lt.assertEquals(rb:submit(), false)
    lt.assertEquals(wb:submit(), false)
    lt.assertEquals(wb:write("abc"), 3)
    lt.assertEquals(wb:submit(), true)
    -- 在第一次提交后追加的数据也要写完，只产生一次 OP_WRITE。
    lt.assertEquals(wb:write("def"), 6)
    lt.assertEquals(wb:submit(), false)
    lt.assertErrorMsgEquals("write is in progress", wb.close, wb)

    local received, drained = 0, false
    while received < 6 or not drained do
        -- 每次只取一个完成通知，同批剩余通知应可继续获取。
        local op, token, st, bytes = wait_completion(as)
        assert(st == SUCCESS)
        if op == async.OP_READ then
            assert(token == false and bytes > 0)
            received = received + bytes
            if received < 6 then assert(rb:submit()) end
        else
            assert(op == async.OP_WRITE and token == nil and not drained)
            assert(bytes == 0 and wb:buffered() == 0)
            drained = true
        end
    end
    lt.assertEquals(rb:read(), "abcdef")
    assert(as:poll()() == nil)
end

function m.test_buffer_gc()
    local as <close> = assert(async.create())
    local listener <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local client <close> = SimpleClient(as, "tcp", listener:info "socket")
    local weak = setmetatable({}, { __mode = "v" })
    do
        local fd = wait_accept(as, listener)
        local s = {}
        s.rb = as:readbuf(fd, 16, s)
        s.wb = as:writebuf(fd, s)
        weak[1], weak[2], weak[3], weak[4] = fd, s, s.rb, s.wb
        assert(s.rb:submit())
    end
    collectgarbage "collect"
    assert(weak[1] and weak[2] and weak[3] and weak[4])
    assert(client:send("x"))
    do
        local op, s, status = wait_completion(as)
        assert(op == async.OP_READ and status == SUCCESS and s == weak[2])
        assert(s.rb:read() == "x")
        s.wb:write("unsubmitted")
        as:cancel(weak[1])
    end
    collectgarbage "collect"
    collectgarbage "collect"
    assert(next(weak) == nil)
end

function m.test_buffer_cancel()
    local as <close> = assert(async.create())
    local listener <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local client <close> = SimpleClient(as, "tcp", listener:info "socket")
    local peer <close> = wait_accept(as, listener)
    local weak = setmetatable({}, { __mode = "v" })
    do
        local rb = as:readbuf(peer, 16, "cancel")
        weak[1] = rb
        assert(rb:submit())
        as:cancel(peer)
        peer:close()
        client:close()
    end
    local op, token, status = wait_completion(as)
    assert(op == async.OP_READ and token == "cancel")
    assert(status == CANCEL or status == CLOSE or status == ERROR)
    assert(as:poll()() == nil)
    collectgarbage "collect"
    collectgarbage "collect"
    assert(weak[1] == nil)
end

-- Cancellation must complete without either endpoint being closed.
function m.test_cancel_and_reuse()
    local as <close> = assert(async.create())
    local listener <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local client <close> = SimpleClient(as, "tcp", listener:info "socket")
    local peer <close> = wait_accept(as, listener)
    local rb <const> = as:readbuf(peer, 16, "read")
    for _, submitted in ipairs { false, true } do
        assert(rb:submit())
        if submitted then
            assert(as:poll()() == nil)
        end
        as:cancel(peer)
        local op, token, status = wait_completion(as)
        assert(op == async.OP_READ and token == "read" and status == CANCEL)
        assert(as:poll()() == nil)
    end
    assert(rb:submit())
    assert(client:send("ok"))
    local op, token, status = wait_completion(as)
    assert(op == async.OP_READ and token == "read" and status == SUCCESS)
    assert(rb:read() == "ok")
end

--- 测试 rb:submit() + rb:read 流式接收
function m.test_stream_read()
    local as <close> = assert(async.create(64))
    local sfd <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local cfd <close> = SimpleClient(as, "tcp", sfd:info "socket")
    local newfd = wait_accept(as, sfd)
    local rb = as:readbuf(newfd, 256, "r1")

    -- 发送两段数据
    local wb = as:writebuf(cfd, "w1")
    wb:write("helloworld")
    lt.assertEquals(wb:submit(), true)
    wait_completion(as)  -- write done

    -- 投递 stream read，token 为字符串
    lt.assertEquals(rb:submit(), true)
    local _, token, status, bytes = wait_completion(as)
    lt.assertEquals(token, "r1")
    lt.assertEquals(status, SUCCESS)
    lt.assertEquals(bytes >= 1, true)

    -- rb:read(n) 不足时返回 nil
    local total = rb:read()   -- 取全部
    lt.assertEquals(total ~= nil, true)
    lt.assertEquals(#total >= 1, true)

    -- 再取时为空
    lt.assertEquals(rb:read(), nil)

    newfd:close()
end

--- 测试 rb:readline
function m.test_readline()
    local as <close> = assert(async.create(64))
    local sfd <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local cfd <close> = SimpleClient(as, "tcp", sfd:info "socket")
    local newfd = wait_accept(as, sfd)
    local rb = as:readbuf(newfd, 256, "recv")
    local wb = as:writebuf(cfd, "send")

    local function recv()
        lt.assertEquals(rb:submit(), true)
        local _, _, status = wait_completion(as)
        lt.assertEquals(status, SUCCESS)
    end

    local function send(data)
        wb:write(data)
        lt.assertEquals(wb:submit(), true)
        local op, token, status = wait_completion(as)
        assert(op == async.OP_WRITE and token == "send" and status == SUCCESS)
    end

    -- 默认分隔符 \r\n
    send("hello\r\nworld\r\n")
    recv()
    lt.assertEquals(rb:readline(), "hello\r\n")
    lt.assertEquals(rb:readline(), "world\r\n")
    lt.assertEquals(rb:readline(), nil)

    -- 自定义分隔符 \n
    send("foo\nbar\n")
    recv()
    lt.assertEquals(rb:readline("\n"), "foo\n")
    lt.assertEquals(rb:readline("\n"), "bar\n")
    lt.assertEquals(rb:readline("\n"), nil)

    -- 多字节自定义分隔符
    send("a|b|c|b|")
    recv()
    lt.assertEquals(rb:readline("|b|"), "a|b|")
    lt.assertEquals(rb:readline("|b|"), "c|b|")
    lt.assertEquals(rb:readline("|b|"), nil)

    -- 不完整行返回 nil，read() 仍可取出
    send("no-sep")
    recv()
    lt.assertEquals(rb:readline(), nil)
    lt.assertEquals(rb:read(), "no-sep")

    newfd:close()
end

if platform.os == "windows" then
    function m.test_socket_association()
        local as <close> = assert(async.create())
        local other <close> = assert(async.create())
        local weak = setmetatable({}, { __mode = "v" })
        do
            local fd = assert(socket.create "tcp")
            weak[1] = fd
            assert(as:associate(fd))
            assert(as:associate(fd))
            assert(not other:associate(fd))
            assert(fd:close())
        end
        collectgarbage "collect"
        collectgarbage "collect"
        assert(weak[1] == nil)

        -- Windows can immediately recycle the numeric handle of the closed fd.
        local server <close> = assert(socket.create "tcp")
        assert(server:bind("127.0.0.1", 0))
        assert(server:listen())
        local ok, _, err = as:submit_accept(server, "unassociated")
        assert(ok == nil and err ~= 0)
        assert(other:associate(server))
        assert(not as:associate(server))
        assert(not as:submit_accept(server, "wrong loop"))
        assert(other:submit_accept(server, "right loop"))
        as:cancel(server)
        local client <close> = SimpleClient(as, "tcp", server:info "socket")
        local op, token, status, data = wait_completion(other)
        assert(op == async.OP_ACCEPT and token == "right loop" and status == SUCCESS)
        local peer <close> = data
        assert(other:associate(peer))
        assert(not as:associate(peer))
        assert(not as:submit_poll(peer, "wrong loop"))
        assert(other:stop())
        assert(not other:associate(server))
        assert(not other:submit_accept(server, "stopped"))
    end

    function m.test_stop_pending_accept()
        local as <close> = assert(async.create())
        local server <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
        assert(as:submit_accept(server, "cancel"))
        as:cancel(server)
        local op, token, status = wait_completion(as)
        assert(op == async.OP_ACCEPT and token == "cancel" and status == CANCEL)
        assert(as:submit_accept(server, "stop"))
        assert(as:stop())
        -- A stopped loop must not consume the listener's next connection.
        local other <close> = assert(async.create())
        local client <close> = SimpleClient(other, "tcp", server:info "socket")
        local sel <close> = select.create()
        assert(sel:event_add(server, select.SELECT_READ))
        sel:wait(1000)
        local peer <close> = assert(server:accept())
        assert(client:status() and peer:status())
    end

    function m.test_stop_pending_read()
        for _, stop in ipairs { true, false } do
            local as = assert(async.create())
            local listener <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
            local client <close> = SimpleClient(as, "tcp", listener:info "socket")
            local peer <close> = wait_accept(as, listener)
            local rb = as:readbuf(peer, 16, "stop")
            assert(rb:submit())
            if stop then
                assert(as:stop())
                lt.assertFailed("async is stopped", rb:submit())
                assert(as:poll()() == nil)
            else
                as, rb = nil, nil
                collectgarbage "collect"
                collectgarbage "collect"
            end
            -- 停止后原 socket 仍然可用，挂起的读不能再拿走后续数据。
            local sel <close> = select.create()
            sel:event_add(peer, select.SELECT_READ)
            assert(client:send("x"))
            sel:wait(1000)
            lt.assertEquals(peer:recv(1), "x")
        end
    end
end

--- 测试 writebuf 多段发送
function m.test_writebuf()
    local as <close> = assert(async.create(64))
    local sfd <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local cfd <close> = SimpleClient(as, "tcp", sfd:info "socket")
    local newfd = wait_accept(as, sfd)

    -- 多段写入同一个 writebuf，单次 wb:submit() 发完，token 为 table
    local write_tok = { id = "wb_tok" }
    local wb = as:writebuf(cfd, write_tok)
    local parts = { "hel", "lo,", " wo", "rld" }
    local expected = table.concat(parts)
    for _, s in ipairs(parts) do wb:write(s) end
    lt.assertEquals(wb:submit(), true)
    local _, token, status = wait_completion(as)
    lt.assertEquals(token, write_tok)
    lt.assertEquals(status, SUCCESS)

    -- 验证数据完整性：可能分多次收到（如 BSD/kqueue 逐段发送）
    local rb = as:readbuf(newfd, 64, "read_tok")
    local received = 0
    while received < #expected do
        lt.assertEquals(rb:submit(), true)
        local _, _, rstatus, rbytes = wait_completion(as)
        lt.assertEquals(rstatus, SUCCESS)
        received = received + rbytes
    end
    lt.assertEquals(rb:read(#expected), expected)

    lt.assertEquals(wb:buffered(), 0)
    lt.assertEquals(wb:write("ping"), 4)
    lt.assertEquals(wb:write(""), 4)
    lt.assertEquals(wb:write("x"), 5)
    lt.assertEquals(wb:buffered(), 5)
    wb:close()
    lt.assertEquals(wb:buffered(), 0)
    lt.assertEquals(wb:submit(), false)

    newfd:close()
end

--- 测试 submit_poll：只监听 fd 可读性，不消费数据，token 为字符串
function m.test_submit_poll()
    local as <close> = assert(async.create(64))
    local sfd <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local cfd <close> = SimpleClient(as, "tcp", sfd:info "socket")
    local newfd = wait_accept(as, sfd)

    -- 对服务端 fd 提交 poll 请求
    local poll_tok = "poll"
    lt.assertEquals(as:submit_poll(newfd, poll_tok), true)

    -- 客户端发送数据，触发服务端 fd 可读
    local wb = as:writebuf(cfd, "write")
    wb:write("poll_test")
    lt.assertEquals(wb:submit(), true)

    -- 收集 write 和 poll 两个 completions，顺序不确定
    local results = {}
    local timeout = 1000
    local start = time.monotonic()
    while #results < 2 and time.monotonic() - start < timeout do
        for op, token, status, bytes, errcode in as:wait(100) do
            results[#results+1] = { op = op, token = token, status = status, bytes = bytes, errcode = errcode }
        end
    end
    lt.assertEquals(#results, 2)

    -- 按 token 找到 poll completion
    local poll_result
    for _, r in ipairs(results) do
        if r.token == poll_tok then
            poll_result = r
            break
        end
    end
    lt.assertIsTable(poll_result)
    lt.assertEquals(poll_result.status, SUCCESS)
    lt.assertEquals(poll_result.bytes, 0)   -- poll 不消费数据，bytes 为 0
    lt.assertEquals(poll_result.errcode, 0)

    -- 验证数据未被消费：仍然可以正常读取
    local read_tok = "read"
    local rb = as:readbuf(newfd, 64, read_tok)
    lt.assertEquals(rb:submit(), true)
    local _, token, status, bytes = wait_completion(as)
    lt.assertEquals(token, read_tok)
    lt.assertEquals(status, SUCCESS)
    lt.assertEquals(bytes, 9) -- "poll_test" 长度为 9
    lt.assertEquals(rb:read(9), "poll_test")

    newfd:close()
end

--- 测试 submit_poll 配合 channel fd
function m.test_submit_poll_channel()
    local channel = require "bee.channel"
    channel.create "poll_test_ch"
    local ch = channel.query "poll_test_ch"

    local as <close> = assert(async.create(64))
    assert(as:associate(ch:fd()))

    if platform.os == "windows" then
        assert(as:associate(ch:fd()))
        assert(as:submit_poll(ch:fd(), "cancel"))
        as:cancel(ch:fd())
        as:cancel(ch:fd())
        local op, token, status = wait_completion(as)
        assert(op == async.OP_POLL and token == "cancel" and status == CANCEL)
        assert(as:poll()() == nil)
    end

    -- 提交 poll 请求，token 为 table
    local poll_tok = { ch = "poll_test_ch" }
    lt.assertEquals(as:submit_poll(ch:fd(), poll_tok), true)

    -- 向 channel push 数据，触发 fd 可读
    ch:push("hello", 42)

    -- 等待 poll completion
    local got_op, got_tok, got_status, got_bytes, got_errcode
    local deadline2 = time.monotonic() + 1000
    while not got_op and time.monotonic() < deadline2 do
        for op, token, status, bytes, errcode in as:wait(100) do
            got_op      = op
            got_tok     = token
            got_status  = status
            got_bytes   = bytes
            got_errcode = errcode
        end
    end
    lt.assertEquals(got_tok, poll_tok)
    lt.assertEquals(got_status, SUCCESS)
    lt.assertEquals(got_bytes, 0)
    lt.assertEquals(got_errcode, 0)

    -- 验证数据未被消费：channel pop 仍然可以取到数据
    local ok, msg, num = ch:pop()
    lt.assertEquals(ok, true)
    lt.assertEquals(msg, "hello")
    lt.assertEquals(num, 42)

    as:cancel(ch:fd())
    channel.destroy "poll_test_ch"
end

--- 测试 stop
function m.test_stop()
    local as = assert(async.create(64))
    lt.assertEquals(as:stop(), true)
end

--- 测试 close 标记（__close 元方法）
function m.test_close()
    do
        local as <close> = async.create(64)
        -- 离开作用域时应该自动调用 stop
    end
    -- 没有崩溃即通过
end

--- 测试 rb:submit()：read_buf 回绕时一次提交两段
-- 场景：先收满 (cap-2) 字节使 tail 接近末尾，消费后再用 rb:submit()
-- 此时 write_ptr 指向末尾偏移 (cap-2)，write_len=2，free_cap=cap；
-- rb:submit() 会构造两段 iobuf：第一段 2 字节到缓冲区末尾，
-- 第二段 (cap-2) 字节回绕到缓冲区头部，覆盖全部空闲空间。
function m.test_read_wraparound()
    local as <close> = assert(async.create(64))
    local sfd <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local cfd <close> = SimpleClient(as, "tcp", sfd:info "socket")
    local newfd = wait_accept(as, sfd)

    -- cap=16，先收 14 字节（cap-2）使 tail=14
    -- 先提交读再发送，确保不与后续 send 合并到同一个 TCP segment。
    local rb = as:readbuf(newfd, 16, "readv_tok")
    lt.assertEquals(rb:submit(), true)
    local fill_data = string.rep("x", 14)
    cfd:send(fill_data)
    local _, _, s1, b1 = wait_completion(as)
    lt.assertEquals(s1, SUCCESS)
    -- 可能分批到达，循环直到收到全部 14 字节
    local got = b1
    while got < 14 do
        lt.assertEquals(rb:submit(), true)
        local _, _, s2, b2 = wait_completion(as)
        lt.assertEquals(s2, SUCCESS)
        got = got + b2
    end
    -- 消费掉全部数据：head 追上 tail（=14），缓冲区清空
    rb:read(14)

    -- 现在 tail=14, head=14，write_ptr 在偏移 14（=14 & 15），write_len=2，free_cap=16
    -- rb:submit() 会用两段：[offset14..15] + [offset0..13]
    -- 先提交读再发送，确保 rb:submit() 时 read_buf 处于回绕状态
    local payload = string.rep("A", 2) .. string.rep("B", 14)  -- 16 字节，填满两段
    lt.assertEquals(rb:submit(), true)
    cfd:send(payload)
    local op, tok, rs, rb2 = wait_completion(as)
    lt.assertEquals(tok, "readv_tok")
    lt.assertEquals(rs, SUCCESS)
    lt.assertEquals(op, async.OP_READ)
    -- 收到的字节数应等于发送量（16 字节 ≤ free_cap=16）
    lt.assertEquals(rb2 > 0, true)

    -- 数据完整性：循环读取直到收到全部 16 字节
    local received = rb2
    while received < 16 do
        lt.assertEquals(rb:submit(), true)
        local _, _, rs2, rb3 = wait_completion(as)
        lt.assertEquals(rs2, SUCCESS)
        received = received + rb3
    end
    lt.assertEquals(rb:submit(), false) -- 缓冲区已满
    lt.assertEquals(rb:read(16), payload)

    newfd:close()
end

--- 测试 write 批量提交：多个 entry 一次 wb:submit()，只产生一次 completion
function m.test_write_batch()
    local as <close> = assert(async.create(64))
    local sfd <close> = SimpleServer(as, "tcp", "127.0.0.1", 0)
    local cfd <close> = SimpleClient(as, "tcp", sfd:info "socket")
    local newfd = wait_accept(as, sfd)

    -- 多个小 entry 写入同一个 writebuf，一次提交应合并为单次 OP_WRITE completion
    local write_tok = "batch_write"
    local wb = as:writebuf(cfd, write_tok)
    local parts = { "aaa", "bbb", "ccc", "ddd", "eee" }
    local expected = table.concat(parts)
    for _, s in ipairs(parts) do wb:write(s) end

    lt.assertEquals(wb:submit(), true)
    local op, token, wstatus = wait_completion(as)
    lt.assertEquals(token, write_tok)
    lt.assertEquals(wstatus, SUCCESS)
    lt.assertEquals(op, async.OP_WRITE)

    -- 验证数据完整性：循环读取直到收满 #expected 字节
    local rb = as:readbuf(newfd, 64, "r")
    local received = 0
    while received < #expected do
        lt.assertEquals(rb:submit(), true)
        local _, _, rstatus, rbytes = wait_completion(as)
        lt.assertEquals(rstatus, SUCCESS)
        received = received + rbytes
    end
    lt.assertEquals(rb:read(#expected), expected)

    newfd:close()
end
