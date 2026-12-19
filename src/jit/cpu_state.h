// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>

namespace winxnu::jit {

enum class ExitReason : std::uint32_t {
    None = 0,
    BlockEnd,
    DirectBranch,
    IndirectBranch,
    Svc,
    Brk,
    Hlt,
    Fault,
    SignalPending,
    ICacheInvalidate,
    Halt,
};

struct RasEntry {
    std::uint64_t guest_lr = 0;
    void* host_code = nullptr;
};
static_assert(sizeof(RasEntry) == 16);

struct IbtcEntry {
    std::uint64_t guest_pc = 0;
    void* host_code = nullptr;
};
static_assert(sizeof(IbtcEntry) == 16);

inline constexpr std::size_t kIbtcEntries = 8192;
inline constexpr std::size_t kIbtcMask = kIbtcEntries - 1;
inline constexpr std::size_t kRasDepth = 16;

struct alignas(64) Arm64CpuState {
    std::uint64_t x[31]{};          // 0x000..0x0F7
    std::uint64_t sp = 0;           // 0x0F8
    std::uint64_t pc = 0;           // 0x100
    std::uint32_t nzcv = 0;         // 0x108 (bits 31..28 = N,Z,C,V)
    std::uint32_t fpcr = 0;         // 0x10C
    std::uint32_t fpsr = 0;         // 0x110
    std::uint32_t pending_flags = 0;// 0x114
    std::uint32_t exit_reason = 0;  // 0x118 (ExitReason)
    std::uint32_t svc_imm = 0;      // 0x11C
    std::uint64_t tpidrro_el0 = 0;  // 0x120
    std::uint64_t tpidr_el0 = 0;    // 0x128
    std::uint64_t excl_addr = 0;    // 0x130
    std::uint64_t excl_val_lo = 0;  // 0x138
    std::uint64_t excl_val_hi = 0;  // 0x140
    std::uint64_t excl_size = 0;    // 0x148 (0=none, 1/2/4/8/16)
    std::uint64_t pac_key_ga[2]{};  // 0x150
    std::uint64_t pac_key_ia[2]{};  // 0x160
    std::uint64_t pac_key_da[2]{};  // 0x170
    alignas(16) std::uint8_t v[32][16]{}; // 0x180..0x37F
    RasEntry ras[kRasDepth]{};      // 0x380..0x47F
    std::uint32_t ras_top = 0;      // 0x480
    std::uint32_t strict_pac = 0;   // 0x484 (0 = keys-off fast mode, 1 = strict)
    void* ibtc_table = nullptr;     // 0x488 (kIbtcEntries * IbtcEntry)
    void* helper_ctx = nullptr;     // 0x490 (opaque dispatcher/kernel context)
    std::uint64_t reserved_pad[5]{};// 0x498..0x4BF (pad to 64-byte multiple)
};

static_assert(offsetof(Arm64CpuState, x) == 0x000);
static_assert(offsetof(Arm64CpuState, sp) == 0x0F8);
static_assert(offsetof(Arm64CpuState, pc) == 0x100);
static_assert(offsetof(Arm64CpuState, nzcv) == 0x108);
static_assert(offsetof(Arm64CpuState, fpcr) == 0x10C);
static_assert(offsetof(Arm64CpuState, fpsr) == 0x110);
static_assert(offsetof(Arm64CpuState, pending_flags) == 0x114);
static_assert(offsetof(Arm64CpuState, exit_reason) == 0x118);
static_assert(offsetof(Arm64CpuState, svc_imm) == 0x11C);
static_assert(offsetof(Arm64CpuState, tpidrro_el0) == 0x120);
static_assert(offsetof(Arm64CpuState, tpidr_el0) == 0x128);
static_assert(offsetof(Arm64CpuState, excl_addr) == 0x130);
static_assert(offsetof(Arm64CpuState, excl_val_lo) == 0x138);
static_assert(offsetof(Arm64CpuState, excl_val_hi) == 0x140);
static_assert(offsetof(Arm64CpuState, excl_size) == 0x148);
static_assert(offsetof(Arm64CpuState, pac_key_ga) == 0x150);
static_assert(offsetof(Arm64CpuState, pac_key_ia) == 0x160);
static_assert(offsetof(Arm64CpuState, pac_key_da) == 0x170);
static_assert(offsetof(Arm64CpuState, v) == 0x180);
static_assert(offsetof(Arm64CpuState, ras) == 0x380);
static_assert(offsetof(Arm64CpuState, ras_top) == 0x480);
static_assert(offsetof(Arm64CpuState, strict_pac) == 0x484);
static_assert(offsetof(Arm64CpuState, ibtc_table) == 0x488);
static_assert(offsetof(Arm64CpuState, helper_ctx) == 0x490);
static_assert(alignof(Arm64CpuState) == 64);

} // namespace winxnu::jit
