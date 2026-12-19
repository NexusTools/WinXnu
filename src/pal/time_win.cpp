#include "pal/time_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <intrin.h>

namespace winxnu::pal {
namespace {

constexpr std::uint64_t kNsPerSec = 1'000'000'000ULL;
constexpr std::uint64_t kTicks24MhzPerSec = 24'000'000ULL;
// 100-ns intervals between 1601-01-01 and 1970-01-01.
constexpr std::uint64_t kWindowsToUnixEpoch100ns = 116'444'736'000'000'000ULL;

struct MulShift {
    std::uint64_t mul = 0;
    unsigned char shift = 0;
};

struct TimeState {
    std::uint64_t qpc_freq = 0;
    std::uint64_t qpc_origin = 0;
    MulShift to_ns{};
    MulShift to_24mhz{};
};

// Computes multiplier = ceil((num * 2^shift) / den) with the largest shift
// (<= 63) such that the result fits in 64 bits.
MulShift compute_mul_shift(std::uint64_t num, std::uint64_t den) noexcept {
    MulShift ms{};
    if (den == 0) {
        return ms;
    }

    // Choose shift in [0, 63] so quotient fits in uint64_t.
    for (int s = 63; s >= 0; --s) {
        // Compute (num << s) as a 128-bit value (hi:lo).
        const std::uint64_t lo = (s == 0) ? num : (num << s);
        const std::uint64_t hi = (s == 0) ? 0ULL : (num >> (64 - s));
        if (hi >= den) {
            continue;
        }
        std::uint64_t rem = 0;
        const std::uint64_t q = _udiv128(hi, lo, den, &rem);
        // Round to nearest (half up) without overflowing uint64_t.
        if (rem >= (den / 2ULL) && q < ~0ULL) {
            ms.mul = q + 1ULL;
        } else {
            ms.mul = q;
        }
        ms.shift = static_cast<unsigned char>(s);
        return ms;
    }

    ms.mul = num / den;
    ms.shift = 0;
    return ms;
}

inline std::uint64_t apply_mul_shift(std::uint64_t value, const MulShift& ms) noexcept {
    std::uint64_t hi = 0;
    const std::uint64_t lo = _umul128(value, ms.mul, &hi);
    if (ms.shift == 0) {
        return lo;
    }
    return __shiftright128(lo, hi, ms.shift);
}

TimeState g_time_state{};
INIT_ONCE g_time_init = INIT_ONCE_STATIC_INIT;

BOOL CALLBACK init_time_state(PINIT_ONCE, PVOID, PVOID*) noexcept {
    LARGE_INTEGER freq{};
    QueryPerformanceFrequency(&freq);
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);

    g_time_state.qpc_freq = static_cast<std::uint64_t>(freq.QuadPart);
    g_time_state.qpc_origin = static_cast<std::uint64_t>(now.QuadPart);
    g_time_state.to_ns = compute_mul_shift(kNsPerSec, g_time_state.qpc_freq);
    g_time_state.to_24mhz = compute_mul_shift(kTicks24MhzPerSec, g_time_state.qpc_freq);
    return TRUE;
}

const TimeState& time_state() noexcept {
    InitOnceExecuteOnce(&g_time_init, init_time_state, nullptr, nullptr);
    return g_time_state;
}

inline std::uint64_t qpc_delta() noexcept {
    const TimeState& st = time_state();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const std::uint64_t cur = static_cast<std::uint64_t>(now.QuadPart);
    return (cur >= st.qpc_origin) ? (cur - st.qpc_origin) : 0ULL;
}

} // namespace

std::uint64_t qpc_frequency_hz() noexcept {
    return time_state().qpc_freq;
}

std::uint64_t mach_absolute_time_ns() noexcept {
    const TimeState& st = time_state();
    return apply_mul_shift(qpc_delta(), st.to_ns);
}

std::uint64_t mach_absolute_ticks_24mhz() noexcept {
    const TimeState& st = time_state();
    return apply_mul_shift(qpc_delta(), st.to_24mhz);
}

Timespec wall_clock_timespec() noexcept {
    FILETIME ft{};
    GetSystemTimePreciseAsFileTime(&ft);
    ULARGE_INTEGER ui{};
    ui.LowPart = ft.dwLowDateTime;
    ui.HighPart = ft.dwHighDateTime;

    Timespec ts{};
    if (ui.QuadPart >= kWindowsToUnixEpoch100ns) {
        const std::uint64_t unix_100ns = ui.QuadPart - kWindowsToUnixEpoch100ns;
        ts.tv_sec = static_cast<std::int64_t>(unix_100ns / 10'000'000ULL);
        ts.tv_nsec = static_cast<std::int64_t>((unix_100ns % 10'000'000ULL) * 100ULL);
    } else {
        const std::uint64_t diff = kWindowsToUnixEpoch100ns - ui.QuadPart;
        const std::uint64_t secs = (diff + 9'999'999ULL) / 10'000'000ULL;
        const std::uint64_t rem = secs * 10'000'000ULL - diff;
        ts.tv_sec = -static_cast<std::int64_t>(secs);
        ts.tv_nsec = static_cast<std::int64_t>(rem * 100ULL);
    }
    return ts;
}

} // namespace winxnu::pal
