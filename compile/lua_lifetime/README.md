# Lua 调用与 C++ 对象生命周期检查

在仓库根目录运行。检查脚本用 Lua 编写，依赖 `luamake` 和能生成 LLVM IR 的 `clang++`。

```sh
luamake -notest
luamake lua compile/lua_lifetime.lua
```

默认读取 `build/compile_commands.json` 和 [reviewed.csv](reviewed.csv)。
有新的待审项就返回 1，包括新增的间接调用。原始报告 `build/lua_lifetime/report.csv` 包含全部路径。
已审过的 Lua 调用链在终端标记为 `reviewed`。

- `--strict` 跳过默认审查记录，列出全部路径。只要有待审项就返回 1。正常展开的析构路径只作提示。
- `--baseline <file>` 指定另一份人工审查记录，支持原有七列格式和新版报告格式。不能使用本次输出文件。
- `--test` 用 Lua 5.4 和 5.5 头文件编译正反例，验证检查器。
- `--database <file>`、`--out <dir>`、`--clang <path>`、`--jobs <n>` 可分别指定编译数据库、输出目录、编译器和并发数。

## 哪些问题会随编译方式改变

`mode` 表示编译数据库中 Lua 核心的展开方式。`fast` 和 `longjmp` 都可能跳过 C++ 析构。
只有构建使用 `onelua_cpp.cpp` 且项目 C++ 编译命令支持异常展开时，才采用 `throw`。
MSVC 还会检查 `/EHsc-` 等选项。缺少 Lua 核心、同时出现不同核心或异常选项不匹配时，按 `unknown` 保守处理。
如果把模块交给外部 Lua 加载，运行时行为取决于外部宿主。请核对宿主构建，或用 `--strict` 审查所有路径。

| `assessment` | 含义 | 默认处理 |
| --- | --- | --- |
| `longjmp` | 非局部跳转可能跳过析构 | 审核 |
| `unwinds` | 在当前 `throw` 构建中，异常展开会执行识别到的析构 | 只记录，不计入待审 |
| `boundary` | 路径含 `noexcept` 或异常处理器，需确认异常能否传播，有无被吞掉或导致终止 | 审核 |
| `indirect` | 无法确定间接调用的目标 | 审核 |
| `unknown` | 无法确认清理动作或展开方式 | 审核 |

例如 `sendv` 参数校验报错时，`throw` 能析构栈上的数组对象。如果析构函数本身没有释放已经复制的管道句柄，
切换到 `throw` 仍会泄漏。异步读缓冲区还可能在调用正常返回后才被遗弃。检查器无法从异常清理路径
判定这些资源是否已释放。[原生测试](../../test/lua_lifetime.cpp) 分别验证失败重定向后的管道 EOF 和读缓冲区的释放次数。

## 如何判断一条告警

检查器按当前构建的宏和头文件路径重新编译 `bee/`、`binding/`、`bootstrap/` 下的 C++17 源文件。
它从 Clang 的 `invoke` 指令提取异常清理路径，沿直接调用关系查找能触发
错误、分配失败或 yield 的 Lua API。`cleanup` 中的析构函数表示跳转可能跳过对象清理，
`terminate` 表示异常可能越过 `noexcept` 边界。每对清理点和 Lua 调用点各保留一条最短路径。
`kind` 和 `possible` 记录触发条件。例如 `allocation` 表示 Lua 分配失败时可能报错。命中数不能直接换算成泄漏数。

以 `worker_loop → service::resume → lua_settop` 为例，`worker_loop` 声明了
`noexcept`。缩栈越过待关闭的栈槽时，`lua_settop` 可能执行会报错的 `__close`。
这里仅在 `lua_resume` 返回 `LUA_YIELD` 时用 `lua_pop(L, nresults)` 弹出实际传出的值。
项目的 yield 路径保留了挂起帧中的待关闭栈槽。即使传出同一个对象，传出的也是副本。
[test/task/service/native.lua](../../test/task/service/native.lua) 检查它在恢复后仍有效，并在离开作用域时恰好关闭一次。

其余记录是无法静态解析目标的间接调用，依赖下列人工核对的约束。

| 位置 | 核对的目标 |
| --- | --- |
| Windows 异步 I/O 和线程名 | AcceptEx、ConnectEx 和 SetThreadDescription |
| Windows 崩溃处理 | 已安装的异常处理函数、调试接口和栈帧访问回调 |
| Linux 异步 I/O 和文件监控 | 后端 stop、cancel 和 submit_poll |
| POSIX 子进程 | 动态加载的 posix_spawn 文件操作函数 |
| luabuf | lua_Alloc 释放内存，要求分配器不通过 Lua 报错或抛出异常 |

## 如何维护

先消除真实的跨栈资源所有权，例如在创建 C++ 对象前完成参数校验，或把资源交给有
`__gc` / `__close` 的 userdata。确认某项不可能触发相关跳转后，才把对应的 CSV 行加入审查记录并写下依据。
匹配会忽略行号移动，保留文件、函数、清理动作、风险类别、调用链和相同记录的数量。
不同平台生成的异常清理动作可能不同。使用新版报告作为审查记录时，`unwinds` 行不会放行 C 模式下的 `longjmp` 风险。

检查仅覆盖这次编译的代码。它不能证明手动管理的资源都已释放，也不能检测调用链相同但间接目标
或参数语义改变的情况。更换平台、修改回调或改动上述前提时，请用 `--strict` 重新核对并补充运行时测试。

```sh
luamake copy_script lua_lifetime_test -notest
luamake test -v
./build/bin/lua_lifetime_test
```
