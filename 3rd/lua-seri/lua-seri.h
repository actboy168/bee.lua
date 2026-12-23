#pragma once

#include <stddef.h>

struct lua_State;

int seri_unpack(lua_State* L, void* buffer);
// Pack returns the allocation base, with sz excluding the reserved prefix.
// seri_unpackptr skips that prefix and frees the entire allocation.
int seri_unpackptr(lua_State* L, void* buffer, size_t prefix = 0);
void * seri_pack(lua_State* L, int from, int* sz, size_t prefix = 0);
void * seri_packstring(const char* str, int sz, size_t prefix = 0);
