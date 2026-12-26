---@meta bee.serialization

---序列化库
---供同一进程内的线程和通道传递可信数据。消息可以包含原生地址。
---格式随版本变化，当前版本无法读取旧版序列化结果。请勿持久化或解包外部输入。
---@class bee.serialization
local serialization = {}

---将数据序列化并返回轻量用户数据指针
---支持 nil、boolean、number、string、table、lightuserdata 和无上值的 C 函数。
---保留共享引用、循环引用和表键。带 __pairs 的表按迭代结果传输，元表本身不会传输。
---表的嵌套深度上限为 256，已访问的引用不增加深度。
---@param ... any 要序列化的数据
---@return lightuserdata # 拥有消息的指针，须且仅须交给 unpack 一次
function serialization.pack(...)
end

---将数据序列化为字符串
---支持的类型与pack相同
---@param ... any 要序列化的数据
---@return string # 可重复解包的字符串，由 Lua 管理生命周期
function serialization.packstring(...)
end

---反序列化数据，保留参数个数及末尾的 nil。
---直接传入 pack 的指针会转移所有权。字符串和完整 userdata 仅在调用期间借用。
---传入函数时会调用该函数借用缓冲区。返回值依次为指针或 userdata、字节数及可选的可关闭对象。
---解包结束或出错时会关闭该对象，缓冲区本身由提供者管理。
---@param data lightuserdata|string|userdata|function 序列化的数据
---@return any ... # 反序列化后的数据
function serialization.unpack(data)
end

---获取 userdata 的地址。调用者须保持原对象存活，该地址不能直接作为 pack 结果传给 unpack。
---@param ud userdata 用户数据
---@return lightuserdata # 轻量用户数据
function serialization.lightuserdata(ud)
end

return serialization
