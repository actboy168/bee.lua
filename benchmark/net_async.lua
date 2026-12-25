local loop = require "net_loop"
local socket = require "bee.socket"
local async = require "bee.async"

local asfd = async.create(512)

local SUCCESS <const> = async.SUCCESS
local OP_READ <const> = async.OP_READ
local OP_WRITE <const> = async.OP_WRITE
local OP_ACCEPT <const> = async.OP_ACCEPT
local OP_CONNECT <const> = async.OP_CONNECT

local kRbSize <const> = 64 * 1024 -- per-stream read ring buffer size
local kWbSize <const> = 64 * 1024 -- write queue high-water-mark (bytes)

local status = {}
local handle = {}

local function create_handle(fd)
    local h = handle[fd]
    if h then
        return h
    end
    h = #handle + 1
    handle[h] = fd
    handle[fd] = h
    return h
end

local function close_stream(s)
    if s.closed then
        return
    end
    s.closed = true
    if s.wait_read then
        for i, token in ipairs(s.wait_read) do
            loop.wakeup(token)
            s.wait_read[i] = nil
        end
    end
    if s.wb then
        for _, token in ipairs(s.wait_write) do
            loop.wakeup(token)
        end
        s.wait_write = {}
        s.wb = nil
    end
    if s.wait_close then
        for _, token in ipairs(s.wait_close) do
            loop.wakeup(token)
        end
        s.wait_close = nil
    end
    asfd:cancel(s.fd)
    s.fd:close()
end

local function stream_submit_read(s)
    if not s.closed and s.rb:submit() == nil then
        close_stream(s)
    end
end

local function stream_on_read(s, bytes)
    if not bytes or bytes == 0 then
        close_stream(s)
        return
    end
    while s.wait_read and #s.wait_read > 0 do
        local token = s.wait_read[1]
        local n = token[1]
        local data = s.rb:read(n)
        if not data then
            break
        end
        table.remove(s.wait_read, 1)
        loop.wakeup(token, data)
    end
    stream_submit_read(s)
end

local function stream_on_write(s)
    local ww = s.wait_write
    s.wait_write = {}
    for _, token in ipairs(ww) do
        loop.wakeup(token)
    end
end

local function create_stream(newfd)
    local s = {
        fd         = newfd,
        wait_read  = {},
        wait_write = {},
        closed     = false,
    }
    s.rb = asfd:readbuf(newfd, kRbSize, s)
    s.wb = asfd:writebuf(newfd, s)
    status[newfd] = s
    newfd:option("nodelay", 1)
    stream_submit_read(s)
    return create_handle(newfd)
end

local S = {}

function S.listen(protocol, ...)
    local fd, err = socket.create(protocol)
    if not fd then
        return nil, err
    end
    asfd:associate(fd)
    local ok, err = fd:bind(...)
    if not ok then
        return nil, err
    end
    ok, err = fd:listen()
    if not ok then
        return nil, err
    end
    local s = {
        fd = fd,
        closed = false,
        is_listener = true,
    }
    status[fd] = s
    return create_handle(fd)
end

function S.connect(protocol, host, port)
    if host and port then
        local ep = socket.endpoint("hostname", host, port)
        if not ep then
            return nil, string.format("resolve hostname failed: %s:%d", host, port)
        end
        local _, _, family = ep:value()
        if family == "inet6" then
            if protocol == "tcp" then
                protocol = "tcp6"
            elseif protocol == "udp" then
                protocol = "udp6"
            end
        end
    end
    local fd, err = socket.create(protocol)
    if not fd then
        return nil, err
    end
    asfd:associate(fd)
    local wait_token = {}
    local ok, cerr = asfd:submit_connect(fd, host, port, wait_token)
    if not ok then
        fd:close()
        return nil, cerr
    end
    local result = loop.wait(wait_token)
    if not result then
        fd:close()
        return nil, "connect failed"
    end
    return create_stream(fd)
end

function S.accept(h)
    local fd = assert(handle[h], "Invalid fd.")
    local s = status[fd]
    assert(s.is_listener, "Not a listener.")
    local wait_token = {}
    asfd:submit_accept(fd, wait_token)
    local newfd = loop.wait(wait_token)
    if not newfd then
        return nil, "accept failed"
    end
    local ok, err = newfd:status()
    if not ok then
        newfd:close()
        return nil, err
    end
    return create_stream(newfd)
end

function S.send(h, data)
    local fd = assert(handle[h], "Invalid fd.")
    local s = status[fd]
    if s.closed or not s.wb then
        return
    end
    if data == "" then
        return
    end
    local buffered = s.wb:write(data)
    local ok, err = s.wb:submit()
    if ok == nil then
        close_stream(s)
        return nil, err
    end
    if buffered >= kWbSize then
        local token = {}
        s.wait_write[#s.wait_write+1] = token
        loop.wait(token)
    end
    return true
end

function S.recv(h, n)
    local fd = assert(handle[h], "Invalid fd.")
    local s = status[fd]
    if not s.rb then
        error "Read not allowed."
        return
    end
    local data = s.rb:read(n)
    stream_submit_read(s)
    if data or s.closed then
        return data
    end
    local token = { n }
    s.wait_read[#s.wait_read+1] = token
    return loop.wait(token)
end

function S.close(h)
    local fd = handle[h]
    if fd then
        local s = status[fd]
        close_stream(s)
        handle[h] = nil
        handle[fd] = nil
        status[fd] = nil
    end
end

function S.is_closed(h)
    local fd = handle[h]
    if fd then
        return status[fd].closed
    end
    return true
end

local fd_mt = {}
fd_mt.__index = fd_mt

function fd_mt:accept(...)
    local fd, err = loop.call("accept", self.fd, ...)
    if not fd then
        return nil, err
    end
    return setmetatable({ fd = fd }, fd_mt)
end

function fd_mt:send(...)
    return loop.call("send", self.fd, ...)
end

function fd_mt:recv(...)
    return loop.call("recv", self.fd, ...)
end

function fd_mt:close(...)
    return loop.call("close", self.fd, ...)
end

function fd_mt:is_closed(...)
    return loop.call("is_closed", self.fd, ...)
end

local net = {}

function net.wait(timeout)
    for op, udata, st, data in asfd:wait(timeout) do
        if op == OP_READ then
            stream_on_read(udata, st == SUCCESS and data or nil)
        elseif op == OP_WRITE then
            if st == SUCCESS then
                stream_on_write(udata)
            else
                close_stream(udata)
            end
        elseif op == OP_ACCEPT then
            loop.wakeup(udata, st == SUCCESS and data or nil)
        elseif op == OP_CONNECT then
            loop.wakeup(udata, st == SUCCESS and true or nil)
        end
    end
end

function net.listen(...)
    local fd, err = loop.call("listen", ...)
    if not fd then
        return nil, err
    end
    return setmetatable({ fd = fd }, fd_mt)
end

function net.connect(...)
    local fd, err = loop.call("connect", ...)
    if not fd then
        return nil, err
    end
    return setmetatable({ fd = fd }, fd_mt)
end

net.fork = loop.fork
net.schedule = loop.schedule
net.yield = loop.yield

loop.dispatch(S)

return net
