---@meta bee.task

---@class bee.task.entry
---@field name string 服务名称
---@field main_thread? boolean 让调用 task.run 的线程专门运行本服务。最多指定一个，需启用 use_main_thread
---@field unique? boolean 由 root 按名字创建或复用后台服务
---@field args? any[] 传给服务入口的参数，带 nil 时使用 table.pack(...)

---@class bee.task.config
---@field worker? integer 普通 worker 数量，0 或省略时按 CPU 数量选择
---@field use_main_thread? boolean 默认 true，未指定主线程服务时调用线程参与普通调度。设为 false 时调用线程等待结束
---@field service_source? string 自定义运行时的 Lua 源码或字节码，默认从宿主 package.path 查找 service.lua
---@field service_chunkname? string 运行时调试名称，默认为 @service.lua
---@field initfunc? string 在新服务中接收 (name, service_path) 并返回入口函数的 Lua 源码或字节码。调用前已设置 package.path
---@field lua_path? string 初始 package.path，默认运行时继承宿主的 package.path
---@field service_path? string 默认加载器按服务名查找文件的路径，默认为 service/?.lua
---@field bootstrap bee.task.entry[] root 按顺序启动的服务

---@class bee.task.session
---@field from? integer 请求方地址
---@field session? integer 请求的会话号，单向请求为 0

---宿主 VM 只提供 run。其余接口由服务运行时在每个服务 VM 中提供。
---@class bee.task
---@field id integer 当前服务地址
---@field name string 当前服务名称
---@field worker_count integer 普通 worker 数量，不含专门运行主线程服务的线程
local task = {}

---启动服务调度器并等待结束。仅在宿主 VM 中可用。
---@param config bee.task.config
---@return integer exitcode # 显式退出时返回首个请求的状态码，否则启动成功为 0，root 初始化失败为 1
---@return boolean? close # 仅显式退出时返回。宿主可传给 os.exit 的第二个参数
function task.run(config)
end

---按名称创建子服务，继承当前服务的加载器和搜索路径，等待初始化完成。
---@param name string
---@param ... any
---@return integer address
function task.spawn(name, ...)
end

---由 root 创建或复用唯一服务。
---@param name string
---@param ... any
---@return integer address
function task.uniqueservice(name, ...)
end

---等待唯一服务注册并返回其地址。
---@param name string
---@return integer address
function task.queryservice(name)
end

---@param address integer 超出无符号 32 位范围时返回 false
---@return boolean
function task.service_exists(address)
end

---追加 Lua 模块搜索目录，之后创建的子服务继承此设置。
---@param path string
function task.addlualib(path)
end

---追加服务搜索目录，之后创建的子服务继承此设置。
---@param path string
function task.addservice(path)
end

---请求当前服务退出。
function task.quit()
end

---默认服务运行时将 os.exit 绑定到此函数。请求结束本次 task.run，宿主进程继续运行。
---关闭发起请求的 task 协程。Lua 5.4 要求调用处可让出协程。
---其他挂起协程的待关闭变量不会逐个关闭，阻塞调用也不会被抢占。
---@param code? integer|boolean 默认成功，布尔值映射为平台的成功或失败状态
---@param close? boolean 交给宿主决定是否关闭宿主的 Lua 状态
function task.exit(code, close)
end

---向目标服务发送请求，等待并返回处理结果。
---@param address integer 无符号 32 位服务地址
---@param command string
---@param ... any
---@return any ...
function task.call(address, command, ...)
end

---发送单向请求。
---@param address integer 无符号 32 位服务地址
---@param command string
---@param ... any
function task.send(address, command, ...)
end

---在当前服务中安排独立任务，与 group:fork 按提交顺序开始执行。
---@param func function
---@param ... any
---@return thread # 仅对应本次任务，结束后不会复用
function task.fork(func, ...)
end

---同一组只允许一个等待者。组内任务不能等待自身所在的组。
---每个结果只能消费一次。等待期间可以继续添加任务。
---使用 local g <close> = task.async() 时，离开作用域撤销尚未投递的定时器并丢弃未消费的结果。
---已提交的 RPC 和本地任务继续执行。关闭后不能再提交或等待。
---@class bee.task.group
local group = {}

---异步调用服务。投递失败时直接抛出错误。
---@param address integer 无符号 32 位服务地址
---@param command string
---@param ... any
---@return integer request 任务标识
function group:call(address, command, ...)
end

---将本地任务加入组中，与 task.fork 按提交顺序开始执行。
---@param func function
---@param ... any
---@return integer request 任务标识
function group:fork(func, ...)
end

---定时器到期算作一次成功完成，没有返回值。
---@param ms integer 延迟毫秒数，0 表示在调度时投递
---@return integer request 定时器的任务标识
function group:timer(ms)
end

---按完成顺序取出一个结果。任务失败时返回任务标识、false 和错误对象。
---@return integer? request 全部任务已完成且结果已取完时返回 nil
---@return boolean? ok
---@return any ...
function group:select()
end

---指定任务时等待并返回其全部返回值，失败时抛出异常。
---不指定任务时等待全部完成，丢弃剩余结果，抛出尚未消费的第一个异常。
---@overload fun(self: bee.task.group)
---@param request integer 由本组的 call 或 fork 返回的任务标识
---@return any ...
function group:wait(request)
end

---@return bee.task.group
function task.async()
end

---挂起当前协程，返回 wakeup 传入的值。只有 nil 表示使用当前协程作为 token。
---@param token? any
---@return any ...
function task.wait(token)
end

---唤醒当前服务内等待该 token 的全部协程。
---@param token any
---@param ... any
---@return true? # 有等待者时返回 true
function task.wakeup(token, ...)
end

---让等待该 token 的全部协程在 wait 处抛出错误。
---@param token any
---@param err any
---@return true? # 有等待者时返回 true
function task.interrupt(token, err)
end

---@param ms integer 休眠毫秒数，0 表示让出一次调度
function task.sleep(ms)
end

---@param ms integer 延迟毫秒数
---@param func fun() 到期时无参数调用
function task.timeout(ms, func)
end

---@return integer seconds # Unix 秒级时间戳
---@return integer milliseconds # Unix 毫秒级时间戳
function task.now()
end

---用制表符分隔参数，末尾追加 `\n`。
---@param ... any
function task.log(...)
end

---原样写入日志队列，不追加换行。
---@param text string
function task.rawlog(text)
end

---注册请求处理函数，返回当前处理表。
---@param methods? table<string, function>
---@return table<string, function>?
function task.dispatch(methods)
end

---@return bee.task.session
function task.current_session()
end

---@param func? function 空闲时执行的回调，传 nil 取消
function task.idle_handler(func)
end

---登记邮箱通知事件，每个服务只能登记一次。
---@param event bee.async.event
function task.set_event(event)
end

---返回等待中的会话和协程堆栈。
---@return string
function task.traceback()
end

return task
