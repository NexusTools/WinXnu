// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/threads.h"

#include "jit/cpu_state.h"
#include "jit/tier1_jit.h"
#include "pal/sync_win.h"

#include <chrono>
#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace winxnu::kernel {

namespace {

struct ThreadLaunchParams {
    ThreadSubsystem* self = nullptr;
    jit::Tier1Jit* jit = nullptr;
    std::shared_ptr<ThreadRecord> rec;
    ThreadEntryHook exit_hook;
};

DWORD WINAPI guest_thread_entry(LPVOID param) {
    std::unique_ptr<ThreadLaunchParams> p(static_cast<ThreadLaunchParams*>(param));
    if (!p || !p->rec) {
        return 1;
    }

    jit::Arm64CpuState state{};
    state.pc = p->rec->start_pc;
    state.sp = p->rec->stack_top;
    state.x[0] = p->rec->pthread_handle;
    state.x[1] = p->rec->tid;
    state.x[2] = p->rec->start_pc;
    state.x[3] = p->rec->arg;
    state.tpidrro_el0 = p->rec->tpidrro_el0;
    state.tpidr_el0 = p->rec->pthread_handle;

    if (p->jit != nullptr && state.pc != 0) {
        (void)p->jit->run(state, 1000000);
    }

    if (p->exit_hook) {
        p->exit_hook(p->rec->tid, state);
    }

    p->rec->exited.store(true, std::memory_order_release);
    return 0;
}

} // namespace

ThreadSubsystem::ThreadSubsystem(KernelContext* ctx) : ctx_(ctx) {}

ThreadSubsystem::~ThreadSubsystem() {
    std::vector<HANDLE> handles;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& [tid, rec] : threads_) {
            (void)tid;
            if (rec && rec->win32_handle != nullptr) {
                handles.push_back(static_cast<HANDLE>(rec->win32_handle));
            }
        }
    }
    for (HANDLE h : handles) {
        ::WaitForSingleObject(h, 1000);
        ::CloseHandle(h);
    }
}

SysResult ThreadSubsystem::bsdthread_register(std::uint64_t threadstart,
                                              std::uint64_t wqthread,
                                              std::uint32_t flags,
                                              std::uint64_t stack_addr_hint,
                                              std::uint64_t targetconc_ptr,
                                              std::uint32_t dispatchqueue_offset) {
    threadstart_ = threadstart;
    wqthread_ = wqthread;
    bsdthread_flags_ = flags;
    stack_addr_hint_ = stack_addr_hint;
    targetconc_ptr_ = targetconc_ptr;
    dispatchqueue_offset_ = dispatchqueue_offset;
    return {0x40000001ULL, 0, 0}; // PTHREAD_FEATURE_DISPATCHFUNC | etc.
}

SysResult ThreadSubsystem::bsdthread_create(std::uint64_t func,
                                            std::uint64_t func_arg,
                                            std::uint64_t stack,
                                            std::uint64_t pthread,
                                            std::uint32_t flags) {
    (void)flags;
    const std::uint64_t entry = func != 0 ? func : threadstart_;
    if (entry == 0) {
        return {0, 0, darwin::EINVAL_};
    }

    auto rec = std::make_shared<ThreadRecord>();
    rec->tid = next_tid_.fetch_add(1, std::memory_order_relaxed);
    rec->pthread_handle = pthread != 0 ? pthread : rec->tid;
    rec->start_pc = entry;
    rec->arg = func_arg;
    rec->stack_top = stack;
    rec->tpidrro_el0 = rec->pthread_handle;

    auto launch = std::make_unique<ThreadLaunchParams>();
    launch->self = this;
    launch->jit = ctx_ != nullptr ? ctx_->jit : nullptr;
    launch->rec = rec;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        launch->exit_hook = exit_hook_;
        threads_[rec->tid] = rec;
    }

    DWORD win32_tid = 0;
    HANDLE h = ::CreateThread(nullptr, 0, &guest_thread_entry, launch.get(), 0, &win32_tid);
    if (h == nullptr) {
        const DWORD err = ::GetLastError();
        std::lock_guard<std::mutex> lock(mutex_);
        threads_.erase(rec->tid);
        return {0, 0, darwin::errno_from_win32(err)};
    }

    launch.release(); // Owned by guest_thread_entry now.
    rec->win32_handle = h;
    rec->win32_tid = win32_tid;
    return {rec->pthread_handle, rec->tid, 0};
}

SysResult ThreadSubsystem::bsdthread_terminate(std::uint64_t stackaddr,
                                               std::uint64_t freesize,
                                               std::uint32_t port,
                                               std::uint32_t sem) {
    (void)stackaddr;
    (void)freesize;
    (void)port;
    (void)sem;
    return {0, 0, 0};
}

SysResult ThreadSubsystem::thread_selfid() const noexcept {
    return {static_cast<std::uint64_t>(::GetCurrentThreadId()), 0, 0};
}

SysResult ThreadSubsystem::workq_open() {
    workq_open_.store(true, std::memory_order_release);
    return {0, 0, 0};
}

SysResult ThreadSubsystem::workq_kernreturn(int options, void* item, int affinity, int prio) {
    (void)item;
    (void)affinity;
    (void)prio;
    if (!workq_open_.load(std::memory_order_acquire)) {
        workq_open_.store(true, std::memory_order_release);
    }
    if ((options & (kWqOpsQueueNewThread | kWqOpsQueueReqThreads | kWqOpsQueueReqThreadWithPriority)) != 0) {
        workq_requests_.fetch_add(1, std::memory_order_relaxed);
    }
    return {0, 0, 0};
}

SysResult ThreadSubsystem::ulock_wait(std::uint32_t operation,
                                      std::uint64_t addr,
                                      std::uint64_t value,
                                      std::uint32_t timeout_us) {
    if (addr == 0) {
        return {0, 0, darwin::EFAULT_};
    }

    const std::uint32_t op = operation & kUlockOpMask;
    const std::uint32_t timeout_ms =
        timeout_us == 0 ? 0xFFFFFFFFu : (timeout_us + 999u) / 1000u;

    auto* target = reinterpret_cast<std::atomic<std::uint32_t>*>(static_cast<std::uintptr_t>(addr));
    const std::uint32_t expected = static_cast<std::uint32_t>(value);

    Status st;
    if ((op == kUlockCompareAndWaitShared || op == kUlockUnfairLock64Shared ||
         op == kUlockCompareAndWait64Shared) &&
        ctx_ != nullptr && ctx_->shm != nullptr && ctx_->shm->is_open()) {
        st = pal::ulock_wait_shared(*ctx_->shm, target, expected, timeout_ms);
    } else {
        st = pal::ulock_wait(target, expected, timeout_ms);
    }

    if (!st) {
        if (st.code == ErrorCode::Timeout) {
            return {0, 0, darwin::ETIMEDOUT_};
        }
        return {0, 0, darwin::EINVAL_};
    }
    return {0, 0, 0};
}

SysResult ThreadSubsystem::ulock_wake(std::uint32_t operation,
                                      std::uint64_t addr,
                                      std::uint64_t wake_value) {
    (void)wake_value;
    if (addr == 0) {
        return {0, 0, darwin::EFAULT_};
    }

    const std::uint32_t op = operation & kUlockOpMask;
    const bool wake_all = (operation & kUlockWakeAll) != 0;
    auto* target = reinterpret_cast<std::atomic<std::uint32_t>*>(static_cast<std::uintptr_t>(addr));

    if ((op == kUlockCompareAndWaitShared || op == kUlockUnfairLock64Shared ||
         op == kUlockCompareAndWait64Shared) &&
        ctx_ != nullptr && ctx_->shm != nullptr && ctx_->shm->is_open()) {
        if (wake_all) {
            (void)pal::ulock_wake_all_shared(*ctx_->shm, target);
        } else {
            (void)pal::ulock_wake_one_shared(*ctx_->shm, target);
        }
    } else {
        if (wake_all) {
            pal::ulock_wake_all(target);
        } else {
            pal::ulock_wake_one(target);
        }
    }
    return {0, 0, 0};
}

bool ThreadSubsystem::join_thread(std::uint64_t tid, std::uint32_t timeout_ms) {
    HANDLE h = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = threads_.find(tid);
        if (it == threads_.end() || !it->second) {
            return false;
        }
        h = static_cast<HANDLE>(it->second->win32_handle);
    }
    if (h == nullptr) {
        return false;
    }
    const DWORD wait_rc = ::WaitForSingleObject(h, timeout_ms);
    return wait_rc == WAIT_OBJECT_0;
}

void ThreadSubsystem::set_exit_hook(ThreadEntryHook hook) {
    std::lock_guard<std::mutex> lock(mutex_);
    exit_hook_ = std::move(hook);
}

} // namespace winxnu::kernel
