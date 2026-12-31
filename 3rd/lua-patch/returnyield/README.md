# Lua 的异常展开与 coroutine.yield

```sh
luamake -notest
luamake test -v
```

`-lua_unwind` 默认使用 `throw`，包括开启 ASan 的构建。构建时需要 Git 应用 VM 补丁。可以与
`-lua 54`、`-lua 55`、`-optchain`、`-EXE lua` 组合使用。

| 取值 | 行为 |
| --- | --- |
| `throw` | 以 C++ 编译 Lua，启用异常展开和本目录的 yield 优化。 |
| `longjmp` | 以 C 编译，使用 Lua 默认的跳转机制。 |
| `fast` | 使用项目的快速 setjmp，仅支持未开启 ASan 的 MSVC 构建。 |

两种 C 模式都要求绑定层避免跨越需要析构的 C++ 对象。

## throw 从哪里来

[compile/common.lua](../../../compile/common.lua) 选择 [onelua_cpp.cpp](../onelua_cpp.cpp)
编译 Lua 核心，保留 C 链接。Lua [5.4](../../lua54/ldo.c) 和 [5.5](../../lua55/ldo.c)
的 `ldo.c` 已在定义 `__cplusplus` 且没有定义 `LUA_USE_LONGJMP` 时用
`throw` 和 `try/catch` 实现 `LUAI_THROW` 与 `LUAI_TRY`。
MSVC 还需要 `/EHsc-`，让编译器考虑异常穿过 `extern "C"` 调用时的清理。

只应用本目录的 `.patch` 文件不会切换编译语言。构建脚本会自动对构建目录下的 Lua 源码副本应用对应版本的补丁。
使用外部 Lua 宿主时，实际的异常机制由宿主加载的 Lua 核心决定。
经过的 C++ 模块都需要允许异常展开，不能让 Lua 的跳转异常越过 `noexcept` 边界或被中间的 `catch (...)` 吞掉。

## 何时直接返回

当 VM 能直接返回到 resume 或 unroll，指令是 `OP_CALL`，目标确实是内置的
`coroutine.yield`，当前允许挂起且未开启调试钩子时，VM 建立与普通 yield 一致的调用帧，
保存结果数量和状态，然后直接返回。恢复仍使用 Lua 原有的流程。

错误、直接调用 `lua_yieldk`、从 C/C++ 重新进入 VM 后的 yield、尾调用以及开启钩子时的调用继续使用 Lua 自身的处理流程。
在 `throw` 模式下，需要越过 C++ 栈帧时会展开栈，频繁抛错会增加开销。

`-EXE lua` 的解释器入口与 bootstrap 共用 `bee_lua_newstate`，因此 Lua 5.5 的表遍历使用相同的固定种子。
外部调用 `luaL_newstate` 的行为保持原样。
