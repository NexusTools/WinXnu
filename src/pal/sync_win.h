#pragma once

#include "common/status.h"
#include "pal/shm_win.h"

#include <atomic>
#include <cstdint>

namespace winxnu::pal {

// Intra-process ulock implemented over WaitOnAddress / WakeByAddress*.
[[nodiscard]] Status ulock_wait(std::atomic<std::uint32_t>* addr,
                                std::uint32_t expected,
                                std::uint32_t timeout_ms = 0xFFFFFFFFu) noexcept;

void ulock_wake_one(std::atomic<std::uint32_t>* addr) noexcept;
void ulock_wake_all(std::atomic<std::uint32_t>* addr) noexcept;

// Shared cross-process ulock routed to ShmFutex.
[[nodiscard]] Status ulock_wait_shared(ShmArena& arena,
                                       std::atomic<std::uint32_t>* addr,
                                       std::uint32_t expected,
                                       std::uint32_t timeout_ms = 0xFFFFFFFFu) noexcept;

std::uint32_t ulock_wake_one_shared(ShmArena& arena, std::atomic<std::uint32_t>* addr) noexcept;
std::uint32_t ulock_wake_all_shared(ShmArena& arena, std::atomic<std::uint32_t>* addr) noexcept;

// High-resolution waitable timer over CreateWaitableTimerExW(CREATE_WAITABLE_TIMER_HIGH_RESOLUTION).
class HighResTimer {
public:
    HighResTimer() noexcept = default;
    ~HighResTimer();

    HighResTimer(const HighResTimer&) = delete;
    HighResTimer& operator=(const HighResTimer&) = delete;
    HighResTimer(HighResTimer&& other) noexcept;
    HighResTimer& operator=(HighResTimer&& other) noexcept;

    [[nodiscard]] Status create();
    void close() noexcept;

    // Sleeps for the specified number of nanoseconds using the high-res timer.
    [[nodiscard]] Status sleep_ns(std::uint64_t duration_ns) noexcept;

    // Arms a relative timer for duration_ns nanoseconds.
    [[nodiscard]] Status arm_relative_ns(std::uint64_t duration_ns) noexcept;

    // Waits for the armed timer to fire, up to timeout_ms.
    [[nodiscard]] Status wait(std::uint32_t timeout_ms = 0xFFFFFFFFu) noexcept;

    [[nodiscard]] bool is_valid() const noexcept { return handle_ != nullptr; }
    [[nodiscard]] void* native_handle() const noexcept { return handle_; }

private:
    void* handle_ = nullptr;
};

} // namespace winxnu::pal
