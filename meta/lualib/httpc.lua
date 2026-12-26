---@meta httpc

---bee.task 服务内的 HTTP/1.1 客户端。复用空闲连接，请求失败时抛错，不自动重试。
---@class httpc
local httpc = {}

---@alias httpc.headers table<string, string|string[]>

---响应头字段名为小写。成功解析后，当前响应头会覆盖 recvheader 的原有内容。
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
---传入 recvheader 时，response.header 复用该表，读完响应体后可取得尾部字段。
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

---流式发送指定长度的请求体。写完后调用 response 或 finish，解析响应头后覆盖 recvheader。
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

---读到响应头后返回响应流。等待期间可调用 writer:close() 取消，返回后由响应流管理连接。
---@return httpc.response
function writer:response() end

---读取完整响应体。
---@return integer status
---@return string body
function writer:finish() end

function writer:close() end

---关闭当前服务中空闲的 HTTP 连接。服务退出前，在所有请求结束后调用。
function httpc.clear_pool() end

return httpc
