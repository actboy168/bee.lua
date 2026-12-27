local socket <const> = require "socket"
local http <const> = {}

local HEADER_LIMIT <const> = 8192

local function has_token(value, token)
	if type(value) == "table" then
		value = table.concat(value, ",")
	end
	return value and ("," .. value:lower() .. ","):find(",%s*" .. token .. "%s*,") ~= nil
end

local function request_head(method, host, url, header, length)
	local lines <const> = { string.format("%s %s HTTP/1.1", method, url) }
	local connection, has_host, chunked
	if header then
		for k, v in pairs(header) do
			local name <const> = k:lower()
			if name == "host" then
				has_host = true
			elseif name == "connection" then
				connection = v
			elseif name == "transfer-encoding" then
				chunked = v:lower() == "chunked"
			end
			if name ~= "content-length" then
				lines[#lines + 1] = string.format("%s: %s", k, v)
			end
		end
	end
	if not has_host then
		lines[#lines + 1] = "Host: " .. host
	end
	if not connection then
		lines[#lines + 1] = "Connection: keep-alive"
	end
	if not chunked and (length or (method ~= "GET" and method ~= "HEAD")) then
		lines[#lines + 1] = string.format("Content-Length: %d", length or 0)
	end
	return table.concat(lines, "\r\n") .. "\r\n\r\n", not has_token(connection, "close")
end

local function read(message, data, err)
	if not data and (err or message) then
		error(err or { kind = "read", message = message }, 0)
	end
	return data
end

local function protocol(value, message)
	if not value then
		error({ kind = "protocol", message = message }, 0)
	end
	return value
end

local function read_headers(conn, header, limit)
	local name
	while true do
		local line <const> = read("Incomplete HTTP headers", conn:readline("\r\n", limit - 2))
		if line == "" then
			return
		end
		limit = limit - #line - 2
		if line:find("^[ \t]") then
			protocol(name, "Invalid HTTP response header")
			local suffix <const> = line:gsub("^[ \t]+", " ")
			local previous <const> = header[name]
			if type(previous) == "table" then
				previous[#previous] = previous[#previous] .. suffix
			else
				header[name] = previous .. suffix
			end
		else
			local key <const>, value <const> = line:match("^([^:]+):%s*(.-)%s*$")
			name = protocol(key, "Invalid HTTP response header"):lower()
			local previous <const> = header[name]
			if type(previous) == "table" then
				previous[#previous + 1] = value
			elseif previous then
				header[name] = { previous, value }
			else
				header[name] = value
			end
		end
	end
end

local function response_head(conn, method)
	local version, code, header
	repeat
		local line <const> = read(nil, conn:readline("\r\n", HEADER_LIMIT - 2))
		if not line then
			-- readline 在 EOF 时会保留不足一行的字节。
			local partial <const> = code or read(nil, conn:read())
			error({ kind = "read", message = partial and "Incomplete HTTP response" or "Missing HTTP status line" }, 0)
		end
		version, code = line:match("^HTTP/(%d+%.%d+)%s+(%d%d%d)")
		code = protocol(tonumber(code), "Invalid HTTP status line")
		header = {}
		read_headers(conn, header, HEADER_LIMIT - #line - 2)
	until code >= 200 or code == 101

	local connection <const> = header.connection
	local keep <const> = version == "1.1" or has_token(connection, "keep%-alive")
	local response <const> = {
		conn = conn,
		header = header,
		status = code,
		connected = true,
		keepalive = keep and not has_token(connection, "close") and code ~= 101,
	}
	local encoding <const> = header["transfer-encoding"]
	local length <const> = header["content-length"]
	if method == "HEAD" or code == 204 or code == 304 or code < 200 then
		response.remaining = 0
	elseif encoding and (type(encoding) ~= "string" or encoding:lower() ~= "identity") then
		protocol(type(encoding) == "string" and encoding:lower() == "chunked", "Unsupported transfer-encoding")
		response.chunked = true
	elseif length then
		local n <const> = math.tointeger(length)
		protocol(n and n >= 0, "Invalid Content-Length")
		response.remaining = n
	else
		-- 响应体由 EOF 定界，无法复用连接。
		response.keepalive = false
	end
	return response
end

-- 返回一块响应体和是否已经读到本次响应的边界。
local function read_body_chunk(response)
	local conn <const> = response.conn
	local n = response.remaining
	if response.chunked and not n then
		local line <const> = read("Missing HTTP chunk size", conn:readline("\r\n", 128))
		n = tonumber(line:match("^[^;]*"), 16)
		protocol(n and n >= 0, "Invalid HTTP chunk size")
		if n == 0 then
			read_headers(conn, response.header, HEADER_LIMIT)
			return nil, true
		end
	elseif not n then
		local data <const> = read(nil, conn:read())
		return data, not data
	end

	local data <const> = read("Incomplete HTTP response body", conn:readsome(n))
	n = n - #data
	if n == 0 and response.chunked then
		protocol(read("Incomplete HTTP chunk terminator", conn:read(2)) == "\r\n", "Invalid HTTP chunk terminator")
		n = nil
	end
	response.remaining = n
	return data, n == 0
end

local function endpoint(host)
	local scheme, authority = host:match("^(%a+)://(.+)$")
	scheme = scheme and scheme:lower() or "http"
	authority = authority or host
	assert(scheme == "http" or scheme == "https", "Invalid protocol: " .. scheme)
	local addr, port = authority:match("^%[([^%]]+)%]:(%d+)$")
	if not addr then
		addr, port = authority:match("^([^:]+):(%d+)$")
	end
	if not addr then
		addr = authority:match("^%[([^%]]+)%]$") or authority
		if addr:find(":") then
			authority = "[" .. addr .. "]"
		end
	end
	local tls <const> = scheme == "https"
	port = tonumber(port) or (tls and 443 or 80)
	return tls and "tls" or "tcp", addr, port, authority, scheme .. "://" .. addr .. ":" .. port
end

-- 池中只有空闲连接。正在上传或读取响应的请求独占连接。
local pool = {}

function http.clear_pool()
	local old <const> = pool
	pool = {}
	for _, conns in pairs(old) do
		for _, conn in ipairs(conns) do
			conn:close()
		end
	end
end

local function close(self, err)
	local conn <const> = self.conn
	self.conn, self.head = nil, nil
	self.connected, self.data, self.pos = nil, nil, nil
	if conn then
		conn:close(err)
	end
end

local function release(self)
	if not self.key or self.conn.eof then
		return close(self)
	end
	local conns <const> = pool[self.key] or {}
	pool[self.key] = conns
	conns[#conns + 1] = self.conn
	self.conn, self.connected = nil, nil
end

local function checked(self, f, ...)
	local ok <const>, a <const>, b <const> = pcall(f, ...)
	if not ok then
		close(self)
		error(a, 0)
	end
	return a, b
end

local function read_body(self)
	if self.conn then
		local data <const>, done <const> = checked(self, read_body_chunk, self)
		if done then
			release(self)
		end
		return data
	end
end

local response <const> = socket.stream(read_body)
response.close, response.__close = close, close

function response:padding()
	return self:read(), self
end
response.__call = response.padding

-- 行可以跨越 HTTP chunk，最后一行也可能没有换行符。
local readline <const> = response.readline
function response:readline()
	local line <const> = readline(self, "\n")
	if not line then
		return self:read()
	end
	return line:sub(-1) == "\r" and line:sub(1, -2) or line
end

local function read_response(conn, key, method, recvheader)
	local resp <const> = response_head(conn, method)
	if recvheader then
		for name in next, recvheader do
			recvheader[name] = nil
		end
		for name, value in pairs(resp.header) do
			recvheader[name] = value
		end
		resp.header = recvheader
	end
	resp.key = resp.keepalive and key
	if resp.remaining == 0 then
		release(resp)
	end
	return setmetatable(resp, response)
end

local function read_all(resp)
	local parts <const> = {}
	for data in resp do
		parts[#parts + 1] = data
	end
	return resp.status, table.concat(parts)
end

local writer <const> = {}
writer.__index = writer
writer.close, writer.__close = close, close

local function send_request(self, data)
	local conn <const> = self.conn
	local size <const> = data and #data or 0
	assert(size <= self.remaining, "Request body exceeds Content-Length")
	if self.head then
		if self.opening then
			assert(conn:connect())
			self.opening = nil
		end
		assert(conn:write(self.head))
		self.head = nil
	end
	if size > 0 then
		assert(conn:write(data))
		self.remaining = self.remaining - size
	end
	assert(self.conn, "Request already closed")
end

function writer:write(data)
	assert(self.conn, "Request already closed")
	checked(self, send_request, self, data)
end

function writer:response()
	assert(self.conn, "Request already closed")
	if self.remaining ~= 0 then
		close(self)
		error("Incomplete request body")
	end
	if self.head then
		checked(self, send_request, self)
	end
	local resp <const> = checked(self, read_response, self.conn, self.key, self.method, self.recvheader)
	self.conn = nil
	return resp
end

function writer:finish()
	return read_all(self:response())
end

local function begin(conn, key, head, method, recvheader, content)
	assert(conn:write(head))
	if content then
		assert(conn:write(content))
	end
	return read_response(conn, key, method, recvheader)
end

local function request(method, hostname, url, recvheader, header, content, length)
	local protocol <const>, addr <const>, port <const>, host <const>, key <const> = endpoint(hostname)
	local head <const>, keep <const> = request_head(method, host, url, header, length or (content and #content))
	local idle <const> = pool[key]
	local cached <const> = idle and table.remove(idle)
	if idle and #idle == 0 then
		pool[key] = nil
	end
	if length then
		return setmetatable({
			conn = cached or socket.open(protocol, addr, port), opening = not cached,
			head = head, key = keep and key, method = method, recvheader = recvheader, remaining = length,
		}, writer)
	end
	local conn <const> = cached or assert(socket.connect(protocol, addr, port))
	local ok <const>, result <const> = pcall(begin, conn, keep and key, head, method, recvheader, content)
	if not ok then
		conn:close()
		error(result, 0)
	end
	return result
end

function http.request(method, hostname, url, recvheader, header, content)
	return read_all(request(method, hostname, url, recvheader, header, content))
end

function http.request_stream_response(method, hostname, url, recvheader, header, content)
	return request(method, hostname, url, recvheader, header, content)
end

function http.request_stream_body(method, hostname, url, recvheader, header, content_length)
	local length <const> = math.tointeger(content_length)
	assert(length and length >= 0, "Invalid Content-Length")
	return request(method, hostname, url, recvheader, header, nil, length)
end

return http
