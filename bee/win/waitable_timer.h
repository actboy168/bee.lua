#pragma once

#include <Windows.h>

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#    define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x2
#endif

namespace bee::win {
    inline HANDLE create_waitable_timer(bool* high_resolution = nullptr) noexcept {
        HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (high_resolution)
            *high_resolution = timer != nullptr;
        if (!timer)
            timer = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
        return timer;
    }

    inline bool arm_waitable_timer(HANDLE timer, int timeout_ms) noexcept {
        LARGE_INTEGER due;
        due.QuadPart = -static_cast<LONGLONG>(timeout_ms) * 10000;
        return SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE) != FALSE;
    }
}
