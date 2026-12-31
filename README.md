# bee.lua

Lua runtime and toolset

[![test](https://github.com/actboy168/bee.lua/actions/workflows/test.yml/badge.svg)](https://github.com/actboy168/bee.lua/actions/workflows/test.yml)

## Build

* install [luamake](https://github.com/actboy168/luamake)
* Linux and BSD builds need OpenSSL-compatible headers and libraries (`libssl-dev` on Ubuntu). Windows uses Schannel and macOS uses SecureTransport.
*
  + `> luamake` (all in one)
  + `> luamake -EXE lua` (with `bee.dll`)
  + `> luamake -lua_unwind longjmp` (build the Lua core as C)

The default [Lua unwind mode](3rd/lua-patch/returnyield/README.md) is `throw`. It uses C++ exceptions and requires Git to apply the `coroutine.yield` optimization.

## Lua patch

| Feature                                           | Lua5.4 | Lua5.5 |
|---------------------------------------------------|--------|--------|
| Enable ansi escape code on windows                |   🟩  |   🟩  |
| String encoding on windows using utf8             |   🟩  |   🟩  |
| Remove randomness when traversing the table       |   🟩  |   🟨  |
| Fast setjmp on windows                            |   🟩  |   🟩  |
| Enable lua_assert in debug mode                   |   🟩  |   🟩  |
| Add error hook (for debugger)                     |   🟩  |   🟩  |
| Add resume/yield hook (for debugger)              |   🟩  |   🟩  |
| Disable tail calls in debug mode (for debugger)   |   🟩  |   🟩  |

* 🟩 Already supported.
* 🟥 Not implemented.
* 🟨 Unnecessary.

## 3rd Party Libraries

* [lua/lua](https://github.com/lua/lua) Lua.
* [fmtlib/fmt](https://github.com/fmtlib/fmt) Compatible with `std::format`(c++20) and `std::print`(c++23).
* [gulrak/filesystem](https://github.com/gulrak/filesystem) Compatible with `std::filesystem`(c++17).
* [actboy168/ltest](https://github.com/actboy168/ltest) Test framework.

## Documentation

After `luamake -notest`, run `luamake lua compile/lua_lifetime.lua` to [check Lua calls across C++ cleanup paths](compile/lua_lifetime/README.md).

Lua API: see [`meta/`](meta) (LuaLS annotations, authoritative for signatures) and [`test/`](test) (behavior contract).
Usage guide and conventions: see [`skills/SKILL.md`](skills/SKILL.md). AI coding agents should read it before working on `require "bee.*"` code in this repo.

