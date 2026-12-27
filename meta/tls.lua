---@meta bee.tls

---@class bee.tls
local tls = {}

---@class bee.tls.context
local context = {}

---@class bee.tls.session
local session = {}

---创建可在多个连接之间复用的 TLS 上下文。
---@return bee.tls.context
function tls.newctx() end

---从 PEM 文件加载服务端证书和私钥，证书文件以叶子证书开头，后接中间证书。
---Windows 上 Schannel 可能无法使用临时私钥创建服务端凭据。
---@param certfile string
---@param keyfile string
function context:set_cert(certfile, keyfile) end

---客户端应传入对端的域名或 IP 地址，服务端应先设置证书。
---@param mode "client"|"server"
---@param ctx bee.tls.context
---@param host? string
---@return bee.tls.session
function tls.newtls(mode, ctx, host) end

---推进握手。客户端首次调用时省略输入，返回值为需要发送给对端的密文。
---@param input? string
---@return string?
function session:handshake(input) end

---@return boolean
function session:finished() end

---解密收到的字节，记录尚不完整时返回空串。可用空串读取握手后剩余的数据。
---@param input string
---@return string? plaintext 需要发送致命告警时返回 nil。
---@return string? output 读取产生的 TLS 记录，发送后用空串继续读取。失败时为错误信息。
---@return boolean|string|nil eof 收到 close_notify 时为 true，失败时为待发送的告警。
function session:read(input) end

---@param data string
---@return string
function session:write(data) end

---释放会话，可重复调用。会话也支持 <close>。
function session:close() end

return tls
