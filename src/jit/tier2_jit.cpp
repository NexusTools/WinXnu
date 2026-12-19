// SPDX-License-Identifier: GPL-3.0-or-later
#include "jit/tier2_jit.h"

#include "jit/flags.h"
#include "jit/neon_x64.h"

#include <algorithm>
#include <cstddef>
#include <unordered_map>
#include <vector>

extern "C" std::uint32_t winxnu_jit_enter(winxnu::jit::Arm64CpuState* state, void* host_entry);
extern "C" void winxnu_jit_exit();
extern "C" void winxnu_jit_call_c_helper();

namespace winxnu::jit {

namespace {

constexpr std::int32_t kOffPc = static_cast<std::int32_t>(offsetof(Arm64CpuState, pc));
constexpr std::int32_t kOffExitReason = static_cast<std::int32_t>(offsetof(Arm64CpuState, exit_reason));
constexpr std::int32_t kOffSvcImm = static_cast<std::int32_t>(offsetof(Arm64CpuState, svc_imm));
constexpr std::int32_t kOffNzcv = static_cast<std::int32_t>(offsetof(Arm64CpuState, nzcv));

std::vector<LiveInterval> build_live_intervals(const IrFunction& fn) {
    std::unordered_map<std::uint32_t, std::size_t> map;
    std::vector<LiveInterval> out;
    auto touch = [&](std::uint32_t id, std::uint32_t pos) {
        if (id == 0) {
            return;
        }
        auto it = map.find(id);
        if (it == map.end()) {
            map.emplace(id, out.size());
            out.push_back(LiveInterval{id, pos, pos, Reg64::None, -1});
        } else {
            out[it->second].end = std::max(out[it->second].end, pos);
        }
    };

    std::uint32_t pos = 0;
    for (const auto& blk : fn.blocks) {
        for (const auto& inst : blk.insts) {
            if (inst.dead || inst.op == IrOp::Nop) {
                continue;
            }
            touch(inst.id, pos);
            touch(inst.src0, pos);
            touch(inst.src1, pos);
            touch(inst.src2, pos);
            ++pos;
        }
    }
    return out;
}

void emit_exit_with_frame(X64Assembler& as, std::int32_t frame_bytes, ExitReason reason) {
    as.mov32_mem_imm(MemOp::base_disp(Reg64::Rbp, kOffExitReason),
                     static_cast<std::int32_t>(reason));
    if (frame_bytes > 0) {
        as.add(Reg64::Rsp, frame_bytes);
    }
    as.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(&winxnu_jit_exit));
    as.jmp(Reg64::Rax);
}

void emit_exit_keep_reason(X64Assembler& as, std::int32_t frame_bytes) {
    if (frame_bytes > 0) {
        as.add(Reg64::Rsp, frame_bytes);
    }
    as.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(&winxnu_jit_exit));
    as.jmp(Reg64::Rax);
}

} // namespace

Tier2Jit::Tier2Jit(InterpMemory mem,
                   SvcCallback svc_cb,
                   void* svc_ctx,
                   std::size_t slab_size)
    : cache_(slab_size),
      tier1_(mem, svc_cb, svc_ctx, slab_size) {
    rt_ctx_.mem = mem;
    rt_ctx_.svc_cb = svc_cb;
    rt_ctx_.svc_ctx = svc_ctx;
    ibtc_ = CodeCache::allocate_ibtc();
}

Tier2Jit::~Tier2Jit() {
    CodeCache::free_ibtc(ibtc_);
    ibtc_ = nullptr;
}

void Tier2Jit::exec_exact_helper(Arm64CpuState* state,
                                 std::uint32_t raw_insn,
                                 std::uint64_t guest_pc) {
    (void)raw_insn;
    if (state == nullptr || state->helper_ctx == nullptr) {
        return;
    }
    const auto* ctx = static_cast<const Tier1Jit::RuntimeCtx*>(state->helper_ctx);
    state->pc = guest_pc;
    state->exit_reason = static_cast<std::uint32_t>(ExitReason::None);
    Tier0Interp interp(ctx->mem, ctx->svc_cb, ctx->svc_ctx);
    (void)interp.step(*state);
}

std::uint32_t Tier2Jit::exec_svc_helper(Arm64CpuState* state,
                                        std::uint32_t imm,
                                        std::uint64_t next_pc) {
    if (state == nullptr) {
        return 0;
    }
    state->pc = next_pc;
    state->svc_imm = imm;
    const auto* ctx = static_cast<const Tier1Jit::RuntimeCtx*>(state->helper_ctx);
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

bool Tier2Jit::exec_load_mem_helper(Arm64CpuState* state,
                                    std::uint64_t addr,
                                    std::uint64_t size,
                                    std::uint64_t* out_val) {
    if (state == nullptr || state->helper_ctx == nullptr || out_val == nullptr) {
        return false;
    }
    const auto* ctx = static_cast<const Tier1Jit::RuntimeCtx*>(state->helper_ctx);
    std::uint64_t tmp = 0;
    const bool ok = ctx->mem.read(addr, &tmp, static_cast<std::size_t>(size));
    *out_val = tmp;
    return ok;
}

bool Tier2Jit::exec_store_mem_helper(Arm64CpuState* state,
                                     std::uint64_t addr,
                                     std::uint64_t size,
                                     std::uint64_t val) {
    if (state == nullptr || state->helper_ctx == nullptr) {
        return false;
    }
    const auto* ctx = static_cast<const Tier1Jit::RuntimeCtx*>(state->helper_ctx);
    return ctx->mem.write(addr, &val, static_cast<std::size_t>(size));
}

TranslatedBlock* Tier2Jit::compile_region(std::uint64_t guest_pc, OptStats* out_stats) {
    if (TranslatedBlock* existing = cache_.lookup_block(guest_pc); existing != nullptr) {
        return existing;
    }

    IrFunction fn = lift_region_to_ir(guest_pc, rt_ctx_.mem);
    last_stats_ = optimize_ir(fn);
    if (out_stats != nullptr) {
        *out_stats = last_stats_;
    }

    const std::vector<LiveInterval> intervals = build_live_intervals(fn);
    const RegAllocPlan plan = run_linear_scan(intervals);

    // Every IR value gets a dedicated 8-byte slot in the stack frame (simple, spill-safe,
    // position-independent across AOT save/load).
    const std::size_t max_val_slots = static_cast<std::size_t>(fn.next_val_id) + 1u;
    const std::int32_t frame_bytes = static_cast<std::int32_t>(
        ((max_val_slots * 8u + 15u) & ~std::size_t{15u}) + 16u);
    (void)plan;

    X64Assembler as;
    as.reserve(2048);
    as.sub(Reg64::Rsp, frame_bytes);

    auto slot_mem = [](std::uint32_t id) -> MemOp {
        return MemOp::base_disp(Reg64::Rsp, static_cast<std::int32_t>(id * 8u));
    };

    auto load_val = [&](std::uint32_t id, Reg64 dst) {
        if (id == 0) {
            as.xor32(dst, dst);
        } else {
            as.mov(dst, slot_mem(id));
        }
    };

    auto store_val = [&](std::uint32_t id, Reg64 src, bool is_32) {
        if (id == 0) {
            return;
        }
        if (is_32) {
            as.mov32(src, src);
        }
        as.mov(slot_mem(id), src);
    };

    std::vector<PcMapEntry> pc_map;
    std::vector<Label> block_labels(fn.blocks.size());
    std::unordered_map<std::uint64_t, std::size_t> pc_to_blk;
    for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
        pc_to_blk.emplace(fn.blocks[bi].start_pc, bi);
    }

    std::uint64_t last_end_pc = guest_pc;
    for (std::size_t bi = 0; bi < fn.blocks.size(); ++bi) {
        const auto& blk = fn.blocks[bi];
        as.bind(block_labels[bi]);
        last_end_pc = blk.end_pc;

        for (const auto& inst : blk.insts) {
            if (inst.dead || inst.op == IrOp::Nop) {
                continue;
            }
            if (inst.guest_pc != 0) {
                pc_map.push_back(PcMapEntry{static_cast<std::uint32_t>(as.size()), inst.guest_pc});
            }
            const bool is_32 = (inst.width == 32);

            switch (inst.op) {
            case IrOp::Const64:
            case IrOp::FoldedAdrpAdd:
                as.mov64_imm(Reg64::Rax, is_32 ? (inst.imm & 0xFFFFFFFFULL) : inst.imm);
                store_val(inst.id, Reg64::Rax, is_32);
                break;

            case IrOp::LoadGuestGpr:
                as.mov(Reg64::Rax, MemOp::base_disp(Reg64::Rbp, LocalRegCache::guest_reg_offset(inst.guest_reg)));
                store_val(inst.id, Reg64::Rax, is_32);
                break;

            case IrOp::StoreGuestGpr:
                if (inst.guest_reg <= 31) {
                    load_val(inst.src0, Reg64::Rax);
                    if (is_32) {
                        as.mov32(Reg64::Rax, Reg64::Rax);
                    }
                    as.mov(MemOp::base_disp(Reg64::Rbp, LocalRegCache::guest_reg_offset(inst.guest_reg)), Reg64::Rax);
                }
                break;

            case IrOp::Add:
            case IrOp::AddS:
                load_val(inst.src0, Reg64::Rax);
                load_val(inst.src1, Reg64::Rcx);
                if (is_32) { as.add32(Reg64::Rax, Reg64::Rcx); } else { as.add(Reg64::Rax, Reg64::Rcx); }
                if (inst.op == IrOp::AddS && inst.flags_live) {
                    emit_capture_nzcv_add(as, Reg64::Rcx, Reg64::Rdx);
                }
                store_val(inst.id, Reg64::Rax, is_32);
                break;

            case IrOp::Sub:
            case IrOp::SubS:
                load_val(inst.src0, Reg64::Rax);
                load_val(inst.src1, Reg64::Rcx);
                if (is_32) { as.sub32(Reg64::Rax, Reg64::Rcx); } else { as.sub(Reg64::Rax, Reg64::Rcx); }
                if (inst.op == IrOp::SubS && inst.flags_live) {
                    emit_capture_nzcv_sub(as, Reg64::Rcx, Reg64::Rdx);
                }
                store_val(inst.id, Reg64::Rax, is_32);
                break;

            case IrOp::Mul:
                load_val(inst.src0, Reg64::Rax);
                load_val(inst.src1, Reg64::Rcx);
                as.imul(Reg64::Rax, Reg64::Rcx);
                store_val(inst.id, Reg64::Rax, is_32);
                break;

            case IrOp::UDiv: {
                Label zero_div;
                Label done;
                load_val(inst.src1, Reg64::Rcx);
                if (is_32) { as.test32(Reg64::Rcx, Reg64::Rcx); } else { as.test(Reg64::Rcx, Reg64::Rcx); }
                as.jcc(Cond::E, zero_div);
                load_val(inst.src0, Reg64::Rax);
                as.xor32(Reg64::Rdx, Reg64::Rdx);
                if (is_32) { as.div32(Reg64::Rcx); } else { as.div(Reg64::Rcx); }
                as.jmp(done);
                as.bind(zero_div);
                as.xor32(Reg64::Rax, Reg64::Rax);
                as.bind(done);
                store_val(inst.id, Reg64::Rax, is_32);
                break;
            }

            case IrOp::SDiv: {
                Label zero_div;
                Label not_overflow;
                Label done;
                load_val(inst.src1, Reg64::Rcx);
                if (is_32) { as.test32(Reg64::Rcx, Reg64::Rcx); } else { as.test(Reg64::Rcx, Reg64::Rcx); }
                as.jcc(Cond::E, zero_div);
                load_val(inst.src0, Reg64::Rax);
                // Guard ARM64 INT_MIN / -1 -> INT_MIN (x86-64 idiv raises #DE).
                if (is_32) {
                    as.cmp32(Reg64::Rcx, -1);
                    as.jcc(Cond::NE, not_overflow);
                    as.cmp32(Reg64::Rax, static_cast<std::int32_t>(0x80000000u));
                    as.jcc(Cond::E, done);
                    as.bind(not_overflow);
                    as.cdq();
                    as.idiv32(Reg64::Rcx);
                } else {
                    as.cmp(Reg64::Rcx, -1);
                    as.jcc(Cond::NE, not_overflow);
                    as.mov64_imm(Reg64::Rdx, 0x8000000000000000ULL);
                    as.cmp(Reg64::Rax, Reg64::Rdx);
                    as.jcc(Cond::E, done);
                    as.bind(not_overflow);
                    as.cqo();
                    as.idiv(Reg64::Rcx);
                }
                as.jmp(done);
                as.bind(zero_div);
                as.xor32(Reg64::Rax, Reg64::Rax);
                as.bind(done);
                store_val(inst.id, Reg64::Rax, is_32);
                break;
            }

            case IrOp::And:
                load_val(inst.src0, Reg64::Rax);
                load_val(inst.src1, Reg64::Rcx);
                if (is_32) { as.and32(Reg64::Rax, Reg64::Rcx); } else { as.and_(Reg64::Rax, Reg64::Rcx); }
                store_val(inst.id, Reg64::Rax, is_32);
                break;

            case IrOp::Or:
                load_val(inst.src0, Reg64::Rax);
                load_val(inst.src1, Reg64::Rcx);
                if (is_32) { as.or32(Reg64::Rax, Reg64::Rcx); } else { as.or_(Reg64::Rax, Reg64::Rcx); }
                store_val(inst.id, Reg64::Rax, is_32);
                break;

            case IrOp::Xor:
                load_val(inst.src0, Reg64::Rax);
                load_val(inst.src1, Reg64::Rcx);
                if (is_32) { as.xor32(Reg64::Rax, Reg64::Rcx); } else { as.xor_(Reg64::Rax, Reg64::Rcx); }
                store_val(inst.id, Reg64::Rax, is_32);
                break;

            case IrOp::Shl:
                load_val(inst.src0, Reg64::Rax);
                load_val(inst.src1, Reg64::Rcx);
                if (is_32) { as.mov32_imm(Reg64::Rdx, 31); as.and32(Reg64::Rcx, Reg64::Rdx); }
                as.shl_cl(Reg64::Rax);
                store_val(inst.id, Reg64::Rax, is_32);
                break;

            case IrOp::LShr:
                load_val(inst.src0, Reg64::Rax);
                load_val(inst.src1, Reg64::Rcx);
                if (is_32) { as.mov32(Reg64::Rax, Reg64::Rax); as.mov32_imm(Reg64::Rdx, 31); as.and32(Reg64::Rcx, Reg64::Rdx); }
                as.shr_cl(Reg64::Rax);
                store_val(inst.id, Reg64::Rax, is_32);
                break;

            case IrOp::AShr:
                load_val(inst.src0, Reg64::Rax);
                load_val(inst.src1, Reg64::Rcx);
                if (is_32) { as.movsxd(Reg64::Rax, Reg64::Rax); as.mov32_imm(Reg64::Rdx, 31); as.and32(Reg64::Rcx, Reg64::Rdx); }
                as.sar_cl(Reg64::Rax);
                store_val(inst.id, Reg64::Rax, is_32);
                break;

            case IrOp::Cmp:
                load_val(inst.src0, Reg64::Rax);
                load_val(inst.src1, Reg64::Rcx);
                if (is_32) { as.cmp32(Reg64::Rax, Reg64::Rcx); } else { as.cmp(Reg64::Rax, Reg64::Rcx); }
                emit_capture_nzcv_sub(as, Reg64::Rcx, Reg64::Rdx);
                break;

            case IrOp::Cmn:
                load_val(inst.src0, Reg64::Rax);
                load_val(inst.src1, Reg64::Rcx);
                if (is_32) { as.add32(Reg64::Rax, Reg64::Rcx); } else { as.add(Reg64::Rax, Reg64::Rcx); }
                emit_capture_nzcv_add(as, Reg64::Rcx, Reg64::Rdx);
                break;

            case IrOp::Tst:
                load_val(inst.src0, Reg64::Rax);
                load_val(inst.src1, Reg64::Rcx);
                if (is_32) { as.test32(Reg64::Rax, Reg64::Rcx); } else { as.test(Reg64::Rax, Reg64::Rcx); }
                emit_capture_nzcv_logic(as, Reg64::Rcx);
                break;

            case IrOp::Select: {
                emit_eval_arm64_cond(as, inst.cond, Reg64::Rdx, Reg64::Rax);
                load_val(inst.src0, Reg64::Rax); // true val
                load_val(inst.src1, Reg64::Rcx); // false val
                as.test32(Reg64::Rdx, Reg64::Rdx);
                as.cmovcc(Cond::E, Reg64::Rax, Reg64::Rcx);
                store_val(inst.id, Reg64::Rax, is_32);
                break;
            }

            case IrOp::LoadMem: {
                as.mov(Reg64::Rcx, Reg64::Rbp);
                load_val(inst.src0, Reg64::Rdx);
                if (inst.imm != 0) {
                    as.mov64_imm(Reg64::R10, inst.imm);
                    as.add(Reg64::Rdx, Reg64::R10);
                }
                as.mov32_imm(Reg64::R8, static_cast<std::uint32_t>(inst.width / 8));
                as.lea(Reg64::R9, slot_mem(inst.id));
                as.mov64_imm(Reg64::R11, reinterpret_cast<std::uint64_t>(&winxnu_jit_call_c_helper));
                as.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(&Tier2Jit::exec_load_mem_helper));
                as.call(Reg64::R11);
                break;
            }

            case IrOp::StoreMem: {
                as.mov(Reg64::Rcx, Reg64::Rbp);
                load_val(inst.src0, Reg64::Rdx);
                if (inst.imm != 0) {
                    as.mov64_imm(Reg64::R10, inst.imm);
                    as.add(Reg64::Rdx, Reg64::R10);
                }
                as.mov32_imm(Reg64::R8, static_cast<std::uint32_t>(inst.width / 8));
                load_val(inst.src1, Reg64::R9);
                as.mov64_imm(Reg64::R11, reinterpret_cast<std::uint64_t>(&winxnu_jit_call_c_helper));
                as.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(&Tier2Jit::exec_store_mem_helper));
                as.call(Reg64::R11);
                break;
            }

            case IrOp::AtomicCas:
                // Exact delegate for full ARM64 exclusive/acquire/release semantics.
                emit_call_exact_insn_helper(as, &Tier2Jit::exec_exact_helper, inst.raw_insn, inst.guest_pc);
                break;

            case IrOp::BranchUncond:
                as.mov64_imm(Reg64::Rax, inst.imm);
                as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
                emit_exit_with_frame(as, frame_bytes, ExitReason::DirectBranch);
                break;

            case IrOp::BranchCond: {
                Label taken;
                const std::uint64_t fallthrough =
                    inst.fallthrough_pc != 0 ? inst.fallthrough_pc : (inst.guest_pc + 4);
                emit_branch_if_arm64_cond(as, inst.cond, taken, Reg64::Rax);
                as.mov64_imm(Reg64::Rax, fallthrough);
                as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
                emit_exit_with_frame(as, frame_bytes, ExitReason::DirectBranch);
                as.bind(taken);
                as.mov64_imm(Reg64::Rax, inst.imm);
                as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
                emit_exit_with_frame(as, frame_bytes, ExitReason::DirectBranch);
                break;
            }

            case IrOp::Svc: {
                as.mov(Reg64::Rcx, Reg64::Rbp);
                as.mov32_imm(Reg64::Rdx, static_cast<std::uint32_t>(inst.imm));
                as.mov64_imm(Reg64::R8, inst.guest_pc + 4);
                as.mov64_imm(Reg64::R11, reinterpret_cast<std::uint64_t>(&winxnu_jit_call_c_helper));
                as.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(&Tier2Jit::exec_svc_helper));
                as.call(Reg64::R11);
                Label cont;
                as.test32(Reg64::Rax, Reg64::Rax);
                as.jcc(Cond::NE, cont);
                emit_exit_keep_reason(as, frame_bytes);
                as.bind(cont);
                emit_exit_with_frame(as, frame_bytes, ExitReason::BlockEnd);
                break;
            }

            case IrOp::FallbackInsn: {
                emit_call_exact_insn_helper(as, &Tier2Jit::exec_exact_helper, inst.raw_insn, inst.guest_pc);
                as.mov32(Reg64::Rax, MemOp::base_disp(Reg64::Rbp, kOffExitReason));
                Label keep_going;
                as.test32(Reg64::Rax, Reg64::Rax);
                as.jcc(Cond::E, keep_going);
                emit_exit_keep_reason(as, frame_bytes);
                as.bind(keep_going);
                break;
            }

            case IrOp::Nop:
                break;
            }
        }
    }

    (void)kOffSvcImm;
    (void)kOffNzcv;
    as.mov64_imm(Reg64::Rax, last_end_pc);
    as.mov(MemOp::base_disp(Reg64::Rbp, kOffPc), Reg64::Rax);
    emit_exit_with_frame(as, frame_bytes, ExitReason::BlockEnd);

    const std::uint32_t guest_size = static_cast<std::uint32_t>(last_end_pc > guest_pc ? last_end_pc - guest_pc : 4);
    return cache_.publish_block(guest_pc, guest_size, as.data(), as.size(), std::move(pc_map), 2);
}

std::uint64_t Tier2Jit::run_tier2(Arm64CpuState& state, std::uint64_t max_blocks) {
    state.helper_ctx = &rt_ctx_;
    if (state.ibtc_table == nullptr) {
        state.ibtc_table = ibtc_;
    }

    std::uint64_t executed = 0;
    while (executed < max_blocks) {
        TranslatedBlock* blk = compile_region(state.pc);
        if (blk == nullptr || blk->host_code == nullptr) {
            state.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault);
            break;
        }
        ++blk->hit_count;
        const auto reason = static_cast<ExitReason>(winxnu_jit_enter(&state, blk->host_code));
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

std::uint64_t Tier2Jit::run_tiered(Arm64CpuState& state, std::uint64_t max_blocks) {
    state.helper_ctx = &rt_ctx_;
    if (state.ibtc_table == nullptr) {
        state.ibtc_table = ibtc_;
    }

    std::uint64_t executed = 0;
    while (executed < max_blocks) {
        const std::uint64_t pc = state.pc;
        TranslatedBlock* t2 = cache_.lookup_block(pc);
        ExitReason reason = ExitReason::None;
        if (t2 != nullptr && t2->host_code != nullptr) {
            ++t2->hit_count;
            reason = static_cast<ExitReason>(winxnu_jit_enter(&state, t2->host_code));
        } else {
            reason = tier1_.run_one_block(state);
            const std::uint64_t hits = ++tier1_hits_[pc];
            if (hits >= kHotThreshold) {
                if (compile_region(pc) != nullptr) {
                    ++promoted_count_;
                }
            }
        }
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

std::size_t Tier2Jit::invalidate_range(std::uint64_t start, std::uint64_t length) noexcept {
    tier1_hits_.clear();
    if (ibtc_ != nullptr) {
        CodeCache::clear_ibtc(ibtc_);
    }
    (void)tier1_.invalidate_range(start, length);
    return cache_.invalidate_guest_range(start, length);
}

} // namespace winxnu::jit
