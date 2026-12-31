// Keep C linkage for lua.hpp while compiling the VM as C++. Both versions
// of ldo.c then implement LUAI_THROW with throw and LUAI_TRY with catch.
#if defined(BEE_FAST_SETJMP) || defined(LUA_USE_LONGJMP)
#error C++ unwind mode requires Lua C++ exceptions.
#endif
#if defined(_WIN32)
#define _CRT_SECURE_NO_WARNINGS
#include <Windows.h>
#endif
extern "C" {
#if !defined(MAKE_LUAC)
struct lua_State;
// The returnyield patch uses this identity in lvm.c, before lcorolib.c.
static int luaB_yield(lua_State*);
#endif
#include "onelua.c"
}
