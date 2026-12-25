---@meta socket

---bee.task 服务内的连接接口。
---@class socket
local socket = {}

---@class socket.stream
local stream = {}

---返回一个带有读取方法的元表。readchunk 每次返回一块非空数据，结束时返回 nil。
---@param readchunk fun(self: socket.stream):string?
---@return socket.stream
function socket.stream(readchunk) end

---读取恰好 n 字节，省略 n 时返回一块数据。未读满时返回 nil 并保留剩余数据。
---@param n? integer
---@return string?
function stream:read(n) end

---读取至多 n 字节，有数据即返回。
---@param n integer
---@return string?
function stream:readsome(n) end

---读至分隔符，返回值不含分隔符。
---@param sep? string 默认 "\r\n"
---@param limit? integer 最大行长度
---@return string?
function stream:readline(sep, limit) end

---@class socket.connection: socket.stream
local connection = {}

---@param protocol "tcp"|"tcp6"|"tls"
---@param host string
---@param port integer
---@return socket.connection?
---@return string? error
function socket.connect(protocol, host, port) end

---@param data string
---@return boolean? success
---@return string? error
function connection:write(data) end

function connection:close() end

---@class socket.listener
---@field port integer 实际绑定的端口
local listener = {}

---@param protocol "tcp"|"tcp6"
---@param host string
---@param port integer 传 0 由系统分配
---@return socket.listener?
---@return string? error
function socket.listen(protocol, host, port) end

---@return socket.connection?
---@return string? error
function listener:accept() end

function listener:close() end

return socket
