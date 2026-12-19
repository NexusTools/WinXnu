// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "kernel/darwin.h"
#include "kernel/kernel_ctx.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace winxnu::kernel {

// ulock operation flags (XNU bsd/sys/ulock.h)
inline constexpr std::uint32_t kUlockOpMask = 0x000000FFu;
inline constexpr std::uint32_t kUlockCompareAndWait = 1u;
inline constexpr std::uint32_t kUlockUnfairLock = 2u;
inline constexpr std::uint32_t kUlockCompareAndWaitShared = 3u;
inline constexpr std::uint32_t kUlockUnfairLock64Shared = 4u;
inline constexpr std::uint32_t kUlockCompareAndWait64 = 5u;
inline constexpr std::uint32_t kUlockCompareAndWait64Shared = 6u;

inline constexpr std::uint32_t kUlockWakeAll = 0x00000100u;
inline constexpr std::uint32_t kUlockWakeThread = 0x00000200u;
inline constexpr std::uint32_t kUlockWakeAllowNonOwner = 0x00000400u;
inline constexpr std::uint32_t kUlockNoErrno = 0x01000000u;

// workq_kernreturn options (XNU bsd/sys/workqueue.h)
inline constexpr int kWqOpsQueueNewThread = 0x01;
inline constexpr int kWqOpsQueueReqThreads = 0x02;
inline constexpr int kWqOpsQueueReqThreadWithPriority = 0x04;
inline constexpr int kWqOpsThreadReturn = 0x08;
inline constexpr int kWqOpsSetupWorkloopHeader = 0x80;

struct ThreadRecord {
    std::uint64_t tid = 0;
    std::uint64_t pthread_handle = 0;
    std::uint64_t start_pc = 0;
    std::uint64_t arg = 0;
    std::uint64_t stack_top = 0;
    std::uint64_t tpidrro_el0 = 0;
    void* win32_handle = nullptr;
    std::uint32_t win32_tid = 0;
    std::atomic<bool> exited{false};
};

using ThreadEntryHook = std::function<void(std::uint64_t tid, jit::Arm64CpuState& state)>;

class ThreadSubsystem {
public:
    explicit ThreadSubsystem(KernelContext* ctx = nullptr);
    ~ThreadSubsystem();

    ThreadSubsystem(const ThreadSubsystem&) = delete;
    ThreadSubsystem& operator=(const ThreadSubsystem&) = delete;

    void set_context(KernelContext* ctx) noexcept { ctx_ = ctx; }

    // Registers libpthread callbacks (XNU bsdthread_register).
    SysResult bsdthread_register(std::uint64_t threadstart,
                                 std::uint64_t wqthread,
                                 std::uint32_t flags,
                                 std::uint64_t stack_addr_hint,
                                 std::uint64_t targetconc_ptr,
                                 std::uint32_t dispatchqueue_offset);

    // Creates a new Win32 thread running Tier1Jit starting at `func` (or registered threadstart)
    // with a fresh Arm64CpuState and tpidrro_el0 = func_arg/pthread handle.
    SysResult bsdthread_create(std::uint64_t func,
                               std::uint64_t func_arg,
                               std::uint64_t stack,
                               std::uint64_t pthread,
                               std::uint32_t flags);

    // Terminates/joins cleanup for a guest thread.
    SysResult bsdthread_terminate(std::uint64_t stackaddr,
                                  std::uint64_t freesize,
                                  std::uint32_t port,
                                  std::uint32_t sem);

    // Returns the calling thread's unique 64-bit Darwin thread ID.
    SysResult thread_selfid() const noexcept;

    // Workqueue lifecycle stubs replaced with real queue tracking.
    SysResult workq_open();
    SysResult workq_kernreturn(int options, void* item, int affinity, int prio);

    // ulock_wait / ulock_wake backed by pal::ulock_* (or ShmFutex for *_SHARED).
    SysResult ulock_wait(std::uint32_t operation,
                         std::uint64_t addr,
                         std::uint64_t value,
                         std::uint32_t timeout_us);

    SysResult ulock_wake(std::uint32_t operation,
                         std::uint64_t addr,
                         std::uint64_t wake_value);

    // Waits for a spawned guest thread to finish (primarily for tests/cleanup).
    bool join_thread(std::uint64_t tid, std::uint32_t timeout_ms = 5000);

    // Optional observer invoked on the worker thread right after Tier1Jit finishes.
    void set_exit_hook(ThreadEntryHook hook);

    std::uint64_t registered_threadstart() const noexcept { return threadstart_; }
    std::uint64_t registered_wqthread() const noexcept { return wqthread_; }
    std::uint32_t dispatchqueue_offset() const noexcept { return dispatchqueue_offset_; }
    bool is_workq_open() const noexcept { return workq_open_.load(std::memory_order_acquire); }

private:
    KernelContext* ctx_ = nullptr;
    std::uint64_t threadstart_ = 0;
    std::uint64_t wqthread_ = 0;
    std::uint32_t bsdthread_flags_ = 0;
    std::uint64_t stack_addr_hint_ = 0;
    std::uint64_t targetconc_ptr_ = 0;
    std::uint32_t dispatchqueue_offset_ = 0;
    std::atomic<bool> workq_open_{false};
    std::atomic<std::uint64_t> next_tid_{1000};
    std::atomic<std::uint32_t> workq_requests_{0};

    mutable std::mutex mutex_;
    std::unordered_map<std::uint64_t, std::shared_ptr<ThreadRecord>> threads_;
    ThreadEntryHook exit_hook_;
};

} // namespace winxnu::kernel
