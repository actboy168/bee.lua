#include "bee_newstate.h"

// Use the same allocator and Lua 5.5 seed as bootstrap and service VMs.
#define luaL_newstate() bee_lua_newstate()

#if defined(_WIN32)
#    define main(a, b) utf8_main(a, b)
#    include "lua.c"
#    undef main
#else
#    include "lua.c"
#endif
