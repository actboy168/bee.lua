local task <const> = require "bee.task"
local network <const> = task.uniqueservice "network"
local socket <const> = {}

local function closed()
	return { kind = "closed", message = "Socket closed" }
end

local function tls_error(message)
	return { kind = "tls", message = message }
end

-- readchunk 返回下一块非空字节串，EOF 返回 nil。游标和未消费的字节归流所有。
local function slice(data, first, last)
	if first == 1 and last == #data then
		return data
	end
	return data:sub(first, last)
end

local function read(s, readchunk, n, sep, limit)
	assert(not s.reading, "Concurrent stream read")
	local skip <const> = sep and #sep or 0
	local parts
	while true do
		local data <const>, pos <const> = s.data or "", s.pos or 1
		local available <const> = #data - pos + 1
		local size
		if sep then
			local i <const> = data:find(sep, pos, true)
			size = i and i - pos
			if limit then
				if (size or available - skip + 1) > limit then
					return nil, { kind = "protocol", message = "Line too long" }
				end
			end
		elseif available > 0 then
			size = n or (limit and math.min(available, limit) or available)
		end
		if size and size <= available then
			local result <const> = slice(data, pos, pos + size - 1)
			s.pos = pos + size + skip
			if s.pos > #data then
				s.data, s.pos = nil, nil
			end
			if not parts then
				return result
			end
			parts[#parts + 1] = result
			return table.concat(parts)
		end

		s.reading = true
		local ok <const>, chunk, err <const> = pcall(readchunk, s)
		s.reading = nil
		if not ok then
			error(chunk, 0)
		end
		if not chunk then
			if parts then
				parts[#parts + 1] = data:sub(pos)
				s.data, s.pos = table.concat(parts), 1
			end
			return nil, err
		end
		if available > 0 then
			-- 分隔符可能跨块，只需把末尾至多 #sep - 1 个字节带到下一块。
			local keep <const> = sep and math.min(available, skip - 1) or 0
			if available > keep then
				parts = parts or {}
				parts[#parts + 1] = slice(data, pos, #data - keep)
				if n then
					n = n - available
				elseif limit then
					limit = limit - (available - keep)
				end
			end
			if keep > 0 then
				chunk = data:sub(-keep) .. chunk
			end
		end
		s.data, s.pos = chunk, 1
	end
end

function socket.stream(readchunk)
	local stream <const> = {}
	stream.__index = stream

	function stream:read(n)
		if n ~= nil then
			n = math.tointeger(n)
			assert(n and n > 0, "Invalid read size")
		end
		return read(self, readchunk, n)
	end

	function stream:readsome(n)
		assert(n > 0, "Invalid read size")
		return read(self, readchunk, nil, nil, n)
	end

	function stream:readline(sep, limit)
		sep = sep or "\r\n"
		assert(#sep > 0, "Empty separator")
		return read(self, readchunk, nil, sep, limit)
	end

	return stream
end

-- TLS can produce control records while consuming input. Send them as-is
-- before waiting for more bytes, including on the final handshake flight.
local function decrypt(self, data)
	local result = ""
	repeat
		local ok <const>, plain <const>, out <const>, eof <const> = pcall(self.tls.read, self.tls, data)
		if not ok then
			return nil, tls_error(plain)
		end
		if not plain then
			local err <const>, alert <const> = out, eof
			task.call(network, "write", self.handle, alert)
			return nil, tls_error(err)
		end
		self.eof = eof
		if out then
			local sent <const>, err <const> = task.call(network, "write", self.handle, out)
			if not sent then
				return nil, err
			end
		end
		if #plain > 0 then
			result = result == "" and plain or result .. plain
		end
		data = ""
	until not out or eof or not self.handle
	return result
end

local function receive(self)
	while not self.eof do
		if not self.handle then
			return nil, closed()
		end
		local data <const>, err <const> = task.call(network, "read", self.handle)
		if not self.handle then
			return nil, closed()
		end
		if not data or not self.tls then
			return data, err
		end
		local plain <const>, reason <const> = decrypt(self, data)
		if not plain then
			return nil, reason
		end
		if #plain > 0 then
			return plain
		end
	end
end

local connection <const> = socket.stream(receive)
local listener <const> = {}
listener.__index = listener

local function wait_connect(self)
	local pending <const> = assert(self.pending, "Concurrent socket connect")
	local request <const> = self.request
	self.pending, self.request = nil, nil
	local handle <const>, err <const> = pending:wait(request)
	if not self.handle then
		-- The connection may have succeeded before network received close.
		if handle then
			task.call(network, "close", handle)
		end
		return nil, closed()
	end
	self.handle = handle
	return handle, err
end

local function close_handle(self, handle)
	task.call(network, "close", handle)
	if self.pending then
		wait_connect(self)
	end
end

local function close(self, err)
	local handle <const> = self.handle
	if not handle then
		return
	end
	self.handle, self.data, self.pos = nil, nil, nil
	if self.tls then
		self.tls:close()
	end
	if err == nil then
		close_handle(self, handle)
	else
		-- 异常展开栈时 __close 不能挂起。
		task.fork(close_handle, self, handle)
	end
end

connection.close, connection.__close = close, close
listener.close, listener.__close = close, close

-- 在加密和跨服务传输之前分段，避免大块上传绕过 network 的背压。
local WRITE_CHUNK <const> = 1024 * 1024

local function write(self, data)
	for i = 1, #data, WRITE_CHUNK do
		if not self.handle then
			return nil, closed()
		end
		local chunk = #data <= WRITE_CHUNK and data or data:sub(i, i + WRITE_CHUNK - 1)
		if self.tls then
			local ok <const>, cipher <const> = pcall(self.tls.write, self.tls, chunk)
			if not ok then
				return nil, tls_error(cipher)
			end
			chunk = cipher
		end
		local ok <const>, err <const> = task.call(network, "write", self.handle, chunk)
		if not ok then
			return nil, err
		end
	end
	return true
end

function connection:write(data)
	assert(not self.writing, "Concurrent socket write")
	self.writing = true
	local ok <const>, result <const>, err <const> = pcall(write, self, data)
	self.writing = nil
	if not ok then
		error(result, 0)
	end
	return result, err
end

local client_ctx

local function handshake_io(conn, command, ...)
	local result <const>, err <const> = task.call(network, command, conn.handle, ...)
	if not conn.handle then
		error(closed(), 0)
	end
	if not result then
		error(err or { kind = command, message = "TLS handshake interrupted" }, 0)
	end
	return result
end

local function handshake(conn, host)
	local tls <const> = require "bee.tls"
	client_ctx = client_ctx or tls.newctx()
	local ctx <const> = tls.newtls("client", client_ctx, host)
	conn.tls = ctx
	handshake_io(conn, "write", ctx:handshake())
	while not ctx:finished() do
		local data <const> = handshake_io(conn, "read")
		local ok <const>, out <const> = pcall(ctx.handshake, ctx, data)
		if not ok then
			local first <const> = data:byte()
			if first < 20 or first > 23 then
				error("TLS handshake failed: server returned plain text:\n" .. data)
			end
			error(out, 0)
		end
		if out then
			handshake_io(conn, "write", out)
		end
	end
	-- 握手的最后一批密文里可能已有应用数据。
	conn.data = assert(decrypt(conn, ""))
end

local function connected(conn, host)
	if host then
		local ok <const>, reason <const> = pcall(handshake, conn, host)
		if not ok then
			close(conn)
			return nil, type(reason) == "string" and tls_error(reason) or reason
		end
		if not conn.handle then
			return nil, closed()
		end
	end
	return setmetatable(conn, connection)
end

local opening <const> = { close = close, __close = close }
opening.__index = opening
local next_open = 0

function socket.open(protocol, host, port)
	next_open = next_open + 1
	local key <const> = task.id .. ":" .. next_open
	local pending <const> = task.async()
	local request <const> = pending:call(network, "connect", protocol == "tls" and "tcp" or protocol, host, port, key)
	return setmetatable({
		handle = key, pending = pending, request = request, host = protocol == "tls" and host or nil,
	}, opening)
end

function opening:connect()
	if not self.handle then
		return nil, closed()
	end
	local handle <const>, err <const> = wait_connect(self)
	if not handle then
		return nil, err
	end
	local host <const> = self.host
	self.host = nil
	return connected(self, host)
end

function socket.connect(protocol, host, port)
	local handle <const>, err <const> = task.call(network, "connect", protocol == "tls" and "tcp" or protocol, host, port)
	if not handle then
		return nil, err
	end
	return connected({ handle = handle }, protocol == "tls" and host)
end

function socket.listen(protocol, host, port)
	local handle <const>, result <const> = task.call(network, "listen", protocol, host, port)
	if not handle then
		return nil, result
	end
	return setmetatable({ handle = handle, port = result }, listener)
end

function listener:accept()
	local handle <const>, err <const> = task.call(network, "accept", self.handle)
	if not handle then
		return nil, err
	end
	return setmetatable({ handle = handle }, connection)
end

return socket
