// SPDX-License-Identifier: GPL-3.0-or-later
#include "jit/tier1_jit.h"

#include "jit/arm64_decode.h"
#include "jit/flags.h"
#include "jit/neon_x64.h"
#include "jit/regalloc.h"

#include <cstddef>

extern "C" std::uint32_t winxnu_jit_enter(winxnu::jit::Arm64CpuState* state, void* host_entry);
extern "C" void winxnu_jit_exit();
extern "C" void winxnu_jit_call_c_helper();

namespace winxnu::jit {

namespace {

constexpr std::int32_t kOffPc = static_cast<std::int32_t>(offsetof(Arm64CpuState, pc));
constexpr std::int32_t kOffExitReason = static_cast<std::int32_t>(offsetof(Arm64CpuState, exit_reason));
constexpr std::int32_t kOffSvcImm = static_cast<std::int32_t>(offsetof(Arm64CpuState, svc_imm));
constexpr std::int32_t kOffRas = static_cast<std::int32_t>(offsetof(Arm64CpuState, ras));
constexpr std::int32_t kOffRasTop = static_cast<std::int32_t>(offsetof(Arm64CpuState, ras_top));
constexpr std::int32_t kOffIbtc = static_cast<std::int32_t>(offsetof(Arm64CpuState, ibtc_table));

constexpr bool is_fp_neon_crypto(Arm64Op op) noexcept {
    const auto v = static_cast<std::uint16_t>(op);
    return v >= static_cast<std::uint16_t>(Arm64Op::FMOV_GP_FP) &&
           v <= static_cast<std::uint16_t>(Arm64Op::SHA256SU1);
}

constexpr bool is_block_terminator(Arm64Op op) noexcept {
    switch (op) {
    case Arm64Op::Unknown:
    case Arm64Op::B:
    case Arm64Op::BL:
    case Arm64Op::B_COND:
    case Arm64Op::CBZ:
    case Arm64Op::CBNZ:
    case Arm64Op::TBZ:
    case Arm64Op::TBNZ:
    case Arm64Op::BR:
    case Arm64Op::BLR:
    case Arm64Op::RET:
    case Arm64Op::BRAA:
    case Arm64Op::BRAB:
    case Arm64Op::BRAAZ:
    case Arm64Op::BRABZ:
    case Arm64Op::BLRAA:
    case Arm64Op::BLRAB:
    case Arm64Op::BLRAAZ:
    case Arm64Op::BLRABZ:
    case Arm64Op::RETAA:
    case Arm64Op::RETAB:
    case Arm64Op::SVC:
    case Arm64Op::BRK:
    case Arm64Op::HLT:
        return true;
    default:
        return false;
    }
}

void write_guest_gpr_or_zr(LocalRegCache& rc, X64Assembler& as, std::uint8_t reg, Reg64 src, bool sf) {
    if (reg == 31) {
        return; // XZR/WZR discard
    }
    const Reg64 dst = rc.acquire_write(reg);
    if (sf) {
        if (dst != src) {
            as.mov(dst, src);
        }
    } else {
        as.mov32(dst, src);
    }
}

void read_guest_gpr_or_zr(LocalRegCache& rc, X64Assembler& as, std::uint8_t reg, Reg64 dst) {
    if (reg == 31) {
        as.xor32(dst, dst);
        return;
    }
    const Reg64 cached = rc.acquire_read(reg);
    if (cached != dst) {
        as.mov(dst, cached);
    }
}

void read_guest_gpr_or_sp(LocalRegCache& rc, X64Assembler& as, std::uint8_t reg, Reg64 dst) {
    const Reg64 cached = rc.acquire_read(reg); // reg==31 maps to SP in LocalRegCache
    if (cached != dst) {
        as.mov(dst, cached);
    }
}

void write_guest_gpr_or_sp(LocalRegCache& rc, X64Assembler& as, std::uint8_t reg, Reg64 src, bool sf) {
    const Reg64 dst = rc.acquire_write(reg); // reg==31 maps to SP
    if (sf) {
        if (dst != src) {
            as.mov(dst, src);
        }
    } else {
        as.mov32(dst, src);
    }
}

} // namespace

Tier1Jit::Tier1Jit(InterpMemory mem,
                   SvcCallback svc_cb,
                   void* svc_ctx,
                   std::size_t slab_size)
    : features_(detect_host_cpu_features()),
      cache_(slab_size) {
    rt_ctx_.mem = mem;
    rt_ctx_.svc_cb = svc_cb;
    rt_ctx_.svc_ctx = svc_ctx;
    ibtc_ = CodeCache::allocate_ibtc();
}

Tier1Jit::~Tier1Jit() {
    CodeCache::free_ibtc(ibtc_);
    ibtc_ = nullptr;
}

void Tier1Jit::exec_exact_helper(Arm64CpuState* state,
                                 std::uint32_t raw_insn,
                                 std::uint64_t guest_pc) {
    (void)raw_insn;
    if (state == nullptr || state->helper_ctx == nullptr) {
        return;
    }
    const auto* ctx = static_cast<const RuntimeCtx*>(state->helper_ctx);
    state->pc = guest_pc;
    state->exit_reason = static_cast<std::uint32_t>(ExitReason::None);
    Tier0Interp interp(ctx->mem, ctx->svc_cb, ctx->svc_ctx);
    (void)interp.step(*state);
}

std::uint32_t Tier1Jit::exec_svc_helper(Arm64CpuState* state,
                                        std::uint32_t imm,
                                        std::uint64_t next_pc) {
    if (state == nullptr) {
        return 0;
    }
    state->pc = next_pc;
    state->svc_imm = imm;
    const auto* ctx = static_cast<const RuntimeCtx*>(state->helper_ctx);
    if (ctx == nullptr || ctx->svc_cb == nullptr) {
        state->exit_reason = static_cast<std::uint32_t>(ExitReason::Svc);
        return 0;
    }
    const bool cont = ctx->svc_cb(*state, imm, ctx->svc_ctx);
    if (!cont) {
        state->exit_reason = static_cast<std::uint32_t>(ExitReason::Svc);
        return 0;
    }
    state->exit_reason = static_cast<std::uint32_t>(ExitReason::None);
    return 1;
}

void Tier1Jit::emit_exit_trampoline(X64Assembler& as, ExitReason reason) {
    as.mov32_mem_imm(MemOp::base_disp(Reg64::Rbp, kOffExitReason),
                     static_cast<std::int32_t>(reason));
    as.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(&winxnu_jit_exit));
    as.jmp(Reg64::Rax);
}

void Tier1Jit::emit_ibtc_dispatch(X64Assembler& as) {
    // Expects target guest PC in [rbp + kOffPc] and RAX = target guest PC.
    Label miss;
    as.mov(Reg64::Rcx, MemOp::base_disp(Reg64::Rbp, kOffIbtc));
    as.test(Reg64::Rcx, Reg64::Rcx);
    as.jcc(Cond::E, miss);

    // hash = ((guest_pc >> 2) ^ (guest_pc >> 15)) & kIbtcMask
    as.mov(Reg64::Rdx, Reg64::Rax);
    as.shr(Reg64::Rdx, 2);
    as.mov(Reg64::R8, Reg64::Rax);
    as.shr(Reg64::R8, 15);
    as.xor_(Reg64::Rdx, Reg64::R8);
    as.and_(Reg64::Rdx, static_cast<std::int32_t>(kIbtcMask));
    as.shl(Reg64::Rdx, 4); // * sizeof(IbtcEntry) (16)
    as.add(Reg64::Rcx, Reg64::Rdx);

    as.cmp(MemOp::base_disp(Reg64::Rcx, 0), Reg64::Rax);
    as.jcc(Cond::NE, miss);
    as.mov(Reg64::Rdx, MemOp::base_disp(Reg64::Rcx, 8));
    as.test(Reg64::Rdx, Reg64::Rdx);
    as.jcc(Cond::E, miss);
    as.jmp(Reg64::Rdx);

    as.bind(miss);
    emit_exit_trampoline(as, ExitReason::IndirectBranch);
}

void Tier1Jit::emit_ras_return_dispatch(X64Assembler& as) {
    // Expects target guest PC in RAX and [rbp + kOffPc].
    Label ras_miss;
    as.mov32(Reg64::Rcx, MemOp::base_disp(Reg64::Rbp, kOffRasTop));
    as.test32(Reg64::Rcx, Reg64::Rcx);
    as.jcc(Cond::E, ras_miss);
    as.dec(Reg64::Rcx);
    as.and_(Reg64::Rcx, static_cast<std::int32_t>(kRasDepth - 1));
    as.mov(Reg64::Rdx, Reg64::Rcx);
    as.shl(Reg64::Rdx, 4); // * sizeof(RasEntry) (16)
    as.add(Reg64::Rdx, Reg64::Rbp);
    as.cmp(MemOp::base_disp(Reg64::Rdx, kOffRas), Reg64::Rax);
    as.jcc(Cond::NE, ras_miss);
    as.mov(Reg64::R8, MemOp::base_disp(Reg64::Rdx, kOffRas + 8));
    as.test(Reg64::R8, Reg64::R8);
    as.jcc(Cond::E, ras_miss);
    as.mov32(MemOp::base_disp(Reg64::Rbp, kOffRasTop), Reg64::Rcx);
    as.jmp(Reg64::R8);

    as.bind(ras_miss);
    emit_ibtc_dispatch(as);
}

TranslatedBlock* Tier1Jit::compile_block(std::uint64_t guest_pc) {
    if (TranslatedBlock* existing = cache_.lookup_block(guest_pc); existing != nullptr) {
        return existing;
    }

    X64Assembler as;
    as.reserve(1024);
    LocalRegCache rc(as);
    std::vector<PcMapEntry> pc_map;
    pc_map.reserve(16);

    std::uint64_t pc = guest_pc;
    std::size_t insn_count = 0;
    bool terminated = false;

    while (insn_count < kMaxBlockInsns && !terminated) {
        std::uint32_t raw = 0;
        if (!rt_ctx_.mem.read(pc, &raw, sizeof(raw))) {
            rc.flush_all();
            as.mov64_imm(Reg64::Rax, pc);
            as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
            emit_exit_trampoline(as, ExitReason::Fault);
            terminated = true;
            break;
        }

        pc_map.push_back(PcMapEntry{static_cast<std::uint32_t>(as.size()), pc});
        const DecodedInsn insn = decode_arm64(raw);
        const std::uint64_t next_pc = pc + 4;
        const bool sf = insn.sf != 0;

        switch (insn.op) {
        case Arm64Op::NOP:
        case Arm64Op::HINT:
        case Arm64Op::YIELD:
        case Arm64Op::SEV:
        case Arm64Op::SEVL:
        case Arm64Op::ISB:
        case Arm64Op::WFE:
        case Arm64Op::WFI:
            break;

        case Arm64Op::DMB:
        case Arm64Op::DSB:
            as.mfence();
            break;

        case Arm64Op::ADR: {
            const std::uint64_t val = pc + static_cast<std::uint64_t>(insn.imm);
            as.mov64_imm(Reg64::Rax, val);
            write_guest_gpr_or_zr(rc, as, insn.rd, Reg64::Rax, true);
            break;
        }

        case Arm64Op::ADRP: {
            const std::uint64_t page = (pc & ~0xFFFULL) + static_cast<std::uint64_t>(insn.imm);
            as.mov64_imm(Reg64::Rax, page);
            write_guest_gpr_or_zr(rc, as, insn.rd, Reg64::Rax, true);
            break;
        }

        case Arm64Op::MOVZ: {
            const std::uint64_t shift = static_cast<std::uint64_t>(insn.hw) * 16u;
            const std::uint64_t val = (static_cast<std::uint64_t>(insn.imm) & 0xFFFFULL) << shift;
            as.mov64_imm(Reg64::Rax, sf ? val : (val & 0xFFFFFFFFULL));
            write_guest_gpr_or_zr(rc, as, insn.rd, Reg64::Rax, sf);
            break;
        }

        case Arm64Op::MOVN: {
            const std::uint64_t shift = static_cast<std::uint64_t>(insn.hw) * 16u;
            const std::uint64_t val = ~((static_cast<std::uint64_t>(insn.imm) & 0xFFFFULL) << shift);
            as.mov64_imm(Reg64::Rax, sf ? val : (val & 0xFFFFFFFFULL));
            write_guest_gpr_or_zr(rc, as, insn.rd, Reg64::Rax, sf);
            break;
        }

        case Arm64Op::MOVK: {
            const std::uint64_t shift = static_cast<std::uint64_t>(insn.hw) * 16u;
            const std::uint64_t mask = ~(0xFFFFULL << shift);
            const std::uint64_t bits = (static_cast<std::uint64_t>(insn.imm) & 0xFFFFULL) << shift;
            read_guest_gpr_or_zr(rc, as, insn.rd, Reg64::Rax);
            as.mov64_imm(Reg64::Rcx, mask);
            as.and_(Reg64::Rax, Reg64::Rcx);
            as.mov64_imm(Reg64::Rcx, bits);
            as.or_(Reg64::Rax, Reg64::Rcx);
            write_guest_gpr_or_zr(rc, as, insn.rd, Reg64::Rax, sf);
            break;
        }

        case Arm64Op::ADD_IMM:
        case Arm64Op::ADDS_IMM: {
            const std::uint64_t imm = static_cast<std::uint64_t>(insn.imm);
            read_guest_gpr_or_sp(rc, as, insn.rn, Reg64::Rax);
            as.mov64_imm(Reg64::Rcx, imm);
            if (sf) {
                as.add(Reg64::Rax, Reg64::Rcx);
            } else {
                as.add32(Reg64::Rax, Reg64::Rcx);
            }
            if (insn.set_flags) {
                emit_capture_nzcv_add(as, Reg64::Rcx, Reg64::Rdx);
                write_guest_gpr_or_zr(rc, as, insn.rd, Reg64::Rax, sf);
            } else {
                write_guest_gpr_or_sp(rc, as, insn.rd, Reg64::Rax, sf);
            }
            break;
        }

        case Arm64Op::SUB_IMM:
        case Arm64Op::SUBS_IMM: {
            const std::uint64_t imm = static_cast<std::uint64_t>(insn.imm);
            read_guest_gpr_or_sp(rc, as, insn.rn, Reg64::Rax);
            as.mov64_imm(Reg64::Rcx, imm);
            if (sf) {
                as.sub(Reg64::Rax, Reg64::Rcx);
            } else {
                as.sub32(Reg64::Rax, Reg64::Rcx);
            }
            if (insn.set_flags) {
                emit_capture_nzcv_sub(as, Reg64::Rcx, Reg64::Rdx);
                write_guest_gpr_or_zr(rc, as, insn.rd, Reg64::Rax, sf);
            } else {
                write_guest_gpr_or_sp(rc, as, insn.rd, Reg64::Rax, sf);
            }
            break;
        }

        case Arm64Op::AND_IMM:
        case Arm64Op::ANDS_IMM:
        case Arm64Op::ORR_IMM:
        case Arm64Op::EOR_IMM: {
            const std::uint64_t imm = decode_bitmask_imm(insn.sf, insn.n_bit, insn.immr, insn.imms);
            read_guest_gpr_or_zr(rc, as, insn.rn, Reg64::Rax);
            as.mov64_imm(Reg64::Rcx, imm);
            if (insn.op == Arm64Op::AND_IMM || insn.op == Arm64Op::ANDS_IMM) {
                if (sf) { as.and_(Reg64::Rax, Reg64::Rcx); } else { as.and32(Reg64::Rax, Reg64::Rcx); }
            } else if (insn.op == Arm64Op::ORR_IMM) {
                if (sf) { as.or_(Reg64::Rax, Reg64::Rcx); } else { as.or32(Reg64::Rax, Reg64::Rcx); }
            } else {
                if (sf) { as.xor_(Reg64::Rax, Reg64::Rcx); } else { as.xor32(Reg64::Rax, Reg64::Rcx); }
            }
            if (insn.set_flags) {
                emit_capture_nzcv_logic(as, Reg64::Rcx);
                write_guest_gpr_or_zr(rc, as, insn.rd, Reg64::Rax, sf);
            } else {
                write_guest_gpr_or_sp(rc, as, insn.rd, Reg64::Rax, sf);
            }
            break;
        }

        case Arm64Op::ADD_REG:
        case Arm64Op::ADDS_REG:
        case Arm64Op::SUB_REG:
        case Arm64Op::SUBS_REG:
        case Arm64Op::AND_REG:
        case Arm64Op::ORR_REG:
        case Arm64Op::EOR_REG:
        case Arm64Op::ANDS_REG: {
            if (insn.shift_amt != 0) {
                // Delegate shifted register ops to exact helper for guaranteed bit parity.
                rc.invalidate_all();
                emit_call_exact_insn_helper(as, &Tier1Jit::exec_exact_helper, raw, pc);
                break;
            }
            read_guest_gpr_or_zr(rc, as, insn.rn, Reg64::Rax);
            read_guest_gpr_or_zr(rc, as, insn.rm, Reg64::Rcx);
            if (insn.op == Arm64Op::ADD_REG || insn.op == Arm64Op::ADDS_REG) {
                if (sf) { as.add(Reg64::Rax, Reg64::Rcx); } else { as.add32(Reg64::Rax, Reg64::Rcx); }
                if (insn.set_flags) { emit_capture_nzcv_add(as, Reg64::Rcx, Reg64::Rdx); }
            } else if (insn.op == Arm64Op::SUB_REG || insn.op == Arm64Op::SUBS_REG) {
                if (sf) { as.sub(Reg64::Rax, Reg64::Rcx); } else { as.sub32(Reg64::Rax, Reg64::Rcx); }
                if (insn.set_flags) { emit_capture_nzcv_sub(as, Reg64::Rcx, Reg64::Rdx); }
            } else if (insn.op == Arm64Op::AND_REG || insn.op == Arm64Op::ANDS_REG) {
                if (sf) { as.and_(Reg64::Rax, Reg64::Rcx); } else { as.and32(Reg64::Rax, Reg64::Rcx); }
                if (insn.set_flags) { emit_capture_nzcv_logic(as, Reg64::Rcx); }
            } else if (insn.op == Arm64Op::ORR_REG) {
                if (sf) { as.or_(Reg64::Rax, Reg64::Rcx); } else { as.or32(Reg64::Rax, Reg64::Rcx); }
            } else {
                if (sf) { as.xor_(Reg64::Rax, Reg64::Rcx); } else { as.xor32(Reg64::Rax, Reg64::Rcx); }
            }
            write_guest_gpr_or_zr(rc, as, insn.rd, Reg64::Rax, sf);
            break;
        }

        case Arm64Op::B: {
            const std::uint64_t target = pc + static_cast<std::uint64_t>(insn.imm);
            rc.flush_all();
            as.mov64_imm(Reg64::Rax, target);
            as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
            emit_exit_trampoline(as, ExitReason::DirectBranch);
            terminated = true;
            break;
        }

        case Arm64Op::BL: {
            const std::uint64_t target = pc + static_cast<std::uint64_t>(insn.imm);
            as.mov64_imm(Reg64::Rax, next_pc);
            write_guest_gpr_or_zr(rc, as, 30, Reg64::Rax, true);
            rc.flush_all();
            // Push return PC onto 16-entry inline RAS (host_code = nullptr until linked).
            as.mov32(Reg64::Rcx, MemOp::base_disp(Reg64::Rbp, kOffRasTop));
            as.and_(Reg64::Rcx, static_cast<std::int32_t>(kRasDepth - 1));
            as.mov(Reg64::Rdx, Reg64::Rcx);
            as.shl(Reg64::Rdx, 4);
            as.add(Reg64::Rdx, Reg64::Rbp);
            as.mov(MemOp::base_disp(Reg64::Rdx, kOffRas), Reg64::Rax);
            as.mov_mem_imm32(MemOp::base_disp(Reg64::Rdx, kOffRas + 8), 0);
            as.inc(Reg64::Rcx);
            as.and_(Reg64::Rcx, static_cast<std::int32_t>(kRasDepth - 1));
            as.mov32(MemOp::base_disp(Reg64::Rbp, kOffRasTop), Reg64::Rcx);

            as.mov64_imm(Reg64::Rax, target);
            as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
            emit_exit_trampoline(as, ExitReason::DirectBranch);
            terminated = true;
            break;
        }

        case Arm64Op::B_COND: {
            const std::uint64_t target = pc + static_cast<std::uint64_t>(insn.imm);
            Label taken;
            rc.flush_all();
            emit_branch_if_arm64_cond(as, insn.cond, taken, Reg64::Rax);
            as.mov64_imm(Reg64::Rax, next_pc);
            as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
            emit_exit_trampoline(as, ExitReason::DirectBranch);
            as.bind(taken);
            as.mov64_imm(Reg64::Rax, target);
            as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
            emit_exit_trampoline(as, ExitReason::DirectBranch);
            terminated = true;
            break;
        }

        case Arm64Op::CBZ:
        case Arm64Op::CBNZ: {
            const std::uint64_t target = pc + static_cast<std::uint64_t>(insn.imm);
            Label taken;
            read_guest_gpr_or_zr(rc, as, insn.rt, Reg64::Rax);
            rc.flush_all();
            if (sf) {
                as.test(Reg64::Rax, Reg64::Rax);
            } else {
                as.test32(Reg64::Rax, Reg64::Rax);
            }
            as.jcc(insn.op == Arm64Op::CBZ ? Cond::E : Cond::NE, taken);
            as.mov64_imm(Reg64::Rax, next_pc);
            as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
            emit_exit_trampoline(as, ExitReason::DirectBranch);
            as.bind(taken);
            as.mov64_imm(Reg64::Rax, target);
            as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
            emit_exit_trampoline(as, ExitReason::DirectBranch);
            terminated = true;
            break;
        }

        case Arm64Op::TBZ:
        case Arm64Op::TBNZ: {
            const std::uint64_t target = pc + static_cast<std::uint64_t>(insn.imm);
            const std::uint64_t bit = 1ULL << (static_cast<unsigned>(insn.shift_amt) & 63u);
            Label taken;
            read_guest_gpr_or_zr(rc, as, insn.rt, Reg64::Rax);
            rc.flush_all();
            as.mov64_imm(Reg64::Rcx, bit);
            as.test(Reg64::Rax, Reg64::Rcx);
            as.jcc(insn.op == Arm64Op::TBZ ? Cond::E : Cond::NE, taken);
            as.mov64_imm(Reg64::Rax, next_pc);
            as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
            emit_exit_trampoline(as, ExitReason::DirectBranch);
            as.bind(taken);
            as.mov64_imm(Reg64::Rax, target);
            as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
            emit_exit_trampoline(as, ExitReason::DirectBranch);
            terminated = true;
            break;
        }

        case Arm64Op::BR: {
            read_guest_gpr_or_zr(rc, as, insn.rn, Reg64::Rax);
            rc.flush_all();
            as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
            emit_ibtc_dispatch(as);
            terminated = true;
            break;
        }

        case Arm64Op::BLR: {
            read_guest_gpr_or_zr(rc, as, insn.rn, Reg64::Rax);
            as.mov64_imm(Reg64::Rcx, next_pc);
            write_guest_gpr_or_zr(rc, as, 30, Reg64::Rcx, true);
            rc.flush_all();
            as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
            emit_ibtc_dispatch(as);
            terminated = true;
            break;
        }

        case Arm64Op::RET: {
            read_guest_gpr_or_zr(rc, as, insn.rn, Reg64::Rax);
            rc.flush_all();
            as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
            emit_ras_return_dispatch(as);
            terminated = true;
            break;
        }

        case Arm64Op::SVC: {
            rc.invalidate_all();
            as.mov(Reg64::Rcx, Reg64::Rbp);
            as.mov32_imm(Reg64::Rdx, static_cast<std::uint32_t>(insn.imm));
            as.mov64_imm(Reg64::R8, next_pc);
            as.mov64_imm(Reg64::R11, reinterpret_cast<std::uint64_t>(&winxnu_jit_call_c_helper));
            as.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(&Tier1Jit::exec_svc_helper));
            as.call(Reg64::R11);
            Label cont;
            as.test32(Reg64::Rax, Reg64::Rax);
            as.jcc(Cond::NE, cont);
            as.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(&winxnu_jit_exit));
            as.jmp(Reg64::Rax);
            as.bind(cont);
            emit_exit_trampoline(as, ExitReason::BlockEnd);
            terminated = true;
            break;
        }

        case Arm64Op::BRK:
        case Arm64Op::HLT:
            rc.invalidate_all();
            emit_call_exact_insn_helper(as, &Tier1Jit::exec_exact_helper, raw, pc);
            as.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(&winxnu_jit_exit));
            as.jmp(Reg64::Rax);
            terminated = true;
            break;

        default:
            if (is_fp_neon_crypto(insn.op)) {
                rc.invalidate_all();
                (void)emit_neon_or_fp_insn(as, insn, pc, features_, &Tier1Jit::exec_exact_helper);
                break;
            }
            // Exact Tier 0 single-instruction helper for loads/stores/atomics/bitfields/mul/div/PAC/MRS/MSR.
            rc.invalidate_all();
            emit_call_exact_insn_helper(as, &Tier1Jit::exec_exact_helper, raw, pc);
            if (is_block_terminator(insn.op)) {
                as.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(&winxnu_jit_exit));
                as.jmp(Reg64::Rax);
                terminated = true;
            }
            break;
        }

        pc = next_pc;
        ++insn_count;
    }

    if (!terminated) {
        rc.flush_all();
        as.mov64_imm(Reg64::Rax, pc);
        as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
        emit_exit_trampoline(as, ExitReason::BlockEnd);
    }

    const std::uint32_t guest_size = static_cast<std::uint32_t>(pc - guest_pc);
    return cache_.publish_block(guest_pc, guest_size, as.data(), as.size(), std::move(pc_map), 1);
}

ExitReason Tier1Jit::run_one_block(Arm64CpuState& state) {
    state.helper_ctx = &rt_ctx_;
    if (state.ibtc_table == nullptr) {
        state.ibtc_table = ibtc_;
    }
    TranslatedBlock* blk = compile_block(state.pc);
    if (blk == nullptr || blk->host_code == nullptr) {
        state.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault);
        return ExitReason::Fault;
    }
    ++blk->hit_count;
    const std::uint32_t reason_raw = winxnu_jit_enter(&state, blk->host_code);
    const auto reason = static_cast<ExitReason>(reason_raw);
    if (reason == ExitReason::IndirectBranch && ibtc_ != nullptr) {
        if (TranslatedBlock* target = compile_block(state.pc);
            target != nullptr && target->host_code != nullptr) {
            CodeCache::ibtc_insert(ibtc_, state.pc, target->host_code);
        }
    }
    return reason;
}

std::uint64_t Tier1Jit::run(Arm64CpuState& state, std::uint64_t max_blocks) {
    std::uint64_t executed = 0;
    while (executed < max_blocks) {
        const ExitReason reason = run_one_block(state);
        ++executed;
        if (reason == ExitReason::BlockEnd ||
            reason == ExitReason::DirectBranch ||
            reason == ExitReason::IndirectBranch) {
            continue;
        }
        break;
    }
    return executed;
}

std::size_t Tier1Jit::invalidate_range(std::uint64_t start, std::uint64_t length) noexcept {
    if (ibtc_ != nullptr) {
        CodeCache::clear_ibtc(ibtc_);
    }
    return cache_.invalidate_guest_range(start, length);
}

} // namespace winxnu::jit
