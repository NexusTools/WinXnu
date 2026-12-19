// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/trap.h"

#include "kernel/bsd.h"
#include "kernel/darwin.h"
#include "kernel/mach.h"
#include "pal/time_win.h"

namespace winxnu::kernel {

namespace {

inline constexpr std::uint32_t kNzcvCarryBit = (1u << 29);
inline constexpr std::int32_t kArmPlatformCall = static_cast<std::int32_t>(0x80000000u);
inline constexpr std::uint64_t kPlatformSetCthread = 2u;
inline constexpr std::uint64_t kPlatformGetCthread = 3u;

} // namespace

void dispatch_svc(KernelContext& ctx, jit::Arm64CpuState& state) {
    const auto num = static_cast<std::int32_t>(state.x[16]);

    // 1. ARM64 fast time traps (-3 = mach_absolute_time, -4 = mach_continuous_time)
    if (num == -3 || num == -4) {
        state.x[0] = pal::mach_absolute_ticks_24mhz();
        state.nzcv &= ~kNzcvCarryBit;
        return;
    }

    // 2. ARM64 platform calls (0x80000000): set_cthread / get_cthread
    if (num == kArmPlatformCall) {
        const std::uint64_t sub = state.x[3];
        if (sub == kPlatformSetCthread) {
            state.tpidrro_el0 = state.x[0];
            state.x[0] = 0;
            state.nzcv &= ~kNzcvCarryBit;
            return;
        }
        if (sub == kPlatformGetCthread) {
            state.x[0] = state.tpidrro_el0;
            state.nzcv &= ~kNzcvCarryBit;
            return;
        }
        state.x[0] = static_cast<std::uint64_t>(darwin::ENOSYS_);
        state.nzcv |= kNzcvCarryBit;
        return;
    }

    // 3. Mach traps (num < 0)
    if (num < 0) {
        const std::uint64_t args[8] = {
            state.x[0], state.x[1], state.x[2], state.x[3],
            state.x[4], state.x[5], state.x[6], state.x[7],
        };
        const std::int64_t ret = dispatch_mach_trap(ctx, num, args);
        state.x[0] = static_cast<std::uint64_t>(ret);
        state.nzcv &= ~kNzcvCarryBit;
        return;
    }

    // 4. BSD syscalls (num >= 0)
    if (ctx.bsd == nullptr) {
        state.x[0] = static_cast<std::uint64_t>(darwin::ENOSYS_);
        state.nzcv |= kNzcvCarryBit;
        return;
    }
    const std::uint64_t args[6] = {
        state.x[0], state.x[1], state.x[2], state.x[3], state.x[4], state.x[5],
    };
    const SysResult res = ctx.bsd->dispatch_syscall(ctx, static_cast<std::uint32_t>(num), args);
    if (res.err != 0) {
        state.x[0] = static_cast<std::uint64_t>(res.err);
        state.nzcv |= kNzcvCarryBit;
    } else {
        state.x[0] = res.v0;
        state.x[1] = res.v1;
        state.nzcv &= ~kNzcvCarryBit;
    }
}

} // namespace winxnu::kernel
