// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "jit/x64_emit.h"

#include <array>
#include <cstdint>
#include <vector>

namespace winxnu::jit {

inline constexpr std::uint8_t kGuestRegSp = 31;
inline constexpr std::size_t kAllocatableGprCount = 11;

// Basic-block local register cache mapping guest X0..X30 and SP (31)
// onto the 11 allocatable x64 GPRs (RBX, RSI, RDI, R8..R15).
// Reserves RBP (Arm64CpuState*), RSP (host stack), and RAX/RCX/RDX (scratch).
class LocalRegCache {
public:
    explicit LocalRegCache(X64Assembler& as) noexcept : as_(as) {}

    // Acquire a host GPR holding guest_reg for reading (loads from Arm64CpuState on miss).
    Reg64 acquire_read(std::uint8_t guest_reg);

    // Acquire a host GPR for writing guest_reg (does not load old value; marks dirty).
    Reg64 acquire_write(std::uint8_t guest_reg);

    // Acquire a host GPR for read-modify-write (loads on miss; marks dirty).
    Reg64 acquire_rw(std::uint8_t guest_reg);

    // Store guest_reg back to Arm64CpuState if cached and dirty; leaves slot clean.
    void flush_reg(std::uint8_t guest_reg);

    // Store all dirty cached guest registers back to Arm64CpuState; leaves slots clean.
    void flush_all();

    // Flush all dirty registers and clear cache state.
    void invalidate_all();

    // Mark cache empty without emitting stores (e.g., after a C helper overwrote state).
    void reset_no_flush() noexcept;

    // Guest register byte offset inside Arm64CpuState.
    static std::int32_t guest_reg_offset(std::uint8_t guest_reg) noexcept;

private:
    struct Slot {
        Reg64 host = Reg64::None;
        std::uint8_t guest = 0xFF;
        bool valid = false;
        bool dirty = false;
        std::uint64_t last_use = 0;
    };

    static constexpr std::array<Reg64, kAllocatableGprCount> kPool = {
        Reg64::Rbx, Reg64::Rsi, Reg64::Rdi,
        Reg64::R8,  Reg64::R9,  Reg64::R10, Reg64::R11,
        Reg64::R12, Reg64::R13, Reg64::R14, Reg64::R15,
    };

    X64Assembler& as_;
    std::array<Slot, kAllocatableGprCount> slots_{};
    std::uint64_t tick_ = 0;

    int find_guest(std::uint8_t guest_reg) const noexcept;
    int pick_slot();
    void emit_load(Reg64 host, std::uint8_t guest_reg);
    void emit_store(std::uint8_t guest_reg, Reg64 host);
};

struct LiveInterval {
    std::uint32_t value_id = 0;
    std::uint32_t start = 0;
    std::uint32_t end = 0;
    Reg64 assigned = Reg64::None;
    std::int32_t spill_slot = -1; // >= 0 if spilled
};

struct RegAllocPlan {
    std::vector<LiveInterval> intervals;
    std::uint32_t spill_slots_used = 0;

    [[nodiscard]] Reg64 reg_for(std::uint32_t value_id) const noexcept;
    [[nodiscard]] std::int32_t spill_for(std::uint32_t value_id) const noexcept;
};

[[nodiscard]] RegAllocPlan run_linear_scan(const std::vector<LiveInterval>& intervals);

} // namespace winxnu::jit
