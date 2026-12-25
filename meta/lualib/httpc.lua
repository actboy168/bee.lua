---@meta httpc

---bee.task 服务内的 HTTP/1.1 客户端。
---@class httpc
local httpc = {}

---@alias httpc.headers table<string, string|string[]>

---响应头写入 recvheader，字段名为小写。
---@param method string
---@param hostname string 例如 example.com、http://localhost:8080 或 https://example.com
---@param url string 请求路径及查询参数
---@param recvheader? httpc.headers
---@param header? table<string, string>
---@param content? string
---@return integer status
---@return string body
function httpc.request(method, hostname, url, recvheader, header, content) end

---@class httpc.response: socket.stream
---@field status integer
---@field header httpc.headers
---@field connected? boolean
---@overload fun():string?, httpc.response
local response = {}

---流式读取响应体。读完后自动归还可复用的连接，提前结束时用 <close> 关闭。
---@param method string
---@param hostname string
---@param url string
---@param recvheader? httpc.headers
---@param header? table<string, string>
---@param content? string
---@return httpc.response
function httpc.request_stream_response(method, hostname, url, recvheader, header, content) end

---读取一行，移除结尾的 LF 或 CRLF。最后一行可以没有换行符。
---@return string?
function response:readline() end

---@return string?
---@return httpc.response
function response:padding() end

function response:close() end

---@class httpc.writer
local writer = {}

---流式发送指定长度的请求体。写完后调用 finish 获取响应。
---@param method string
---@param hostname string
---@param url string
---@param recvheader httpc.headers?
---@param header table<string, string>?
---@param content_length integer
---@return httpc.writer
function httpc.request_stream_body(method, hostname, url, recvheader, header, content_length) end

---@param data string
function writer:write(data) end

---@return integer status
---@return string body
function writer:finish() end

function writer:close() end

---关闭当前服务中空闲的 HTTP 连接。
function httpc.clear_pool() end

return httpc
