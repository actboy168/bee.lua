local task <const> = require "bee.task"
local socket <const> = require "bee.socket"
local async <const> = require "bee.async"

local asfd <const> = assert(async.create(512))

local SUCCESS <const> = async.SUCCESS
local OP_READ <const> = async.OP_READ
local OP_WRITE <const> = async.OP_WRITE
local OP_ACCEPT <const> = async.OP_ACCEPT
local OP_CONNECT <const> = async.OP_CONNECT

local kRbSize <const> = 64 * 1024
local kWbSize <const> = 64 * 1024

local sockets <const> = {}
local connecting <const> = {}
local next_handle = 0

local function failure(kind, message, code)
    if not message then
        message = kind .. " failed"
        if code and code ~= 0 then
            message = message .. " (net:" .. code .. ")"
        end
    end
    return { kind = kind, message = message, code = code }
end

local function register(s)
    next_handle = next_handle + 1
    sockets[next_handle] = s
    return next_handle
end

local function close_fd(fd)
    asfd:cancel(fd)
    fd:close()
end

local function finish_read(s)
    s.eof = true
    task.wakeup(s.rb)
end

local function close_stream(s, err)
    if s.closed then
        return
    end
    s.closed = true
    s.error = err
    if s.rb then
        finish_read(s)
        -- 读失败时若仍有在途写，等 OP_WRITE 再关闭底层连接。
        if s.wb:buffered() > 0 then
            return
        end
    end
    close_fd(s.fd)
end

local function submit_read(s)
    if not s.eof then
        local ok <const>, msg <const>, code <const> = s.rb:submit()
        if ok == nil then
            close_stream(s, failure("read", msg, code))
        end
    end
end

local function on_read(s, status, code)
    if status == async.CLOSE then
        -- 对端仅关闭了写方向，仍可向它发送数据。
        finish_read(s)
    elseif status ~= SUCCESS then
        close_stream(s, failure("read", nil, code))
    elseif not task.wakeup(s.rb) then
        submit_read(s)
    end
end

local function create_stream(newfd)
    newfd:option("nodelay", 1)
    newfd:option("rcvbuf", 4 * 1024 * 1024)
    local s <const> = { fd = newfd }
    s.rb = asfd:readbuf(newfd, kRbSize, s)
    s.wb = asfd:writebuf(newfd, s)
    return register(s)
end

-- OP_EVENT 只需让 wait 返回，处理完同批 I/O 后由调度器检查邮箱。
local mailbox <const> = async.event()
assert(asfd:associate(mailbox))
task.set_event(mailbox)

local function poll()
    -- 等待 I/O 完成事件，最多 10ms（避免永久阻塞 worker 线程）
    for op, udata, st, data, code in asfd:wait(10) do
        if op == OP_READ then
            on_read(udata, st, code)
        elseif op == OP_WRITE then
            if udata.closed then
                close_fd(udata.fd)
            elseif st ~= SUCCESS then
                close_stream(udata, failure("write", nil, code))
            end
            task.wakeup(udata.wb)
        elseif op == OP_ACCEPT or op == OP_CONNECT then
            if st == SUCCESS then
                task.wakeup(udata, op == OP_ACCEPT and data or true)
            else
                task.wakeup(udata, nil, failure(op == OP_ACCEPT and "accept" or "connect", nil, code))
            end
        end
    end
end

local S <const> = {}

function S.listen(protocol, host, port)
    local fd, err, code = socket.create(protocol)
    if not fd then
        return nil, failure("listen", err, code)
    end
    asfd:associate(fd)
    local ok
    ok, err, code = fd:bind(host, port)
    if ok then
        ok, err, code = fd:listen()
    end
    if not ok then
        fd:close()
        return nil, failure("listen", err, code)
    end
    if port == 0 then
        local _, bound <const> = fd:info("socket"):value()
        port = bound
    end
    return register { fd = fd, is_listener = true }, port
end

function S.connect(protocol, host, port, key)
    local ep <const> = socket.endpoint("hostname", host, port)
    if not ep then
        return nil, failure("resolve", string.format("resolve hostname failed: %s:%d", host, port))
    end
    local _, _, family <const> = ep:value()
    if family == "inet6" then
        if protocol == "tcp" then
            protocol = "tcp6"
        elseif protocol == "udp" then
            protocol = "udp6"
        end
    end
    local fd, err, code = socket.create(protocol)
    if not fd then
        return nil, failure("connect", err, code)
    end
    asfd:associate(fd)
    local ok
    ok, err, code = asfd:submit_connect(fd, ep, fd)
    if not ok then
        fd:close()
        return nil, failure("connect", err, code)
    end
    if key then
        connecting[key] = fd
    end
    task.idle_handler(poll)
    local result <const>, reason <const> = task.wait(fd)
    if key then
        if not connecting[key] then
            fd:close()
            return nil, failure("closed", "Socket closed")
        end
        connecting[key] = nil
    end
    if not result then
        close_fd(fd)
        return nil, reason
    end
    return create_stream(fd)
end

function S.accept(h)
    local s <const> = assert(sockets[h], "Invalid fd.")
    assert(s.is_listener, "Not a listener.")
    local wait_token <const> = {}
    local submitted <const>, err <const>, code <const> = asfd:submit_accept(s.fd, wait_token)
    if not submitted then
        return nil, failure("accept", err, code)
    end
    task.idle_handler(poll)
    local newfd <const>, reason <const> = task.wait(wait_token)
    if not newfd then
        return nil, reason
    end
    local ok <const>, err <const>, code <const> = newfd:status()
    if not ok then
        newfd:close()
        return nil, failure("accept", err, code)
    end
    return create_stream(newfd)
end

function S.write(h, data)
    local s <const> = assert(sockets[h], "Invalid fd.")
    if s.closed or not s.wb then
        return nil, s.error or failure("closed", "Socket closed")
    end
    local wb <const> = s.wb
    local buffered <const> = wb:buffered()
    -- 下一块留在本次 RPC 中。上一批排空后即可提交，无需再往返业务服务。
    if buffered > 0 and buffered + #data > kWbSize then
        task.wait(wb)
        if s.closed then
            return nil, s.error or failure("closed", "Socket closed")
        end
    end
    wb:write(data)
    local ok <const>, err <const>, code <const> = wb:submit()
    if ok == nil then
        wb:close()
        close_stream(s, failure("write", err, code))
        return nil, s.error
    end
    return true
end

function S.read(h)
    local s <const> = assert(sockets[h], "Invalid fd.")
    local rb <const> = assert(s.rb, "Read not allowed.")
    while true do
        local data <const> = rb:read()
        -- 业务服务消费这一批时，下一批可以继续填充环形缓冲区。
        submit_read(s)
        if data then
            return data
        end
        if s.eof then
            return nil, s.error
        end
        task.wait(rb)
    end
end

function S.close(h)
    local s <const> = sockets[h]
    if not s then
        local fd <const> = connecting[h]
        if fd then
            -- Keep the socket alive until OP_CONNECT, even if it races cancel.
            connecting[h] = nil
            asfd:cancel(fd)
        end
        return
    end
    sockets[h] = nil
    while s.wb and s.wb:buffered() > 0 do
        task.wait(s.wb)
    end
    close_stream(s)
end

return S
