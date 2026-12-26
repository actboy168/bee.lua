#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <type_traits>

namespace bee {
    template <typename T>
    struct hash {
        size_t operator()(const T& v) const noexcept(std::is_nothrow_invocable_v<std::hash<T>, const T&>) {
            if constexpr (std::is_integral_v<T> || std::is_enum_v<T>) {
                return mix(static_cast<uint64_t>(v));
            } else if constexpr (std::is_pointer_v<T>) {
                return mix(reinterpret_cast<uintptr_t>(v));
            } else {
                return std::hash<T> {}(v);
            }
        }

    private:
        static size_t mix(uint64_t x) noexcept {
            x ^= x >> 33U;
            x *= UINT64_C(0xff51afd7ed558ccd);
            x ^= x >> 33U;
            x *= UINT64_C(0xc4ceb9fe1a85ec53);
            x ^= x >> 33U;
            return static_cast<size_t>(x);
        }
    };
}
