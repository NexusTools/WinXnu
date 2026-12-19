#pragma once

#include <cstdint>

namespace winxnu::pal {

struct Timespec {
    std::int64_t tv_sec = 0;
    std::int64_t tv_nsec = 0;
};

// Monotonic clock in nanoseconds derived from QueryPerformanceCounter
// using overflow-free 128-bit mul-shift scaling.
[[nodiscard]] std::uint64_t mach_absolute_time_ns() noexcept;

// Monotonic clock in Apple 24 MHz ticks derived from QueryPerformanceCounter
// using overflow-free 128-bit mul-shift scaling.
[[nodiscard]] std::uint64_t mach_absolute_ticks_24mhz() noexcept;

// Wall-clock time relative to Unix epoch (1970-01-01T00:00:00Z).
[[nodiscard]] Timespec wall_clock_timespec() noexcept;

// Helper exposed for unit testing: returns the host QPC frequency (Hz).
[[nodiscard]] std::uint64_t qpc_frequency_hz() noexcept;

} // namespace winxnu::pal
