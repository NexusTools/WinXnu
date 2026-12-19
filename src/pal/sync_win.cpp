#include "pal/sync_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <utility>

namespace winxnu::pal {

Status ulock_wait(std::atomic<std::uint32_t>* addr,
                  std::uint32_t expected,
                  std::uint32_t timeout_ms) noexcept {
    if (addr == nullptr) {
        return Status::Error(ErrorCode::InvalidArgument, "ulock_wait addr must not be null");
    }
    std::uint32_t cmp = expected;
    const BOOL ok = WaitOnAddress(addr, &cmp, sizeof(std::uint32_t), timeout_ms);
    if (!ok) {
        const DWORD err = GetLastError();
        if (err == ERROR_TIMEOUT) {
            return Status::Error(ErrorCode::Timeout, "ulock_wait timed out", err);
        }
        return Status::Error(ErrorCode::OsError, "WaitOnAddress failed", err);
    }
    return Status::Ok();
}

void ulock_wake_one(std::atomic<std::uint32_t>* addr) noexcept {
    if (addr != nullptr) {
        WakeByAddressSingle(addr);
    }
}

void ulock_wake_all(std::atomic<std::uint32_t>* addr) noexcept {
    if (addr != nullptr) {
        WakeByAddressAll(addr);
    }
}

Status ulock_wait_shared(ShmArena& arena,
                         std::atomic<std::uint32_t>* addr,
                         std::uint32_t expected,
                         std::uint32_t timeout_ms) noexcept {
    return ShmFutex::wait(arena, addr, expected, timeout_ms);
}

std::uint32_t ulock_wake_one_shared(ShmArena& arena, std::atomic<std::uint32_t>* addr) noexcept {
    return ShmFutex::wake_one(arena, addr);
}

std::uint32_t ulock_wake_all_shared(ShmArena& arena, std::atomic<std::uint32_t>* addr) noexcept {
    return ShmFutex::wake_all(arena, addr);
}

HighResTimer::~HighResTimer() {
    close();
}

HighResTimer::HighResTimer(HighResTimer&& other) noexcept
    : handle_(std::exchange(other.handle_, nullptr)) {}

HighResTimer& HighResTimer::operator=(HighResTimer&& other) noexcept {
    if (this != &other) {
        close();
        handle_ = std::exchange(other.handle_, nullptr);
    }
    return *this;
}

Status HighResTimer::create() {
    close();
    HANDLE h = CreateWaitableTimerExW(
        nullptr,
        nullptr,
        CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
        TIMER_ALL_ACCESS);
    if (h == nullptr) {
        // Fall back to standard waitable timer on older builds if needed.
        h = CreateWaitableTimerExW(nullptr, nullptr, 0, TIMER_ALL_ACCESS);
    }
    if (h == nullptr) {
        return Status::Error(ErrorCode::OsError, "CreateWaitableTimerExW failed", GetLastError());
    }
    handle_ = h;
    return Status::Ok();
}

void HighResTimer::close() noexcept {
    if (handle_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
}

Status HighResTimer::arm_relative_ns(std::uint64_t duration_ns) noexcept {
    if (handle_ == nullptr) {
        return Status::Error(ErrorCode::InvalidArgument, "HighResTimer is not created");
    }
    // Convert nanoseconds to negative 100-ns relative intervals.
    const std::uint64_t intervals_100ns = (duration_ns + 99ULL) / 100ULL;
    LARGE_INTEGER due{};
    due.QuadPart = -static_cast<LONGLONG>(intervals_100ns);
    if (!SetWaitableTimerEx(static_cast<HANDLE>(handle_), &due, 0, nullptr, nullptr, nullptr, 0)) {
        return Status::Error(ErrorCode::OsError, "SetWaitableTimerEx failed", GetLastError());
    }
    return Status::Ok();
}

Status HighResTimer::wait(std::uint32_t timeout_ms) noexcept {
    if (handle_ == nullptr) {
        return Status::Error(ErrorCode::InvalidArgument, "HighResTimer is not created");
    }
    const DWORD res = WaitForSingleObject(static_cast<HANDLE>(handle_), timeout_ms);
    if (res == WAIT_TIMEOUT) {
        return Status::Error(ErrorCode::Timeout, "HighResTimer wait timed out");
    }
    if (res != WAIT_OBJECT_0) {
        return Status::Error(ErrorCode::OsError, "WaitForSingleObject on HighResTimer failed", GetLastError());
    }
    return Status::Ok();
}

Status HighResTimer::sleep_ns(std::uint64_t duration_ns) noexcept {
    Status st = arm_relative_ns(duration_ns);
    if (!st.ok()) {
        return st;
    }
    return wait(INFINITE);
}

} // namespace winxnu::pal
