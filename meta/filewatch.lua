---@meta bee.filewatch

---文件监控库
---@class bee.filewatch
local filewatch = {}

---文件监控器对象
---@class bee.filewatch.watch
local watch = {}

---添加监控路径
---@param path string 要监控的路径（会自动转换为绝对路径）
function watch:add(path)
end

---设置是否递归监控子目录
---@param enable boolean 是否启用递归监控
---@return boolean # 是否成功
function watch:set_recursive(enable)
end

---设置是否跟踪符号链接
---@param enable boolean 是否跟踪符号链接
---@return boolean # 是否成功（某些平台可能不支持）
function watch:set_follow_symlinks(enable)
end

---设置过滤器函数
---过滤器接收路径字符串，返回true表示接受该事件
---@param filter? fun(path: string): boolean 过滤函数，nil则清除过滤器
---@return boolean # 是否成功
function watch:set_filter(filter)
end

---检查并获取文件变更事件
---@return string|nil type # 事件类型："modify"（修改）或"rename"（重命名），无事件返回nil
---@return string|nil path # 发生变更的文件路径
function watch:select()
end

---创建文件监控器
---@return bee.filewatch.watch # 监控器对象
function filewatch.create()
end

---订阅一个目录树的变化。异步循环返回 OP_EVENT 和 token，省略 token 时返回订阅对象。
---每次收到通知后需调用 changes 才能收到下一次通知。关闭循环也会关闭订阅。
---@param loop bee.async.fd
---@param path string
---@param token? any
---@return bee.filewatch.subscription?
---@return string? error
function filewatch.watch(loop, path, token)
end

---@class bee.filewatch.batch
---@overload fun(): string?, string?

---@class bee.filewatch.subscription
local subscription = {}

---取出本次通知的记录并恢复监听。尚未收到通知时返回空迭代器。
---批次可跨越后续 wait，关闭订阅后仍可读。恢复监听失败会关闭订阅并抛出错误。
---发生溢出时返回 "rescan", ""，调用方应重新扫描订阅的目录树。
---@return bee.filewatch.batch # 可调用的迭代器，每次返回事件类型和路径
function subscription:changes()
end

---取消订阅，可重复调用，也可以使用 <close>。
function subscription:close()
end

return filewatch
