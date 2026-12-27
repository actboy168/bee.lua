---@meta socket

---bee.task 服务内的连接接口。
---@class socket
local socket = {}

---@alias socket.error_kind "resolve"|"connect"|"listen"|"accept"|"read"|"write"|"closed"|"tls"|"protocol"
---@class socket.error
---@field kind socket.error_kind
---@field message string
---@field code? integer 系统错误码，取决于操作系统

---@class socket.stream
local stream = {}

---返回一个带有读取方法的元表。readchunk 每次返回一块非空数据，结束时返回 nil。
---@param readchunk fun(self: socket.stream):string?, socket.error?
---@return socket.stream
function socket.stream(readchunk) end

---读取恰好 n 字节，省略 n 时返回一块数据。未读满时保留剩余数据。正常结束返回 nil，失败返回 nil 和错误。
---@param n? integer
---@return string?
---@return socket.error? error
function stream:read(n) end

---读取至多 n 字节，有数据即返回。
---@param n integer
---@return string?
---@return socket.error? error
function stream:readsome(n) end

---读至分隔符，返回值不含分隔符。
---@param sep? string 默认 "\r\n"
---@param limit? integer 最大行长度
---@return string?
---@return socket.error? error
function stream:readline(sep, limit) end

---@class socket.connection: socket.stream
local connection = {}

---@class socket.opening
local opening = {}

---提交连接请求，返回可关闭的对象。连接失败在 connect 时返回。
---@param protocol "tcp"|"tcp6"|"tls"
---@param host string
---@param port integer
---@return socket.opening
function socket.open(protocol, host, port) end

---等待 TCP 连接及可选的 TLS 握手。成功后原对象变为可读写的连接。
---@return socket.connection?
---@return socket.error? error
function opening:connect() end

---可在等待前或等待期间关闭，取消尚未完成的连接。
function opening:close() end

---等待连接完成并返回可读写的连接。
---@param protocol "tcp"|"tcp6"|"tls"
---@param host string
---@param port integer
---@return socket.connection?
---@return socket.error? error
function socket.connect(protocol, host, port) end

---@param data string
---@return boolean? success
---@return socket.error? error
function connection:write(data) end

function connection:close() end

---@class socket.listener
---@field port integer 实际绑定的端口
local listener = {}

---@param protocol "tcp"|"tcp6"
---@param host string
---@param port integer 传 0 由系统分配
---@return socket.listener?
---@return socket.error? error
function socket.listen(protocol, host, port) end

---@return socket.connection?
---@return socket.error? error
function listener:accept() end

function listener:close() end

return socket
