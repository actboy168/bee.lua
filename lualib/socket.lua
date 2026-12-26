local task <const> = require "bee.task"
local network <const> = task.uniqueservice "network"
local socket <const> = {}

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
				assert((size or available - skip + 1) <= limit, "Line too long")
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
		local ok <const>, chunk = pcall(readchunk, s)
		s.reading = nil
		if not ok then
			error(chunk, 0)
		end
		if not chunk then
			if parts then
				parts[#parts + 1] = data:sub(pos)
				s.data, s.pos = table.concat(parts), 1
			end
			return nil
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
		local plain <const>, out <const>, eof <const> = self.tls:read(data)
		if not plain then
			local err <const>, alert <const> = out, eof
			task.call(network, "write", self.handle, alert)
			error(err, 0)
		end
		self.eof = eof
		if out then
			assert(task.call(network, "write", self.handle, out))
		end
		if #plain > 0 then
			result = result == "" and plain or result .. plain
		end
		data = ""
	until not out or eof or not self.handle
	return result
end

local function receive(self)
	while self.handle and not self.eof do
		local data <const> = task.call(network, "read", self.handle)
		if not self.handle then
			return nil
		end
		if not data or not self.tls then
			return data
		end
		local plain <const> = decrypt(self, data)
		if #plain > 0 then
			return plain
		end
	end
end

local connection <const> = socket.stream(receive)
local listener <const> = {}
listener.__index = listener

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
		task.call(network, "close", handle)
	else
		-- 异常展开栈时 __close 不能挂起。
		task.fork(task.call, network, "close", handle)
	end
end

connection.close, connection.__close = close, close
listener.close, listener.__close = close, close

-- 在加密和跨服务传输之前分段，避免大块上传绕过 network 的背压。
local WRITE_CHUNK <const> = 1024 * 1024

local function write(self, data)
	for i = 1, #data, WRITE_CHUNK do
		if not self.handle then
			return nil, "Socket closed"
		end
		local chunk = #data <= WRITE_CHUNK and data or data:sub(i, i + WRITE_CHUNK - 1)
		if self.tls then
			chunk = assert(self.tls:write(chunk))
		end
		local ok <const>, err <const> = task.call(network, "write", self.handle, chunk)
		if not ok then
			return nil, err or "Socket write failed"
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

local function handshake(conn, host)
	local tls <const> = require "bee.tls"
	client_ctx = client_ctx or tls.newctx()
	local ctx <const> = tls.newtls("client", client_ctx, host)
	conn.tls = ctx
	assert(task.call(network, "write", conn.handle, ctx:handshake()))
	while not ctx:finished() do
		local data <const> = assert(task.call(network, "read", conn.handle), "TLS handshake interrupted")
		local ok <const>, out <const> = pcall(ctx.handshake, ctx, data)
		if not ok then
			local first <const> = data:byte()
			if first < 20 or first > 23 then
				error("TLS handshake failed: server returned plain text:\n" .. data)
			end
			error(out, 0)
		end
		if out then
			assert(task.call(network, "write", conn.handle, out))
		end
	end
	-- 握手的最后一批密文里可能已有应用数据。
	conn.data = decrypt(conn, "")
end

function socket.connect(protocol, host, port)
	local handle <const>, err <const> = task.call(network, "connect", protocol == "tls" and "tcp" or protocol, host, port)
	if not handle then
		return nil, err
	end
	local conn <const> = setmetatable({ handle = handle }, connection)
	if protocol == "tls" then
		local ok <const>, reason <const> = pcall(handshake, conn, host)
		if not ok then
			conn:close()
			return nil, reason
		end
	end
	return conn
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
