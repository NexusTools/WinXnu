// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "jit/interp.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace winxnu::jit {

enum class IrOp : std::uint16_t {
    Nop = 0,
    Const64,
    LoadGuestGpr,
    StoreGuestGpr,
    Add,
    Sub,
    AddS,
    SubS,
    Mul,
    UDiv,
    SDiv,
    And,
    Or,
    Xor,
    Shl,
    LShr,
    AShr,
    Cmp,
    Cmn,
    Tst,
    Select,
    FoldedAdrpAdd,
    LoadMem,
    StoreMem,
    AtomicCas,
    BranchCond,
    BranchUncond,
    FallbackInsn,
    Svc,
};

struct IrInst {
    std::uint32_t id = 0;
    IrOp op = IrOp::Nop;
    std::uint8_t width = 64;
    std::uint8_t guest_reg = 0xFF;
    std::uint8_t cond = 0xFF;
    std::uint32_t src0 = 0;
    std::uint32_t src1 = 0;
    std::uint32_t src2 = 0;
    std::uint64_t imm = 0;
    std::uint64_t fallthrough_pc = 0;
    std::uint64_t guest_pc = 0;
    std::uint32_t raw_insn = 0;
    bool flags_live = true;
    bool dead = false;
    bool fused_cmp = false;
};

struct IrBlock {
    std::uint32_t block_id = 0;
    std::uint64_t start_pc = 0;
    std::uint64_t end_pc = 0;
    std::vector<IrInst> insts;
    std::vector<std::uint32_t> succs;
    std::vector<std::uint32_t> preds;
};

struct IrFunction {
    std::uint64_t entry_pc = 0;
    std::vector<IrBlock> blocks;
    std::uint32_t next_val_id = 1;
};

[[nodiscard]] IrFunction lift_region_to_ir(std::uint64_t entry_pc,
                                           const InterpMemory& mem,
                                           std::size_t max_blocks = 16,
                                           std::size_t max_insns_per_block = 64);

} // namespace winxnu::jit
