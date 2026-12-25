# bee.task

`bee.task` 是 Lua 的多线程服务运行时。每个服务有独立的 Lua VM 和邮箱，服务之间通过消息通信。

[设计思路](#设计思路) · [快速开始](#快速开始) · [启动配置](#启动配置) · [网络](#网络) · [服务模型](#服务模型) · [API](#api)

## 设计思路

`bee.task` 的目标是充分利用多核 CPU。当应用有足够多的独立任务时，增加 CPU 核心应当让应用在相同时间内完成更多工作。

`bee.task` 采用**集中调度、并行执行**的方式。全局调度器统一分配工作，工作线程（worker）各自执行服务。
这样，即使有数百个 worker，也能尽量把协调限制在调度器与单个 worker 之间，避免多个 worker 为了领取任务而争用同一资源。

服务是并行执行的单位。要让一批独立计算利用多个核心，可以把它们分给多个服务。
同一服务内，一个协程等待回复时，其他协程可以继续工作。这些协程无法同时在多个核心上执行。

## 快速开始

下面用两个服务实现一次 RPC。所有命令都在仓库根目录执行。

将处理函数表保存为 `service/echo.lua`。服务启动时接收前缀，每次收到 `echo` 请求时拼接消息并返回。

```lua
local task <const> = require "bee.task"
local prefix <const> = ...

return {
    echo = function(text)
        return prefix .. text
    end,
    quit = task.quit,
}
```

将调用脚本保存为 `service/main.lua`。

```lua
local task <const> = require "bee.task"

local addr <const> = task.spawn("echo", "echo: ")
print(task.call(addr, "echo", "hello"))  -- echo: hello
task.call(addr, "quit")
```

将宿主保存为 `host.lua`。

```lua
local task <const> = require "bee.task"
package.path = "lualib/?.lua;" .. package.path
local code <const> = task.run {
    bootstrap = {
        { name = "main" },
    },
}
os.exit(code, true)
```

```bash
luamake -notest
build/bin/bootstrap host.lua
```

`spawn` 等待 `echo.lua` 初始化完成，`call` 等待对应的处理函数返回。
`echo` 是前台服务。去掉最后的 `quit` 请求，即使脚本执行完毕，程序仍会继续等待新消息。

## 启动配置

同一句 `require "bee.task"` 在宿主和服务中提供不同的接口。
宿主只提供 `task.run(config)`，服务使用下文的 [API](#api)。

默认只需指定 `bootstrap`。部署时请确保宿主能通过 `package.path` 找到默认运行时 [service.lua](../lualib/service.lua)。

### 配置字段

| 字段 | 用法 |
|---|---|
| `worker` | worker 总数。省略或填 `0` 时取 `require("bee.platform").cpu_count - 1`，至少 1 个。上限 256，实际值写回 `config.worker` |
| `use_main_thread` | 默认为 `true`，调用 `task.run` 的线程担任其中一个 worker。设为 `false` 时，所有 worker 都在新线程上运行，调用线程仍等待运行结束 |
| `service_source` | 自定义运行时的 Lua 源码或字节码。提供后跳过默认运行时查找 |
| `service_chunkname` | 运行时的调试名称，默认 `@service.lua` |
| `service_path` | 按服务名查找入口的路径模板，默认 `service/?.lua` |
| `lua_path` | root 的 `package.path`，使用默认运行时时继承宿主的值 |
| `initfunc` | 默认继承创建者的 `package.path` 并用 `loadfile` 加载入口。自定义代码接收文件路径和创建者的 `package.path`，返回入口函数 |
| `bootstrap` | root 按顺序启动的服务数组，等待每项初始化成功后再启动下一项 |

启动项用 `name` 指定服务，`args` 接受数组或 `table.pack(...)` 的结果。
`unique = true` 表示创建或复用后台唯一服务。

### 启动结果

| 结果 | 含义 |
|---|---|
| 返回 `0` | root 完成了启动清单，调度器正常结束 |
| 返回 `1` | root 初始化失败，例如启动项加载失败。默认运行时记录 `Root fatal:` 和堆栈 |
| 抛出 Lua 错误 | 配置无效、创建 root VM、加载运行时代码或创建线程失败 |

`task.run` 返回前会等待所有服务关闭，并等待日志写出，包括 `__gc` 产生的日志。返回后可以在同一宿主再次调用 `task.run`。

## 网络

将 `lualib/?.lua` 加入宿主的 `package.path`，并确保 root 的 `service_path` 能找到 [network.lua](../service/network.lua)。首次在服务内加载 [socket](../lualib/socket.lua) 或 [httpc](../lualib/httpc.lua) 时会自动启动唯一的 `network` 服务。

```lua
local httpc <const> = require "httpc"
local status <const>, body <const> = httpc.request("GET", "https://example.com", "/")
```

一个连接归一个业务服务使用，可以同时读和写，但同一方向一次只能有一个操作。用 `<close>` 管理连接、监听器和流式请求。HTTP 响应读完后，客户端可复用连接。

接口见 [socket](../meta/lualib/socket.lua)、[httpc](../meta/lualib/httpc.lua) 和 [bee.tls](../meta/tls.lua)。原生 [bee.socket](../meta/socket.lua) 和 [bee.async](../meta/async.lua) 也可独立使用。

## 服务模型

同一服务在同一时刻只由一个 worker 执行，但不能绑定到固定线程。不同服务的执行顺序没有保证。

### 服务地址与命名

服务内可以直接读取 `task.id`（地址）、`task.name`（完整名称）和 `task.worker_count`（实际 worker 数）。
内置的 root 地址为 `1`，宿主使用地址 `0`。root 在启动第一项前就能处理唯一服务的创建和查询。

| 调用 | 已有同名服务 | 没有可用实例 |
|---|---|---|
| `task.spawn(name, ...)` | 创建独立实例 | 创建独立实例 |
| `task.uniqueservice(name, ...)` | 返回已登记的存活地址，忽略新参数 | 请求 root 创建并登记 |
| `task.queryservice(name)` | 返回已登记的存活地址 | 等待下一次创建，可能一直等下去 |

普通服务不登记到 root。唯一服务由 root 用自己的搜索路径创建。
并发创建同名唯一服务时，只执行一次初始化，采用最先发起创建的请求参数。
初始化失败或登记时实例已退出，所有等待者都会收到错误，后续请求可以重试。

### 前台与后台

**启动清单执行完毕且所有前台服务都已退出后，应用就可以结束。**
后台服务不会延长应用的运行时间。

| 服务来源 | 属性 |
|---|---|
| root、由 root 创建的唯一服务 | 后台 |
| 启动清单中的普通服务 | 前台 |
| `task.spawn` 创建的子服务 | 继承实际创建者的属性，创建者退出后保持不变 |

例如，快速开始中的脚本直接创建了前台的 `echo`。若通过 RPC 让一个唯一服务创建 `echo`，
它就会继承后台属性。空清单或只有唯一服务的清单，在启动成功后即可结束。

### 创建与退出

服务主程序用 `...` 接收创建参数，初始化期间可以挂起或调用其他服务。
入口返回的表会自动注册为处理表。没有返回处理表、也没有调用 `task.dispatch` 注册处理器时，服务会请求退出。

`task.quit()` 请求当前服务退出，调用后当前协程仍能继续执行。
`init` 和 `quit` 都是普通命令名，只有显式注册后才能远程调用。运行时不会自动执行 `quit` 处理函数。

服务退出后不再接收消息，未处理的消息和定时器会被丢弃。仍在等待该服务回复的调用方会收到退出错误。
调用方收到回复或退出错误时，目标的 `__gc` 可能还没执行完。同名唯一服务也可能已经开始重建。
避免在 `__gc` 中同步等待其他服务，以免占用它们需要的 worker。

应用结束时，后台初始化、定时器和单向消息都可能来不及完成。
必须完成的工作应在最后一个前台服务退出前用 `task.call` 等待结果。

## API

完整签名和类型见 [meta/task.lua](../meta/task.lua)。本节示例均在服务内运行，假设已加载 `local task = require "bee.task"`。

[服务管理](#服务管理) · [消息通信](#消息通信) · [异步任务组](#异步任务组) · [定时器](#定时器) · [协程与同步](#协程与同步) · [日志](#日志) · [I/O 集成](#io-集成)

### 服务管理

`task.spawn` 和 `task.uniqueservice` 等待初始化成功后返回地址，失败时抛出错误。
`task.queryservice` 只等待已登记或将要登记的唯一服务。选择规则见[服务地址与命名](#服务地址与命名)。

- `task.service_exists(address)` 直接检查地址是否存活。它不等待初始化完成，也不能保证下一次投递成功。
- `task.dispatch(methods)` 将表中所有函数注册为命令，重复注册同名函数会报错。无参数调用返回当前处理表。
- `task.addservice(dir)` 向当前服务的 `service_path` 追加 `dir/?.lua`。
- `task.addlualib(dir)` 向当前 VM 的 `package.path` 追加 `dir/?.lua`。
- `task.quit()` 请求当前服务[退出](#创建与退出)。

子服务继承创建时的 `service_path`、`package.path` 和 `initfunc`。之后修改路径不会影响已有服务或 root。
服务不会自行读取 `LUA_PATH`、`LUA_CPATH` 及其带版本后缀的环境变量。

### 消息通信

`cmd` 对应目标处理表中的函数名。三种调用都接收 `address, cmd, ...`。

| 调用 | 何时返回 | 目标不存在或已退出 | 处理函数出错 |
|---|---|---|---|
| `task.call` | 收到回复，返回全部结果 | 投递时抛出 `dead` | 调用方收到跨服务错误堆栈 |
| `task.send` | 完成投递尝试，无返回值 | 静默返回 | 目标服务记录错误 |
| `group:call` | 投递成功，无返回值 | 投递时抛出 `dead` | `group:wait()` 抛出错误 |

三者遇到[容量不足](#消息容量与流控)都会抛出 `busy`，参数或序列化错误也会直接抛出。
地址超出无符号 32 位范围时，`task.service_exists` 返回 `false`，投递接口会报错。
`pcall(task.send, ...)` 成功也无法确认消息已入队。

`task.call` 只挂起当前协程，同一服务仍可处理其他请求。处理函数返回后自动回复。
返回值个数会保留，包括末尾的 `nil`。直接结束返回零个值，`return nil` 返回一个值。

#### 可传递的值

启动配置、请求参数和返回值遵循相同的类型限制。

- 支持 `nil`、布尔值、整数、浮点数、字符串和表。表按内容传递，同一条消息中的重复引用和循环引用会保留。
- `lightuserdata` 和没有上值的 C 函数按指针传递。应用需保证指针在接收方使用时仍然有效。
- Lua 函数、带上值的 C 函数、完整 userdata 和协程不能传递。表的键和值也遵守这些规则。

#### 消息容量与流控

每个服务的发送和接收额度相互独立，各为 **4096 条**。额度按条数计算，应用仍需控制消息大小。

- 发送额度限制积压的请求总数。无论发往多少个目标，所有请求共用这份额度。
- 接收额度包括未取出的消息、等待中的 RPC 回复和定时器。向自己发起 RPC 会占用两条接收额度。

发起 RPC 时，目标需要有额度接收请求，调用方也需要有额度接收回复。
即使目标用尽了发送额度，也能为已接受的 RPC 返回结果或错误。

`task.spawn` 的初始化请求也受额度限制。额度不足时，消息投递抛出 `busy`，定时器注册抛出 `Timer busy`。

#### 会话与诊断

`task.current_session()` 返回 `{ from = 请求方地址, session = 会话号 }`。初始化时 `from` 是创建者地址。
单向消息的会话号为 `0`。会话号由各服务独立分配，可能跳号或复用，不能用作全局唯一标识。

`task.traceback()` 返回当前服务等待回复和定时器的会话列表。
`call`、`sleep` 显示协程堆栈，尚未完成的组内 RPC 和定时回调分别显示 `pending async call` 和 `pending timeout`。
需要远程查询时，可以注册 `task.dispatch { traceback = task.traceback }`。

### 异步任务组

`local group = task.async()` 创建一个可复用的任务组。

- `group:call(address, cmd, ...)` 提交 RPC。投递失败时当场抛错，之前已接受的调用继续执行。
- `group:fork(func, ...)` 将本地任务加入组中，与 `task.fork` 按提交顺序开始执行。任务可以挂起，调用方拿不到协程对象。
- `group:wait()` 等待全部任务结束，再抛出最先观察到的异常。一次只允许一个协程等待。组内的本地任务或发给本服务的组内 RPC 直接等待自己的组时会立即报错。

任务组丢弃成功返回值，包括 `nil, err` 这样的业务结果。需要收集结果时，用 `group:fork` 包装 `task.call`。
下面的脚本可替换快速开始的 `service/main.lua`，按输入顺序打印结果。

```lua
local task <const> = require "bee.task"
local addresses <const> = { task.spawn("echo", "A: "), task.spawn("echo", "B: ") }
local group <const> = task.async()
local results <const> = {}

local function query(i, addr)
    results[i] = table.pack(pcall(task.call, addr, "echo", "hello"))
end
for i, addr in ipairs(addresses) do
    group:fork(query, i, addr)
end
group:wait()

for i, result in ipairs(results) do
    if result[1] then
        print(i, table.unpack(result, 2, result.n))
    else
        print(i, "调用失败", result[2])
    end
end

for _, addr in ipairs(addresses) do
    group:call(addr, "quit")
end
group:wait()
```

任务内用 `pcall` 捕获的异常不会再由 `wait` 抛出。
`wait` 返回或抛出异常后均可复用该组。若提交阶段抛错，仍可在捕获后等待已提交的任务。

### 定时器

延时单位为毫秒，取值范围是 `0` 到 `2147483647`。定时器使用单调时钟。
同一服务中截止时间相同的定时器按登记顺序触发。长任务和已积压的消息都可能推迟实际执行。
登记定时器会占用[接收额度](#消息容量与流控)。

| 调用 | 一般行为 | 延时为零时 |
|---|---|---|
| `task.sleep(ms)` | 挂起当前协程，等待指定时间后恢复 | 整个服务让出一次执行权，先处理已到达的消息，再恢复当前协程 |
| `task.timeout(ms, func)` | 登记回调后立即返回，到期时调用 `func()` | 登记一个已到期的定时器，当前协程继续执行 |

`func` 必须是函数。类型错误会在登记时抛出。

下面的例子中，服务对自己的 `mark` 请求会先于零延时回调执行。

```lua
task.dispatch {
    mark = function() print("先处理消息") end,
}
task.timeout(0, function()
    print("再执行回调")
    task.quit()
end)
task.send(task.id, "mark")
```

`task.now()` 返回 Unix 秒时间戳和毫秒时间戳。启动后调整系统时钟不会影响这两个返回值。

### 协程与同步

`task.fork(func, ...)` 在当前服务中创建独立任务，返回的协程对象只对应这一次任务。
`group:wait()` 不会等待这些独立任务。

在同一服务内，`task.fork` 和 `group:fork` 提交的任务与 `task.wakeup`、`task.interrupt` 唤醒的协程按入队顺序开始或恢复执行。
当前协程挂起或返回后，下一个任务才有机会运行。任务挂起后，排在后面的任务可能先完成。

同一服务内的协程可以用 token 等待和广播。通常用一张新表作为独立的 token。

```lua
local ready <const> = {}
task.fork(function()
    task.sleep(10)
    task.wakeup(ready, "done", nil)
end)
local state, err = task.wait(ready)
assert(state == "done" and err == nil)
```

- `task.wait(token)` 挂起当前协程，返回唤醒时传入的全部值。省略 token 或传入 `nil` 时使用当前协程，可用 `task.fork` 返回的对象唤醒它。`false` 是独立的 token。
- `task.wakeup(token, ...)` 按登记顺序唤醒当前所有等待者。每个等待者收到相同的参数，传入的表由它们共享。
- `task.interrupt(token, err)` 让当前所有等待者在 `wait` 处抛错，各自追加堆栈。

唤醒或中断了等待者时返回 `true`，没有等待者时返回 `nil`。**通知不会保留**。
若数据可能先于等待者到达，应先检查数据是否就绪，再决定是否调用 `wait`。

服务内没有全局 `coroutine`，请使用上述接口挂起和恢复任务。
服务内禁止调用 `os.exit`，需要结束服务时使用 `task.quit`。

#### 模块加载

服务中的 `require` 允许加载器挂起。并发加载同一模块时，等待者共享本次结果。
执行加载的协程还会收到搜索器提供的第二个返回值。加载失败后可以重试。

加载器返回 `nil` 时保留它写入 `package.loaded` 的值，未写入时默认为 `true`。
缓存值为 `false` 时，下次调用会重新加载。

### 日志

`task.log(...)` 将参数逐个转成字符串，用制表符分隔，末尾追加 `\n`。服务内的 `print` 默认指向它。
`task.rawlog(text)` 原样提交一条记录，不追加换行。日志重定向到文件或管道时，所有平台都保留原始字节。

日志异步写入 stdout。同一服务内保持调用顺序，不同服务之间顺序不定。
一次调用提交的记录不会被其他日志拆开。宿主用 `io.write` 输出的内容若需先于日志显示，可在 `task.run` 前调用 `io.flush()`。

日志积压量没有固定上限。写出速度长期落后时，积压会增加内存占用，接收端停读也可能延迟 `task.run` 返回。
写入失败时会丢弃当前批次未写出的内容，后续日志仍会尝试写入。

### I/O 集成

`task.idle_handler(func)` 在本地任务处理完且没有收到消息时调用 `func(0, 0)`。
回调若总是立即返回会造成空转。无需轮询时用 `task.idle_handler(nil)` 取消。

等待 [bee.async](../meta/async.lua) 时，用 `task.set_event` 登记邮箱事件，让消息、定时器和停机通知能唤醒 I/O 等待。
下面的服务在收到 `quit` 请求后解除等待并退出。

```lua
local task <const> = require "bee.task"
local async <const> = require "bee.async"
local asfd <const> = assert(async.create(64))
local mailbox <const> = async.event()
assert(asfd:associate(mailbox, "mailbox"))
task.set_event(mailbox)

task.idle_handler(function()
    for op, token, status, data, err in asfd:wait() do
        if op ~= async.OP_EVENT or token ~= "mailbox" then
            -- 在这里分发其他 I/O 完成事件
        end
    end
end)

return {
    quit = function()
        task.idle_handler(nil)
        asfd:stop()
        task.quit()
    end,
}
```

**`asfd:wait()` 会占用一个 worker。** 如果所有 worker 都在阻塞等待，其他服务就无法执行。
使用无限等待时，要给调用方和调度器留下可用的 worker。只有一个 worker 时可改用有限超时。

每个服务只能登记一次邮箱事件。服务持有事件引用。`asfd:cancel(mailbox)` 只解除监听，
之后可在原实例或另一个实例上重新 `associate`，无需再次调用 `task.set_event`。

邮箱通知的完成项是 `async.OP_EVENT, token, async.SUCCESS, 0, 0`。
多次通知可以合并，每条消息仍会单独处理。主动调用 `mailbox:set()` 也能唤醒等待，但不会产生消息。
