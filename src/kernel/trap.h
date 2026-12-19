// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "jit/cpu_state.h"
#include "kernel/kernel_ctx.h"

namespace winxnu::kernel {

// Fast inline SVC #0x80 dispatcher.
// Handles:
//   - ARM fast time traps: x16 == -3 (mach_absolute_time), x16 == -4 (mach_continuous_time)
//   - Platform calls: x16 == 0x80000000 (x3 == 2: set_cthread, x3 == 3: get_cthread)
//   - Mach traps: x16 < 0
//   - BSD syscalls: x16 >= 0 (sets ARM64 carry flag C=1 and X0=darwin_errno on error)
void dispatch_svc(KernelContext& ctx, jit::Arm64CpuState& state);

} // namespace winxnu::kernel
