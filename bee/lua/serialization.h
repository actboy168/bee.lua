#pragma once

#include <cstddef>
#include <string_view>

struct lua_State;

namespace bee::serialization {
    // Native messages for trusted Lua states in this process. A packet can
    // contain raw pointers and light C functions.
    //
    // Pack stack slots (skip, top] without consuming them. The caller owns
    // the allocation, including the optional prefix reserved for a message
    // header. Pass it to unpack_owned once or discard it with std::free.
    void* pack(lua_State* L, int skip = 0, size_t prefix = 0);

    // For scheduler errors produced without a Lua state. May return nullptr.
    void* pack_string(std::string_view text, size_t prefix) noexcept;

    // Lua binding for a reusable copy of the packet.
    int packstring(lua_State* L);

    // Tail return from a Lua binding. Borrow the buffer, using SIZE_MAX only
    // for a trusted pointer from a provider that omitted the byte count.
    int unpack(lua_State* L, const void* data, size_t size);

    // Push the unpacked values and return their count. The original pack
    // allocation is consumed even on a Lua error.
    int unpack_owned(lua_State* L, void* packet, size_t prefix = 0);
}
