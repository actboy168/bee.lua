// In-process Lua value transport. The original bee.lua serializer was
// derived from cloudwu/lua-serialize. This format is private to bee.lua.
#include <bee/lua/serialization.h>
#include <bee/utility/densemap.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <lua.hpp>
#include <new>
#include <type_traits>
#include <utility>

namespace bee::serialization {
    // [optional caller prefix][uint32_t header][values ...][NUL]
    // The high bit distinguishes this format from the old signed length.
    // The low 31 bits count just the values. The terminator is allocation
    // padding for Lua 5.5 external strings. All scalars use native byte order.
    static constexpr uint32_t format_bit = 1u << 31;
    static constexpr uint32_t max_size   = format_bit - 1;
    static constexpr size_t header_size  = sizeof(uint32_t);
    static constexpr int max_depth       = 256;

    enum tag : uint8_t {
        nil,
        boolean_false,
        boolean_true,
        uint8,
        uint16,
        int32,
        int64,
        number,
        pointer,
        cfunction,
        string16,
        string32,
        ref8,
        ref16,
        ref32,
        short_string  = 0x20,  // 0..31 bytes
        table         = 0x40,  // low 5 bits describe the array
        marked        = 0x20,  // table referenced later in this packet
        small_integer = 0x80,  // -16..111
    };

    // Smaller shapes hold the array length directly. Others are followed
    // by a uint32_t length. A vector shares one type across a numeric prefix
    // and falls back to tagged values for the rest of the array.
    enum shape : uint8_t {
        vector_u8 = 26,
        vector_i16,
        vector_i32,
        vector_i64,
        vector_f64,
        long_array,
    };

    template <typename T>
    static void store(char* dst, T value) {
        std::memcpy(dst, &value, sizeof(T));
    }

    static uint32_t string_size(uint32_t n) {
        if (n < 32)
            return n + 1;
        return n + (n <= UINT16_MAX ? 3 : 5);
    }

    static void write_string(char* dst, const char* data, uint32_t n) {
        if (n < 32) {
            *dst++ = static_cast<char>(short_string + n);
        } else if (n <= UINT16_MAX) {
            *dst++ = string16;
            store(dst, static_cast<uint16_t>(n));
            dst += sizeof(uint16_t);
        } else {
            *dst++ = string32;
            store(dst, n);
            dst += sizeof(uint32_t);
        }
        if (n)
            std::memcpy(dst, data, n);
    }

#if LUA_VERSION_NUM >= 505
    // Lua accounts for the string header only. Bound the payload bytes
    // awaiting collection across all states, then fall back to a Lua copy.
    static constexpr size_t external_limit = 8u << 20;
    static std::atomic<size_t> external_bytes { 0 };

    static void* release_string(void* base, void*, size_t size, size_t) {
        std::free(base);
        external_bytes.fetch_sub(size - 1, std::memory_order_relaxed);
        return nullptr;
    }

    static bool push_external(lua_State* L, const char* data, size_t size, void*& owner) {
        if (size < 4096 || size > external_limit)
            return false;
        size_t live = external_bytes.load(std::memory_order_relaxed);
        while (live <= external_limit - size) {
            if (external_bytes.compare_exchange_weak(live, live + size, std::memory_order_relaxed)) {
                // Lua calls the deallocator even if creating the header fails.
                lua_pushexternalstring(L, data, size, release_string, std::exchange(owner, nullptr));
                if (lua_gc(L, LUA_GCISRUNNING))
                    lua_gc(L, LUA_GCSTEP, size);
                return true;
            }
        }
        return false;
    }
#endif

    using offset_map = densemap<const void*, uint32_t>;

    // Lua errors can bypass C++ destructors. One to-be-closed slot owns
    // both allocations. __gc also covers abandoned coroutines.
    struct allocation {
        void* base = nullptr;
        offset_map offsets;

        ~allocation() {
            std::free(base);
        }

        static int destroy(lua_State* L) {
            static_cast<allocation*>(lua_touserdata(L, 1))->~allocation();
            return 0;
        }

        static int release(lua_State* L) {
            auto* a = static_cast<allocation*>(lua_touserdata(L, 1));
            std::free(std::exchange(a->base, nullptr));
            a->offsets.clear();
            return 0;
        }
    };

    class writer {
    public:
        writer(lua_State* L, size_t prefix)
            : L(L)
            , top(lua_gettop(L))
            , prefix(prefix) {}

        void values(int skip) {
            for (int i = skip + 1; i <= top; ++i)
                value(i);
        }

        void* finish() {
            if (!base) {
                if (prefix > SIZE_MAX - header_size - size - 1)
                    luaL_error(L, "Message too large");
                base = std::malloc(prefix + header_size + size + 1);
                if (!base)
                    luaL_error(L, "Cannot allocate serialized data");
                auto* dst = static_cast<char*>(base) + prefix + header_size;
                std::memcpy(dst, data, size);
                data = dst;
            }
            seal();
            if (guard)
                guard->base = nullptr;
            if (slots)
                lua_settop(L, top);
            return base;
        }

        int push_string() {
            string_result = true;
            values(0);
            seal();
            const char* start = data - header_size;
#if LUA_VERSION_NUM >= 505
            if (guard && push_external(L, start, header_size + size, guard->base))
                return 1;
#endif
            lua_pushlstring(L, start, header_size + size);
            // The binding's return closes any remaining allocation.
            return 1;
        }

    private:
        lua_State* L;
        const int top;
        const size_t prefix;
        static constexpr uint32_t inline_size = 256;
        char local[header_size + inline_size + 1];
        char* data         = local + header_size;
        uint32_t size      = 0;
        uint32_t capacity  = inline_size;
        void* base         = nullptr;
        allocation* guard  = nullptr;
        bool string_result = false;
        int depth          = 0;

        // Keep even weak entries and temporary __pairs results alive.
        static constexpr int inline_refs = 8;
        offset_map::buffer<inline_refs> offsets;
        uint32_t hint = 16;
        bool slots    = false;

        void reserve_slots() {
            if (slots)
                return;
            assert(lua_gettop(L) == top);
            // Guard, overflow roots, and inline GC roots.
            static_assert(inline_refs + 2 + 4 <= LUA_MINSTACK);
            lua_settop(L, top + 2 + inline_refs);
            slots = true;
        }

        void protect() {
            reserve_slots();
            guard = new (lua_newuserdatauv(L, sizeof(allocation), 0)) allocation {};
            if (luaL_newmetatable(L, "bee.serialization.buffer")) {
                lua_pushcfunction(L, allocation::release);
                lua_setfield(L, -2, "__close");
                lua_pushcfunction(L, allocation::destroy);
                lua_setfield(L, -2, "__gc");
            }
            lua_setmetatable(L, -2);
            lua_replace(L, top + 1);
            lua_toclose(L, top + 1);
        }

        void grow(uint32_t n, bool last) {
            if (n > max_size - size)
                luaL_error(L, "Message too large");
            const uint32_t required = size + n;
            const uint32_t next     = last ? required : (std::min)(max_size, (std::max)(capacity * 2, required + 64));
            if (prefix > SIZE_MAX - header_size - next - 1)
                luaL_error(L, "Message too large");
            // A final top-level string can go straight to its recipient.
            const bool on_stack = !base;
            if (!guard && (!last || string_result))
                protect();
            void* p = std::realloc(base, prefix + header_size + next + 1);
            if (!p)
                luaL_error(L, "Cannot allocate serialized data");
            char* dst = static_cast<char*>(p) + prefix + header_size;
            if (on_stack)
                std::memcpy(dst, data, size);
            if (guard)
                guard->base = p;
            base     = p;
            data     = dst;
            capacity = next;
        }

        char* append(uint32_t n, bool last = false) {
            if (n > capacity - size)
                grow(n, last);
            char* dst = data + size;
            size += n;
            return dst;
        }

        void seal() {
            store(data - header_size, format_bit | size);
            data[size] = '\0';
        }

        void byte(uint8_t v) {
            *append(1) = static_cast<char>(v);
        }

        template <typename T>
        void scalar(uint8_t type, T v) {
            char* dst = append(1 + sizeof(T));
            *dst      = static_cast<char>(type);
            store(dst + 1, v);
        }

        void integer(lua_Integer v) {
            if (v >= -16 && v <= 111)
                byte(static_cast<uint8_t>(small_integer + v + 16));
            else if (static_cast<lua_Unsigned>(v) <= UINT8_MAX)
                scalar(uint8, static_cast<uint8_t>(v));
            else if (static_cast<lua_Unsigned>(v) <= UINT16_MAX)
                scalar(uint16, static_cast<uint16_t>(v));
            else if (v >= INT32_MIN && v <= INT32_MAX)
                scalar(int32, static_cast<int32_t>(v));
            else
                scalar(int64, static_cast<int64_t>(v));
        }

        void backref(uint32_t offset) {
            // Offsets survive realloc. Only aliased tables need a slot in
            // the decoder's map, including a table used as its own key.
            data[offset] |= marked;
            if (offset <= UINT8_MAX)
                scalar(ref8, static_cast<uint8_t>(offset));
            else if (offset <= UINT16_MAX)
                scalar(ref16, static_cast<uint16_t>(offset));
            else
                scalar(ref32, offset);
        }

        offset_map& overflow_offsets() {
            if (!guard)
                protect();
            if (!guard->offsets.reserve(hint))
                luaL_error(L, "Cannot allocate table references");
            lua_createtable(L, static_cast<int>(hint), 0);
            lua_replace(L, top + 2);
            return guard->offsets;
        }

        bool seen(int index) {
            auto [found, offset] = offsets.find_or_insert(lua_topointer(L, index), size, [this]() -> offset_map& {
                return overflow_offsets();
            });
            if (!offset)
                luaL_error(L, "Cannot allocate table references");
            if (found) {
                backref(*offset);
                return true;
            }
            const auto count = offsets.size();
            if (count <= inline_refs) {
                lua_copy(L, index, top + 2 + static_cast<int>(count));
            } else {
                lua_pushvalue(L, index);
                lua_rawseti(L, top + 2, count - inline_refs);
            }
            return false;
        }

        uint8_t array_shape(int index, uint32_t n) {
            if (n < vector_u8)
                return static_cast<uint8_t>(n);
            if (n < 32)
                return long_array;
            // Sample only raw slots. The penultimate value is a useful width
            // hint for sequences with a sentinel at the end.
            lua_rawgeti(L, index, 1);
            lua_rawgeti(L, index, 2);
            if (lua_type(L, -2) != LUA_TNUMBER || lua_type(L, -1) != LUA_TNUMBER || lua_isinteger(L, -2) != lua_isinteger(L, -1)) {
                lua_pop(L, 2);
                return long_array;
            }
            if (!lua_isinteger(L, -2)) {
                lua_pop(L, 2);
                return vector_f64;
            }
            const auto first = lua_tointeger(L, -2);
            lua_pop(L, 2);
            lua_rawgeti(L, index, n - 1);
            const auto last = lua_isinteger(L, -1) ? lua_tointeger(L, -1) : first;
            lua_pop(L, 1);
            const auto lo = (std::min)(first, last);
            const auto hi = (std::max)(first, last);
            if (lo >= 0 && hi <= UINT8_MAX)
                return vector_u8;
            if (lo >= INT16_MIN && hi <= INT16_MAX)
                return vector_i16;
            if (lo >= INT32_MIN && hi <= INT32_MAX)
                return vector_i32;
            return vector_i64;
        }

        bool array_key(uint32_t expected) {
            return lua_isinteger(L, -2) && lua_tointeger(L, -2) == expected;
        }

        template <typename T>
        uint32_t vector(int index, uint32_t n) {
            const int saved       = lua_gettop(L) - 1;
            const uint32_t offset = size;
            append(sizeof(uint32_t));
            uint32_t i = 0;
            // Bound speculative allocation for sparse or heterogeneous arrays.
            while (i < n) {
                const uint32_t chunk = (std::min)(n - i, 4096u);
                const uint32_t bytes = chunk * sizeof(T);
                if (bytes > capacity - size)
                    grow(bytes, false);
                char* dst          = data + size;
                const uint32_t end = i + chunk;
                for (; i < end; ++i) {
                    if (!lua_next(L, index) || !array_key(i + 1))
                        break;
                    T v;
                    if constexpr (std::is_floating_point_v<T>) {
                        if (lua_type(L, -1) != LUA_TNUMBER || lua_isinteger(L, -1))
                            break;
                        v = lua_tonumber(L, -1);
                    } else {
                        if (!lua_isinteger(L, -1))
                            break;
                        const auto x = lua_tointeger(L, -1);
                        v            = static_cast<T>(x);
                        if (v != x)
                            break;
                    }
                    store(dst, v);
                    dst += sizeof(T);
                    lua_pop(L, 1);
                }
                size = static_cast<uint32_t>(dst - data);
                if (i != end) {
                    // Resume ordinary iteration at the first unencoded value.
                    lua_settop(L, saved);
                    if (i)
                        lua_pushinteger(L, i);
                    else
                        lua_pushnil(L);
                    break;
                }
            }
            store(data + offset, i);
            return i;
        }

        // The initial hash count precedes the array so lua_createtable can
        // reserve both parts. Every full group of 255 pairs has a continuation.
        void pair(uint32_t& offset) {
            value(-2);
            value(-1);
            const auto count = static_cast<uint8_t>(data[offset]) + 1;
            data[offset]     = static_cast<char>(count);
            if (count == UINT8_MAX) {
                offset = size;
                byte(0);
            }
        }

        void entries(int index) {
            const auto len = lua_rawlen(L, index);
            if (len > max_size)
                luaL_error(L, "Array too long");
            const auto n = static_cast<uint32_t>(len);
            if (depth == 1 && n > 16)
                hint = std::min(n, 4096u) + 1;
            const uint8_t kind   = array_shape(index, n);
            const uint32_t start = size;
            if (kind < vector_u8)
                byte(table | kind);
            else
                scalar(table | kind, n);
            uint32_t pairs = size;
            byte(0);
            lua_pushnil(L);
            uint32_t i = 0;
            switch (kind) {
            case vector_u8:
                i = vector<uint8_t>(index, n);
                break;
            case vector_i16:
                i = vector<int16_t>(index, n);
                break;
            case vector_i32:
                i = vector<int32_t>(index, n);
                break;
            case vector_i64:
                i = vector<int64_t>(index, n);
                break;
            case vector_f64:
                i = vector<double>(index, n);
                break;
            }
            // lua_next usually visits 1..n in order. If it doesn't, finish
            // the dense prefix here and keep every remaining key explicitly.
            int more = lua_next(L, index);
            while (i < n && more) {
                if (!array_key(i + 1)) {
                    if (!lua_isinteger(L, -2))
                        break;
                    const auto next = lua_tointeger(L, -2);
                    if (next <= i || next > n || next > i + 16)
                        break;
                    const auto gap = static_cast<uint32_t>(next) - i - 1;
                    std::memset(append(gap), nil, gap);
                    i += gap;
                }
                value(-1);
                lua_pop(L, 1);
                ++i;
                more = lua_next(L, index);
            }
            if (i < n) {
                if (kind < vector_u8)
                    data[start] = static_cast<char>((data[start] & marked) | table | i);
                else
                    store(data + start + 1, i);
            }
            while (more) {
                pair(pairs);
                lua_pop(L, 1);
                more = lua_next(L, index);
            }
        }

        void metapairs(int index) {
            byte(table);
            uint32_t pairs = size;
            byte(0);
            const int iter = lua_gettop(L);
            lua_pushvalue(L, index);
            lua_call(L, 1, 3);  // iterator, state, control
            for (;;) {
                lua_pushvalue(L, iter);
                lua_pushvalue(L, iter + 1);
                lua_pushvalue(L, iter + 2);
                lua_call(L, 2, 2);
                if (lua_isnil(L, -2))
                    break;
                pair(pairs);
                lua_copy(L, -2, iter + 2);
                lua_pop(L, 2);
            }
            lua_settop(L, iter - 1);
        }

        void write_table(int index) {
            reserve_slots();
            if (seen(index))
                return;
            if (++depth > max_depth)
                luaL_error(L, "Table nesting too deep");
            luaL_checkstack(L, LUA_MINSTACK, nullptr);
            if (luaL_getmetafield(L, index, "__pairs") != LUA_TNIL)
                metapairs(index);
            else
                entries(index);
            --depth;
        }

        void value(int index) {
            const int type = lua_type(L, index);
            switch (type) {
            case LUA_TNIL:
                byte(nil);
                break;
            case LUA_TBOOLEAN:
                byte(lua_toboolean(L, index) ? boolean_true : boolean_false);
                break;
            case LUA_TNUMBER:
                if (lua_isinteger(L, index))
                    integer(lua_tointeger(L, index));
                else
                    scalar(number, lua_tonumber(L, index));
                break;
            case LUA_TSTRING: {
                size_t len;
                const char* str = lua_tolstring(L, index, &len);
                if (len > max_size)
                    luaL_error(L, "String too long");
                const auto n = static_cast<uint32_t>(len);
                write_string(append(string_size(n), index == top), str, n);
                break;
            }
            case LUA_TLIGHTUSERDATA:
                scalar(pointer, lua_touserdata(L, index));
                break;
            case LUA_TFUNCTION: {
                const lua_CFunction func = lua_tocfunction(L, index);
                if (!func || lua_getupvalue(L, index, 1))
                    luaL_error(L, "Only light C function can be serialized");
                scalar(cfunction, func);
                break;
            }
            case LUA_TTABLE:
                write_table(lua_absindex(L, index));
                break;
            default:
                luaL_error(L, "Unsupport type %s to serialize", lua_typename(L, type));
            }
        }
    };

    static_assert(std::is_trivially_destructible_v<writer>);

    class reader {
    public:
        reader(lua_State* L, const char* data, uint32_t size, void** owner)
            : L(L)
            , data(data)
            , size(size)
            , owner(owner)
            , refs(lua_gettop(L) + 1) {}

        int values() {
            lua_pushnil(L);  // create the reference map only on first use
            int n = 0;
            while (pos < size) {
                if ((n & 15) == 0)
                    luaL_checkstack(L, LUA_MINSTACK, nullptr);
                value();
                ++n;
            }
            return n;
        }

    private:
        lua_State* L;
        const char* data;
        const uint32_t size;
        [[maybe_unused]] void** owner;  // Lua 5.5 can adopt the allocation
        const int refs;
        uint32_t pos = 0;
        int depth    = 0;

        void invalid() {
            luaL_error(L, "Invalid serialized data at byte %d", static_cast<int>(pos));
        }

        const char* take(uint32_t n) {
            if (n > size - pos)
                invalid();
            const char* p = data + pos;
            pos += n;
            return p;
        }

        template <typename T>
        T read() {
            T v;
            std::memcpy(&v, take(sizeof(T)), sizeof(T));
            return v;
        }

        void string(uint32_t n) {
            const char* p = take(n);
#if LUA_VERSION_NUM >= 505
            // Only the last top-level string has a guaranteed trailing NUL.
            // Don't retain a large unrelated prefix with a small string.
            if (owner && pos == size && depth == 0 && pos - n <= 128 && push_external(L, p, n, *owner))
                return;
#endif
            lua_pushlstring(L, p, n);
        }

        template <typename T>
        void vector(uint32_t count) {
            if (count > (size - pos) / sizeof(T))
                invalid();
            const char* p = take(count * sizeof(T));
            for (uint32_t i = 0; i < count; ++i) {
                T v;
                std::memcpy(&v, p, sizeof(T));
                p += sizeof(T);
                if constexpr (std::is_floating_point_v<T>)
                    lua_pushnumber(L, v);
                else
                    lua_pushinteger(L, v);
                lua_rawseti(L, -2, i + 1);
            }
        }

        void read_table(uint8_t type) {
            const auto offset   = pos - 1;
            const auto kind     = type & 31;
            const uint32_t n    = kind < vector_u8 ? kind : read<uint32_t>();
            auto pairs          = read<uint8_t>();
            const uint32_t used = kind >= vector_u8 && kind < long_array ? read<uint32_t>() : 0;
            if (used > n || n > size - pos || pairs * 2u > size - pos - n)
                invalid();
            if (++depth > max_depth)
                luaL_error(L, "Table nesting too deep");
            luaL_checkstack(L, LUA_MINSTACK, nullptr);
            lua_createtable(L, static_cast<int>(n), pairs);
            if (type & marked) {
                // Publish before decoding either keys or values for cycles.
                if (lua_isnil(L, refs)) {
                    lua_newtable(L);
                    lua_replace(L, refs);
                }
                lua_pushvalue(L, -1);
                lua_rawseti(L, refs, offset);
            }
            switch (kind) {
            case vector_u8:
                vector<uint8_t>(used);
                break;
            case vector_i16:
                vector<int16_t>(used);
                break;
            case vector_i32:
                vector<int32_t>(used);
                break;
            case vector_i64:
                vector<int64_t>(used);
                break;
            case vector_f64:
                vector<double>(used);
                break;
            }
            for (uint32_t i = used; i < n; ++i) {
                value();
                lua_rawseti(L, -2, i + 1);
            }
            for (;;) {
                for (int i = 0; i < pairs; ++i) {
                    value();
                    value();
                    lua_rawset(L, -3);
                }
                if (pairs != UINT8_MAX)
                    break;
                pairs = read<uint8_t>();
            }
            --depth;
        }

        void reference(uint32_t offset) {
            if (lua_isnil(L, refs) || lua_rawgeti(L, refs, offset) != LUA_TTABLE)
                invalid();
        }

        void value() {
            const auto type = read<uint8_t>();
            if (type >= small_integer) {
                lua_pushinteger(L, type - small_integer - 16);
                return;
            }
            if (type >= table) {
                read_table(type);
                return;
            }
            if (type >= short_string) {
                string(type - short_string);
                return;
            }
            switch (type) {
            case nil:
                lua_pushnil(L);
                break;
            case boolean_false:
                lua_pushboolean(L, 0);
                break;
            case boolean_true:
                lua_pushboolean(L, 1);
                break;
            case uint8:
                lua_pushinteger(L, read<uint8_t>());
                break;
            case uint16:
                lua_pushinteger(L, read<uint16_t>());
                break;
            case int32:
                lua_pushinteger(L, read<int32_t>());
                break;
            case int64:
                lua_pushinteger(L, read<int64_t>());
                break;
            case number:
                lua_pushnumber(L, read<lua_Number>());
                break;
            case string16:
                string(read<uint16_t>());
                break;
            case string32:
                string(read<uint32_t>());
                break;
            case pointer:
                lua_pushlightuserdata(L, read<void*>());
                break;
            case cfunction: {
                const auto f = read<lua_CFunction>();
                if (!f)
                    invalid();
                lua_pushcfunction(L, f);
                break;
            }
            case ref8:
                reference(read<uint8_t>());
                break;
            case ref16:
                reference(read<uint16_t>());
                break;
            case ref32:
                reference(read<uint32_t>());
                break;
            default:
                invalid();
            }
        }
    };

    void* pack(lua_State* L, int skip, size_t prefix) {
        writer w(L, prefix);
        w.values(skip);
        return w.finish();
    }

    int packstring(lua_State* L) {
        writer w(L, 0);
        return w.push_string();
    }

    void* pack_string(std::string_view text, size_t prefix) noexcept {
        if (text.size() > max_size)
            return nullptr;
        const auto n    = static_cast<uint32_t>(text.size());
        const auto size = string_size(n);
        if (size > max_size || prefix > SIZE_MAX - header_size - size - 1)
            return nullptr;
        auto* base = static_cast<char*>(std::malloc(prefix + header_size + size + 1));
        if (!base)
            return nullptr;
        store(base + prefix, format_bit | size);
        write_string(base + prefix + header_size, text.data(), n);
        base[prefix + header_size + size] = '\0';
        return base;
    }

    static int decode(lua_State* L, const char* data, size_t size, void** owner) {
        if (!data || size < header_size)
            return luaL_error(L, "Invalid serialized data");
        uint32_t header;
        std::memcpy(&header, data, sizeof(header));
        if (!(header & format_bit))
            return luaL_error(L, "Unsupported serialization format");
        const auto len = header & max_size;
        if (size != SIZE_MAX && len != size - header_size)
            return luaL_error(L, "Invalid serialized size");
        reader r(L, data + header_size, len, owner);
        return r.values();
    }

    int unpack(lua_State* L, const void* data, size_t size) {
        return decode(L, static_cast<const char*>(data), size, nullptr);
    }

    struct packet {
        void* base;
        size_t prefix;
    };

    static int unpack_packet(lua_State* L) {
        auto* p = static_cast<packet*>(lua_touserdata(L, 1));
        return decode(L, static_cast<const char*>(p->base) + p->prefix, SIZE_MAX, &p->base);
    }

    int unpack_owned(lua_State* L, void* buffer, size_t prefix) {
        if (!buffer)
            return luaL_error(L, "Invalid serialized data");
        // A protected frame releases the original allocation on errors and
        // hides the decoder's scratch slot from callers such as thread.create.
        const int top = lua_gettop(L);
        packet p { buffer, prefix };
        lua_pushcfunction(L, unpack_packet);
        lua_pushlightuserdata(L, &p);
        const int status = lua_pcall(L, 1, LUA_MULTRET, 0);
        std::free(p.base);
        if (status != LUA_OK)
            return lua_error(L);
        return lua_gettop(L) - top;
    }
}  // namespace bee::serialization
