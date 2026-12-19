// SPDX-License-Identifier: GPL-3.0-or-later
#include "jit/ir.h"

#include "jit/arm64_decode.h"

#include <array>
#include <queue>
#include <unordered_map>

namespace winxnu::jit {
namespace {

class BlockBuilder {
public:
    BlockBuilder(IrFunction& fn, std::uint32_t blk_id) noexcept : fn_(fn), blk_id_(blk_id) {
        gpr_map_.fill(0);
    }

    std::uint32_t emit(IrInst inst) {
        inst.id = fn_.next_val_id++;
        fn_.blocks[blk_id_].insts.push_back(inst);
        return inst.id;
    }

    std::uint32_t get_const(std::uint64_t val, std::uint64_t pc, std::uint8_t width = 64) {
        IrInst c{};
        c.op = IrOp::Const64;
        c.width = width;
        c.imm = val;
        c.guest_pc = pc;
        return emit(c);
    }

    std::uint32_t get_gpr(std::uint8_t reg, std::uint64_t pc, std::uint8_t width = 64, bool reg31_is_sp = false) {
        if (reg == 31 && !reg31_is_sp) {
            return get_const(0, pc, width);
        }
        if (gpr_map_[reg] != 0) {
            return gpr_map_[reg];
        }
        IrInst ld{};
        ld.op = IrOp::LoadGuestGpr;
        ld.width = 64;
        ld.guest_reg = reg;
        ld.guest_pc = pc;
        const std::uint32_t id = emit(ld);
        gpr_map_[reg] = id;
        return id;
    }

    void set_gpr(std::uint8_t reg, std::uint32_t val_id, std::uint64_t pc, std::uint8_t width = 64, bool reg31_is_sp = false) {
        if (reg == 31 && !reg31_is_sp) {
            return;
        }
        gpr_map_[reg] = val_id;
        IrInst st{};
        st.op = IrOp::StoreGuestGpr;
        st.width = width;
        st.guest_reg = reg;
        st.src0 = val_id;
        st.guest_pc = pc;
        emit(st);
    }

    void invalidate_all() noexcept {
        gpr_map_.fill(0);
    }

private:
    IrFunction& fn_;
    std::uint32_t blk_id_;
    std::array<std::uint32_t, 32> gpr_map_{};
};

} // namespace

IrFunction lift_region_to_ir(std::uint64_t entry_pc,
                               const InterpMemory& mem,
                               std::size_t max_blocks,
                               std::size_t max_insns_per_block) {
    IrFunction fn{};
    fn.entry_pc = entry_pc;
    fn.blocks.reserve(max_blocks + 2);

    std::unordered_map<std::uint64_t, std::uint32_t> pc_to_block;
    std::queue<std::uint64_t> worklist;
    worklist.push(entry_pc);

    auto get_or_create_block = [&](std::uint64_t pc) -> std::uint32_t {
        const auto it = pc_to_block.find(pc);
        if (it != pc_to_block.end()) {
            return it->second;
        }
        const auto id = static_cast<std::uint32_t>(fn.blocks.size());
        IrBlock blk{};
        blk.block_id = id;
        blk.start_pc = pc;
        blk.end_pc = pc;
        fn.blocks.push_back(blk);
        pc_to_block[pc] = id;
        return id;
    };

    get_or_create_block(entry_pc);

    while (!worklist.empty() && pc_to_block.size() <= max_blocks) {
        const std::uint64_t start_pc = worklist.front();
        worklist.pop();
        const std::uint32_t blk_id = pc_to_block[start_pc];
        if (!fn.blocks[blk_id].insts.empty()) {
            continue;
        }

        BlockBuilder b(fn, blk_id);
        std::uint64_t pc = start_pc;
        bool terminated = false;

        for (std::size_t n = 0; n < max_insns_per_block && !terminated; ++n) {
            std::uint32_t raw = 0;
            if (!mem.read(pc, &raw, sizeof(raw))) {
                break;
            }
            const DecodedInsn d = decode_arm64(raw);
            const std::uint8_t width = d.sf ? 64 : 32;
            const std::uint64_t next_pc = pc + 4;

            auto emit_bin = [&](IrOp op, std::uint32_t a, std::uint32_t c, bool sets_flags, bool rd_is_sp = false) {
                IrInst inst{};
                inst.op = op;
                inst.width = width;
                inst.src0 = a;
                inst.src1 = c;
                inst.guest_pc = pc;
                inst.raw_insn = raw;
                inst.flags_live = sets_flags;
                const std::uint32_t id = b.emit(inst);
                b.set_gpr(d.rd, id, pc, width, rd_is_sp);
            };

            switch (d.op) {
                case Arm64Op::NOP: {
                    IrInst inst{};
                    inst.op = IrOp::Nop;
                    inst.guest_pc = pc;
                    inst.raw_insn = raw;
                    b.emit(inst);
                    break;
                }
                case Arm64Op::ADR: {
                    const std::uint64_t target = pc + static_cast<std::uint64_t>(d.imm);
                    b.set_gpr(d.rd, b.get_const(target, pc, 64), pc, 64);
                    break;
                }
                case Arm64Op::ADRP: {
                    const std::uint64_t target = (pc & ~0xFFFULL) + static_cast<std::uint64_t>(d.imm);
                    b.set_gpr(d.rd, b.get_const(target, pc, 64), pc, 64);
                    break;
                }
                case Arm64Op::MOVZ: {
                    const std::uint64_t val = static_cast<std::uint64_t>(d.imm) << (d.hw * 16);
                    b.set_gpr(d.rd, b.get_const(val, pc, width), pc, width);
                    break;
                }
                case Arm64Op::MOVN: {
                    const std::uint64_t val = ~(static_cast<std::uint64_t>(d.imm) << (d.hw * 16));
                    b.set_gpr(d.rd, b.get_const(width == 64 ? val : (val & 0xFFFF'FFFFULL), pc, width), pc, width);
                    break;
                }
                case Arm64Op::ADD_IMM:
                    emit_bin(IrOp::Add, b.get_gpr(d.rn, pc, width, true), b.get_const(static_cast<std::uint64_t>(d.imm), pc, width), false, true);
                    break;
                case Arm64Op::ADDS_IMM:
                    if (d.rd == 31) {
                        IrInst cmp{};
                        cmp.op = IrOp::Cmn;
                        cmp.width = width;
                        cmp.src0 = b.get_gpr(d.rn, pc, width, true);
                        cmp.src1 = b.get_const(static_cast<std::uint64_t>(d.imm), pc, width);
                        cmp.guest_pc = pc;
                        cmp.raw_insn = raw;
                        b.emit(cmp);
                    } else {
                        emit_bin(IrOp::AddS, b.get_gpr(d.rn, pc, width, true), b.get_const(static_cast<std::uint64_t>(d.imm), pc, width), true);
                    }
                    break;
                case Arm64Op::SUB_IMM:
                    emit_bin(IrOp::Sub, b.get_gpr(d.rn, pc, width, true), b.get_const(static_cast<std::uint64_t>(d.imm), pc, width), false, true);
                    break;
                case Arm64Op::SUBS_IMM:
                    if (d.rd == 31) {
                        IrInst cmp{};
                        cmp.op = IrOp::Cmp;
                        cmp.width = width;
                        cmp.src0 = b.get_gpr(d.rn, pc, width, true);
                        cmp.src1 = b.get_const(static_cast<std::uint64_t>(d.imm), pc, width);
                        cmp.guest_pc = pc;
                        cmp.raw_insn = raw;
                        b.emit(cmp);
                    } else {
                        emit_bin(IrOp::SubS, b.get_gpr(d.rn, pc, width, true), b.get_const(static_cast<std::uint64_t>(d.imm), pc, width), true);
                    }
                    break;
                case Arm64Op::ADD_REG:
                    emit_bin(IrOp::Add, b.get_gpr(d.rn, pc, width), b.get_gpr(d.rm, pc, width), false);
                    break;
                case Arm64Op::ADDS_REG:
                    if (d.rd == 31) {
                        IrInst cmp{};
                        cmp.op = IrOp::Cmn;
                        cmp.width = width;
                        cmp.src0 = b.get_gpr(d.rn, pc, width);
                        cmp.src1 = b.get_gpr(d.rm, pc, width);
                        cmp.guest_pc = pc;
                        cmp.raw_insn = raw;
                        b.emit(cmp);
                    } else {
                        emit_bin(IrOp::AddS, b.get_gpr(d.rn, pc, width), b.get_gpr(d.rm, pc, width), true);
                    }
                    break;
                case Arm64Op::SUB_REG:
                    emit_bin(IrOp::Sub, b.get_gpr(d.rn, pc, width), b.get_gpr(d.rm, pc, width), false);
                    break;
                case Arm64Op::SUBS_REG:
                    if (d.rd == 31) {
                        IrInst cmp{};
                        cmp.op = IrOp::Cmp;
                        cmp.width = width;
                        cmp.src0 = b.get_gpr(d.rn, pc, width);
                        cmp.src1 = b.get_gpr(d.rm, pc, width);
                        cmp.guest_pc = pc;
                        cmp.raw_insn = raw;
                        b.emit(cmp);
                    } else {
                        emit_bin(IrOp::SubS, b.get_gpr(d.rn, pc, width), b.get_gpr(d.rm, pc, width), true);
                    }
                    break;
                case Arm64Op::AND_REG:
                    emit_bin(IrOp::And, b.get_gpr(d.rn, pc, width), b.get_gpr(d.rm, pc, width), false);
                    break;
                case Arm64Op::ANDS_REG:
                    if (d.rd == 31) {
                        IrInst tst{};
                        tst.op = IrOp::Tst;
                        tst.width = width;
                        tst.src0 = b.get_gpr(d.rn, pc, width);
                        tst.src1 = b.get_gpr(d.rm, pc, width);
                        tst.guest_pc = pc;
                        tst.raw_insn = raw;
                        b.emit(tst);
                    } else {
                        emit_bin(IrOp::And, b.get_gpr(d.rn, pc, width), b.get_gpr(d.rm, pc, width), true);
                    }
                    break;
                case Arm64Op::ORR_REG:
                    emit_bin(IrOp::Or, b.get_gpr(d.rn, pc, width), b.get_gpr(d.rm, pc, width), false);
                    break;
                case Arm64Op::EOR_REG:
                    emit_bin(IrOp::Xor, b.get_gpr(d.rn, pc, width), b.get_gpr(d.rm, pc, width), false);
                    break;
                case Arm64Op::LSLV:
                    emit_bin(IrOp::Shl, b.get_gpr(d.rn, pc, width), b.get_gpr(d.rm, pc, width), false);
                    break;
                case Arm64Op::LSRV:
                    emit_bin(IrOp::LShr, b.get_gpr(d.rn, pc, width), b.get_gpr(d.rm, pc, width), false);
                    break;
                case Arm64Op::ASRV:
                    emit_bin(IrOp::AShr, b.get_gpr(d.rn, pc, width), b.get_gpr(d.rm, pc, width), false);
                    break;
                case Arm64Op::UDIV:
                    emit_bin(IrOp::UDiv, b.get_gpr(d.rn, pc, width), b.get_gpr(d.rm, pc, width), false);
                    break;
                case Arm64Op::SDIV:
                    emit_bin(IrOp::SDiv, b.get_gpr(d.rn, pc, width), b.get_gpr(d.rm, pc, width), false);
                    break;
                case Arm64Op::CSEL: {
                    IrInst sel{};
                    sel.op = IrOp::Select;
                    sel.width = width;
                    sel.cond = d.cond;
                    sel.src0 = b.get_gpr(d.rn, pc, width);
                    sel.src1 = b.get_gpr(d.rm, pc, width);
                    sel.guest_pc = pc;
                    sel.raw_insn = raw;
                    const std::uint32_t id = b.emit(sel);
                    b.set_gpr(d.rd, id, pc, width);
                    break;
                }
                case Arm64Op::LDR_IMM: {
                    IrInst ld{};
                    ld.op = IrOp::LoadMem;
                    ld.width = static_cast<std::uint8_t>(d.size * 8);
                    ld.src0 = b.get_gpr(d.rn, pc, 64, true);
                    ld.imm = static_cast<std::uint64_t>(d.imm);
                    ld.guest_pc = pc;
                    ld.raw_insn = raw;
                    const std::uint32_t id = b.emit(ld);
                    b.set_gpr(d.rt, id, pc, width);
                    break;
                }
                case Arm64Op::STR_IMM: {
                    IrInst st{};
                    st.op = IrOp::StoreMem;
                    st.width = static_cast<std::uint8_t>(d.size * 8);
                    st.src0 = b.get_gpr(d.rn, pc, 64, true);
                    st.src1 = b.get_gpr(d.rt, pc, width);
                    st.imm = static_cast<std::uint64_t>(d.imm);
                    st.guest_pc = pc;
                    st.raw_insn = raw;
                    b.emit(st);
                    break;
                }
                case Arm64Op::B: {
                    const std::uint64_t target = pc + static_cast<std::uint64_t>(d.imm);
                    IrInst br{};
                    br.op = IrOp::BranchUncond;
                    br.imm = target;
                    br.guest_pc = pc;
                    br.raw_insn = raw;
                    b.emit(br);
                    if (fn.blocks.size() < max_blocks || pc_to_block.contains(target)) {
                        const std::uint32_t succ = get_or_create_block(target);
                        fn.blocks[blk_id].succs.push_back(succ);
                        fn.blocks[succ].preds.push_back(blk_id);
                        worklist.push(target);
                    }
                    terminated = true;
                    break;
                }
                case Arm64Op::B_COND: {
                    const std::uint64_t target = pc + static_cast<std::uint64_t>(d.imm);
                    IrInst br{};
                    br.op = IrOp::BranchCond;
                    br.cond = d.cond;
                    br.imm = target;
                    br.fallthrough_pc = next_pc;
                    br.guest_pc = pc;
                    br.raw_insn = raw;
                    b.emit(br);
                    if (fn.blocks.size() < max_blocks || pc_to_block.contains(target)) {
                        const std::uint32_t succ_t = get_or_create_block(target);
                        fn.blocks[blk_id].succs.push_back(succ_t);
                        fn.blocks[succ_t].preds.push_back(blk_id);
                        worklist.push(target);
                    }
                    if (fn.blocks.size() < max_blocks || pc_to_block.contains(next_pc)) {
                        const std::uint32_t succ_f = get_or_create_block(next_pc);
                        fn.blocks[blk_id].succs.push_back(succ_f);
                        fn.blocks[succ_f].preds.push_back(blk_id);
                        worklist.push(next_pc);
                    }
                    terminated = true;
                    break;
                }
                case Arm64Op::SVC: {
                    IrInst sv{};
                    sv.op = IrOp::Svc;
                    sv.imm = static_cast<std::uint64_t>(d.imm);
                    sv.guest_pc = pc;
                    sv.raw_insn = raw;
                    b.emit(sv);
                    b.invalidate_all();
                    terminated = true;
                    break;
                }
                default: {
                    IrInst fb{};
                    fb.op = IrOp::FallbackInsn;
                    fb.guest_pc = pc;
                    fb.raw_insn = raw;
                    b.emit(fb);
                    b.invalidate_all();
                    if (d.op == Arm64Op::RET || d.op == Arm64Op::BR ||
                        d.op == Arm64Op::BRK || d.op == Arm64Op::HLT ||
                        d.op == Arm64Op::RETAA || d.op == Arm64Op::RETAB) {
                        terminated = true;
                    }
                    break;
                }
            }
            pc = next_pc;
        }
        fn.blocks[blk_id].end_pc = pc;
    }

    return fn;
}

} // namespace winxnu::jit
