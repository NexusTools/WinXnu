// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "kernel/darwin.h"
#include "kernel/kernel_ctx.h"
#include "pal/veh_win.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>

namespace winxnu::kernel {

// sigprocmask(2) actions (XNU bsd/sys/signal.h)
inline constexpr int kSigBlock = 1;
inline constexpr int kSigUnblock = 2;
inline constexpr int kSigSetmask = 3;

inline constexpr std::uint64_t kSigDfl = 0;
inline constexpr std::uint64_t kSigIgn = 1;

struct SignalAction {
    std::uint64_t handler = kSigDfl;
    std::uint32_t mask = 0;
    std::uint32_t flags = 0;
    std::uint64_t tramp = 0;
};

struct SignalAltStack {
    std::uint64_t ss_sp = 0;
    std::uint64_t ss_size = 0;
    int ss_flags = 0;
};

using SignalDeliveryCallback = std::function<void(int sig, std::uint64_t handler, std::uint64_t fault_addr)>;

class SignalSubsystem {
public:
    explicit SignalSubsystem(KernelContext* ctx = nullptr);
    ~SignalSubsystem() = default;

    SignalSubsystem(const SignalSubsystem&) = delete;
    SignalSubsystem& operator=(const SignalSubsystem&) = delete;

    void set_context(KernelContext* ctx) noexcept { ctx_ = ctx; }

    SysResult sigaction(int sig, const SignalAction* act, SignalAction* oact);
    SysResult sigprocmask(int how, const std::uint32_t* set, std::uint32_t* oset);
    SysResult sigaltstack(const SignalAltStack* ss, SignalAltStack* oss);
    SysResult sigreturn(jit::Arm64CpuState* state);

    // Marks a signal pending and notifies KeventSubsystem (EVFILT_SIGNAL).
    SysResult raise_signal(int sig, std::uint64_t fault_addr = 0);

    // Delivers up to all unmasked pending signals via the registered callback.
    int deliver_pending(const SignalDeliveryCallback& cb = nullptr);

    // Translates a pal::FaultKind into a Darwin POSIX signal.
    static int fault_kind_to_signal(pal::FaultKind kind) noexcept;

    // VEH hook converting host faults to pending POSIX signals.
    pal::VehAction handle_veh_fault(const pal::FaultInfo& info);

    // Installs handle_veh_fault as the default handler on pal::VehManager::instance().
    void install_veh_hook();

    std::uint32_t pending_mask() const noexcept {
        return pending_.load(std::memory_order_acquire);
    }
    std::uint32_t blocked_mask() const noexcept {
        return blocked_.load(std::memory_order_acquire);
    }

private:
    KernelContext* ctx_ = nullptr;
    mutable std::mutex mutex_;
    SignalAction actions_[32]{};
    SignalAltStack altstack_{};
    std::atomic<std::uint32_t> pending_{0};
    std::atomic<std::uint32_t> blocked_{0};
    std::uint64_t last_fault_addr_[32]{};
};

} // namespace winxnu::kernel
