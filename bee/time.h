#pragma once

#include <cstdint>

namespace bee::time {

    uint64_t wall_ms() noexcept;
    uint64_t monotonic_ms() noexcept;
    uint64_t thread_ms() noexcept;

    uint64_t monotonic_ns() noexcept;
    uint64_t thread_ns() noexcept;

}  // namespace bee::time
