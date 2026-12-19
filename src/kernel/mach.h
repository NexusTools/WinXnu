// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "kernel/kernel_ctx.h"

#include <cstdint>

namespace winxnu::kernel {

// XNU ARM64 Mach trap numbers (negative values in x16)
inline constexpr std::int32_t kMachTrapKernrpcVmAllocate = -10;
inline constexpr std::int32_t kMachTrapKernrpcVmDeallocate = -12;
inline constexpr std::int32_t kMachTrapKernrpcVmProtect = -14;
inline constexpr std::int32_t kMachTrapKernrpcVmMap = -15;
inline constexpr std::int32_t kMachTrapKernrpcPortAllocate = -16;
inline constexpr std::int32_t kMachTrapKernrpcPortDestroy = -17;
inline constexpr std::int32_t kMachTrapKernrpcPortDeallocate = -18;
inline constexpr std::int32_t kMachTrapKernrpcPortModRefs = -19;
inline constexpr std::int32_t kMachTrapKernrpcPortMoveMember = -20;
inline constexpr std::int32_t kMachTrapKernrpcPortInsertRight = -21;
inline constexpr std::int32_t kMachTrapKernrpcPortInsertMember = -22;
inline constexpr std::int32_t kMachTrapKernrpcPortExtractMember = -23;
inline constexpr std::int32_t kMachTrapMachReplyPort = -26;
inline constexpr std::int32_t kMachTrapThreadSelfTrap = -27;
inline constexpr std::int32_t kMachTrapTaskSelfTrap = -28;
inline constexpr std::int32_t kMachTrapHostSelfTrap = -29;
inline constexpr std::int32_t kMachTrapMachMsgTrap = -31;
inline constexpr std::int32_t kMachTrapSemaphoreSignalTrap = -33;
inline constexpr std::int32_t kMachTrapSemaphoreSignalAllTrap = -34;
inline constexpr std::int32_t kMachTrapSemaphoreWaitTrap = -36;
inline constexpr std::int32_t kMachTrapSemaphoreTimedwaitTrap = -38;
inline constexpr std::int32_t kMachTrapTaskForPid = -45;
inline constexpr std::int32_t kMachTrapPidForTask = -46;
inline constexpr std::int32_t kMachTrapMachMsg2Trap = -47;
inline constexpr std::int32_t kMachTrapMachTimebaseInfoTrap = -89;
inline constexpr std::int32_t kMachTrapMachWaitUntilTrap = -90;

struct MachTimebaseInfo {
    std::uint32_t numer = 125;
    std::uint32_t denom = 3; // 24 MHz Apple Silicon timebase (1e9 / 24e6 = 125 / 3)
};

// Dispatches a Mach trap (num < 0) with up to 8 register arguments (x0..x7).
std::int64_t dispatch_mach_trap(KernelContext& ctx,
                                std::int32_t num,
                                const std::uint64_t args[8]);

} // namespace winxnu::kernel
