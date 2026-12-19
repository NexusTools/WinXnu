// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/signals.h"

#include "jit/cpu_state.h"
#include "kernel/kevent.h"

namespace winxnu::kernel {

SignalSubsystem::SignalSubsystem(KernelContext* ctx) : ctx_(ctx) {}

SysResult SignalSubsystem::sigaction(int sig, const SignalAction* act, SignalAction* oact) {
    if (sig <= 0 || sig >= 32) {
        return {0, 0, darwin::EINVAL_};
    }
    std::lock_guard<std::mutex> lock(mutex_);
    if (oact != nullptr) {
        *oact = actions_[sig];
    }
    if (act != nullptr) {
        if (sig == darwin::SIGKILL_ || sig == darwin::SIGSTOP_) {
            return {0, 0, darwin::EINVAL_};
        }
        actions_[sig] = *act;
    }
    return {0, 0, 0};
}

SysResult SignalSubsystem::sigprocmask(int how, const std::uint32_t* set, std::uint32_t* oset) {
    const std::uint32_t old_mask = blocked_.load(std::memory_order_acquire);
    if (oset != nullptr) {
        *oset = old_mask;
    }
    if (set == nullptr) {
        return {0, 0, 0};
    }

    const std::uint32_t unmaskable =
        (1u << darwin::SIGKILL_) | (1u << darwin::SIGSTOP_);
    const std::uint32_t requested = (*set) & ~unmaskable;

    std::uint32_t next_mask = old_mask;
    if (how == kSigBlock) {
        next_mask = old_mask | requested;
    } else if (how == kSigUnblock) {
        next_mask = old_mask & ~requested;
    } else if (how == kSigSetmask) {
        next_mask = requested;
    } else {
        return {0, 0, darwin::EINVAL_};
    }

    blocked_.store(next_mask, std::memory_order_release);
    return {0, 0, 0};
}

SysResult SignalSubsystem::sigaltstack(const SignalAltStack* ss, SignalAltStack* oss) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (oss != nullptr) {
        *oss = altstack_;
    }
    if (ss != nullptr) {
        altstack_ = *ss;
    }
    return {0, 0, 0};
}

SysResult SignalSubsystem::sigreturn(jit::Arm64CpuState* state) {
    if (state != nullptr) {
        state->exit_reason = static_cast<std::uint32_t>(jit::ExitReason::None);
    }
    return {0, 0, 0};
}

SysResult SignalSubsystem::raise_signal(int sig, std::uint64_t fault_addr) {
    if (sig <= 0 || sig >= 32) {
        return {0, 0, darwin::EINVAL_};
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        last_fault_addr_[sig] = fault_addr;
    }
    pending_.fetch_or(1u << sig, std::memory_order_release);

    if (ctx_ != nullptr && ctx_->kevents != nullptr) {
        ctx_->kevents->notify_signal(sig);
    }
    return {0, 0, 0};
}

int SignalSubsystem::deliver_pending(const SignalDeliveryCallback& cb) {
    int delivered = 0;
    for (int sig = 1; sig < 32; ++sig) {
        const std::uint32_t bit = 1u << sig;
        if ((pending_.load(std::memory_order_acquire) & bit) == 0) {
            continue;
        }
        if ((blocked_.load(std::memory_order_acquire) & bit) != 0) {
            continue;
        }
        pending_.fetch_and(~bit, std::memory_order_acq_rel);

        SignalAction act{};
        std::uint64_t fault_addr = 0;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            act = actions_[sig];
            fault_addr = last_fault_addr_[sig];
        }

        if (act.handler == kSigIgn) {
            continue;
        }

        if (cb) {
            cb(sig, act.handler, fault_addr);
        }
        ++delivered;
    }
    return delivered;
}

int SignalSubsystem::fault_kind_to_signal(pal::FaultKind kind) noexcept {
    switch (kind) {
    case pal::FaultKind::AccessViolationRead:
    case pal::FaultKind::AccessViolationWrite:
    case pal::FaultKind::AccessViolationExec:
        return darwin::SIGSEGV_;
    case pal::FaultKind::IllegalInstruction:
        return darwin::SIGILL_;
    case pal::FaultKind::Breakpoint:
    case pal::FaultKind::SingleStep:
        return darwin::SIGTRAP_;
    case pal::FaultKind::IntDivideByZero:
        return darwin::SIGFPE_;
    case pal::FaultKind::Unknown:
    default:
        return darwin::SIGBUS_;
    }
}

pal::VehAction SignalSubsystem::handle_veh_fault(const pal::FaultInfo& info) {
    const int sig = fault_kind_to_signal(info.kind);
    (void)raise_signal(sig, static_cast<std::uint64_t>(info.fault_address));
    return pal::VehAction::ContinueSearch;
}

void SignalSubsystem::install_veh_hook() {
    pal::VehManager::instance().set_default_handler(
        [this](const pal::FaultInfo& info) { return handle_veh_fault(info); });
}

} // namespace winxnu::kernel
