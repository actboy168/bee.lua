#include <bee/time.h>

#if defined(_WIN32)
#    include <Windows.h>
#elif defined(__APPLE__)
#    include <mach/mach_time.h>
#    include <cstdlib>
#    include <time.h>
#else
#    include <time.h>
#endif

namespace bee::time {

#if defined(_WIN32)
    static constexpr int64_t kMSecPerSec          = 1000ll;
    static constexpr int64_t kNsPerSec            = 1'000'000'000ll;
    static constexpr int64_t kWindowsToUnixOffset = 11644473600000ll;

    // 在 main 之前完成初始化，之后只读，避免每次调用检查静态局部变量 guard。
    const int64_t kQpcFrequency = [] {
        LARGE_INTEGER li = {};
        if (QueryPerformanceFrequency(&li)) {
            return static_cast<int64_t>(li.QuadPart);
        }
        return 0ll;
    }();

    static uint64_t filetime_to_ns(const FILETIME &f) noexcept {
        const uint64_t t = (static_cast<uint64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime;
        return t * 100;
    }

    uint64_t wall_ms() noexcept {
        FILETIME f;
        GetSystemTimePreciseAsFileTime(&f);
        const int64_t t = ((static_cast<int64_t>(f.dwHighDateTime) << 32) | f.dwLowDateTime) / 10000ll;
        return static_cast<uint64_t>(t - kWindowsToUnixOffset);
    }

    template <int64_t Frequency>
    static uint64_t qpc_to_ms_impl(uint64_t now) noexcept {
        static_assert(Frequency > 0 && Frequency % kMSecPerSec == 0);
        constexpr uint64_t kTicksPerMSec = static_cast<uint64_t>(Frequency / kMSecPerSec);
        return now / kTicksPerMSec;
    }

    template <int64_t Frequency>
    static uint64_t qpc_to_ns_impl(uint64_t now) noexcept {
        constexpr uint64_t kFreq = static_cast<uint64_t>(Frequency);
        static_assert(kFreq > 0 && static_cast<uint64_t>(kNsPerSec) % kFreq == 0);
        return now * (static_cast<uint64_t>(kNsPerSec) / kFreq);
    }

    static uint64_t qpc_to_ms_generic(uint64_t now) noexcept {
        const uint64_t freq = static_cast<uint64_t>(kQpcFrequency);
        return (now / freq) * kMSecPerSec + (now % freq) * kMSecPerSec / freq;
    }

    static uint64_t qpc_to_ns_generic(uint64_t now) noexcept {
        const uint64_t freq = static_cast<uint64_t>(kQpcFrequency);
        return (now / freq) * kNsPerSec + (now % freq) * kNsPerSec / freq;
    }

    static uint64_t qpc_to_ms_fallback(uint64_t now) noexcept {
        LARGE_INTEGER li = {};
        if (!QueryPerformanceFrequency(&li) || li.QuadPart <= 0) {
            return 0;
        }
        const uint64_t freq = static_cast<uint64_t>(li.QuadPart);
        return (now / freq) * kMSecPerSec + (now % freq) * kMSecPerSec / freq;
    }

    static uint64_t qpc_to_ns_fallback(uint64_t now) noexcept {
        LARGE_INTEGER li = {};
        if (!QueryPerformanceFrequency(&li) || li.QuadPart <= 0) {
            return 0;
        }
        const uint64_t freq = static_cast<uint64_t>(li.QuadPart);
        return (now / freq) * kNsPerSec + (now % freq) * kNsPerSec / freq;
    }

    enum class QpcMode : uint8_t {
        Fallback,
        TenMHz,
        Generic,
    };

    static QpcMode kQpcMode = QpcMode::Fallback;

    [[maybe_unused]] static const bool kQpcInit = [] {
        constexpr int64_t kTenMHz = 10'000'000ll;
        if (kQpcFrequency == kTenMHz) {
            kQpcMode = QpcMode::TenMHz;
        } else if (kQpcFrequency > 0) {
            kQpcMode = QpcMode::Generic;
        }
        return true;
    }();

    uint64_t monotonic_ms() noexcept {
        LARGE_INTEGER li;
        QueryPerformanceCounter(&li);
        const uint64_t now = static_cast<uint64_t>(li.QuadPart);
        if (kQpcMode == QpcMode::TenMHz) {
            constexpr int64_t kTenMHz = 10'000'000ll;
            return qpc_to_ms_impl<kTenMHz>(now);
        }
        if (kQpcMode == QpcMode::Generic) {
            return qpc_to_ms_generic(now);
        }
        return qpc_to_ms_fallback(now);
    }

    uint64_t monotonic_ns() noexcept {
        LARGE_INTEGER li;
        QueryPerformanceCounter(&li);
        const uint64_t now = static_cast<uint64_t>(li.QuadPart);
        if (kQpcMode == QpcMode::TenMHz) {
            constexpr int64_t kTenMHz = 10'000'000ll;
            return qpc_to_ns_impl<kTenMHz>(now);
        }
        if (kQpcMode == QpcMode::Generic) {
            return qpc_to_ns_generic(now);
        }
        return qpc_to_ns_fallback(now);
    }

    uint64_t thread_ns() noexcept {
        FILETIME created, exited, kernel, user;
        if (0 == GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) {
            return 0;
        }
        return filetime_to_ns(kernel) + filetime_to_ns(user);
    }
#elif defined(__APPLE__)
    static constexpr int64_t kMSecPerSec = 1000ll;
    static constexpr int64_t kNsPerMSec  = 1'000'000ll;

    const mach_timebase_info_data_t kMachTimebase = [] {
        mach_timebase_info_data_t tb;
        if (mach_timebase_info(&tb) != KERN_SUCCESS) {
            abort();
        }
        return tb;
    }();

    template <uint32_t Numer, uint32_t Denom>
    static uint64_t mach_to_ns_impl(uint64_t now) noexcept {
        if constexpr (Numer == Denom) {
            return now;
        } else {
            return (now / Denom) * Numer + (now % Denom) * Numer / Denom;
        }
    }

    template <uint32_t Numer, uint32_t Denom>
    static uint64_t mach_to_ms_impl(uint64_t now) noexcept {
        constexpr uint64_t kTicksPerMSec = (1'000'000ull * Denom) / Numer;
        static_assert((1'000'000ull * Denom) % Numer == 0);
        return now / kTicksPerMSec;
    }

    static uint64_t mach_to_ns_generic(uint64_t now) noexcept {
        const uint64_t numer = kMachTimebase.numer;
        const uint64_t denom = kMachTimebase.denom;
        return (now / denom) * numer + (now % denom) * numer / denom;
    }

    static uint64_t mach_to_ms_generic(uint64_t now) noexcept {
        return mach_to_ns_generic(now) / kNsPerMSec;
    }

    static uint64_t mach_to_ns_fallback(uint64_t now) noexcept {
        mach_timebase_info_data_t tb;
        if (mach_timebase_info(&tb) != KERN_SUCCESS || tb.denom == 0) {
            return 0;
        }
        const uint64_t numer = tb.numer;
        const uint64_t denom = tb.denom;
        return (now / denom) * numer + (now % denom) * numer / denom;
    }

    static uint64_t mach_to_ms_fallback(uint64_t now) noexcept {
        return mach_to_ns_fallback(now) / kNsPerMSec;
    }

    enum class MachMode : uint8_t {
        Fallback,
        Ratio125_3,
        Ratio1_1,
        Generic,
    };

    static MachMode kMachMode = MachMode::Fallback;

    [[maybe_unused]] static const bool kMachInit = [] {
        if (kMachTimebase.numer == 125 && kMachTimebase.denom == 3) {
            kMachMode = MachMode::Ratio125_3;
        } else if (kMachTimebase.numer == 1 && kMachTimebase.denom == 1) {
            kMachMode = MachMode::Ratio1_1;
        } else {
            kMachMode = MachMode::Generic;
        }
        return true;
    }();

    uint64_t wall_ms() noexcept {
        struct timespec ti;
        clock_gettime(CLOCK_REALTIME, &ti);
        return static_cast<uint64_t>(ti.tv_sec) * kMSecPerSec + ti.tv_nsec / kNsPerMSec;
    }

    uint64_t monotonic_ns() noexcept {
        const uint64_t now = mach_continuous_time();
        if (kMachMode == MachMode::Ratio125_3) {
            return mach_to_ns_impl<125, 3>(now);
        }
        if (kMachMode == MachMode::Ratio1_1) {
            return mach_to_ns_impl<1, 1>(now);
        }
        if (kMachMode == MachMode::Generic) {
            return mach_to_ns_generic(now);
        }
        return mach_to_ns_fallback(now);
    }

    uint64_t monotonic_ms() noexcept {
        const uint64_t now = mach_continuous_time();
        if (kMachMode == MachMode::Ratio125_3) {
            return mach_to_ms_impl<125, 3>(now);
        }
        if (kMachMode == MachMode::Ratio1_1) {
            return mach_to_ms_impl<1, 1>(now);
        }
        if (kMachMode == MachMode::Generic) {
            return mach_to_ms_generic(now);
        }
        return mach_to_ms_fallback(now);
    }

    uint64_t thread_ns() noexcept {
        struct timespec ti;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ti);
        return static_cast<uint64_t>(ti.tv_sec) * 1'000'000'000ull + ti.tv_nsec;
    }
#else
    static constexpr int64_t kMSecPerSec = 1000ll;
    static constexpr int64_t kNsPerMSec  = 1'000'000ll;

    uint64_t wall_ms() noexcept {
        struct timespec ti;
        clock_gettime(CLOCK_REALTIME, &ti);
        return static_cast<uint64_t>(ti.tv_sec) * kMSecPerSec + ti.tv_nsec / kNsPerMSec;
    }

    uint64_t monotonic_ms() noexcept {
        struct timespec ti;
        clock_gettime(CLOCK_MONOTONIC, &ti);
        return static_cast<uint64_t>(ti.tv_sec) * kMSecPerSec + ti.tv_nsec / kNsPerMSec;
    }

    uint64_t monotonic_ns() noexcept {
        struct timespec ti;
        clock_gettime(CLOCK_MONOTONIC, &ti);
        return static_cast<uint64_t>(ti.tv_sec) * 1'000'000'000ull + ti.tv_nsec;
    }

    uint64_t thread_ns() noexcept {
        struct timespec ti;
        clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ti);
        return static_cast<uint64_t>(ti.tv_sec) * 1'000'000'000ull + ti.tv_nsec;
    }
#endif

    uint64_t thread_ms() noexcept {
        return thread_ns() / 1'000'000;
    }

}  // namespace bee::time
