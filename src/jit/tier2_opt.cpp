// SPDX-License-Identifier: GPL-3.0-or-later
#include "jit/tier2_opt.h"

#include "jit/arm64_decode.h"

#include <unordered_map>
#include <unordered_set>

namespace winxnu::jit {
namespace {

struct ExprKey {
    IrOp op = IrOp::Nop;
    std::uint8_t width = 64;
    std::uint32_t src0 = 0;
    std::uint32_t src1 = 0;
    std::uint64_t imm = 0;

    bool operator==(const ExprKey& o) const noexcept {
        return op == o.op && width == o.width &&
               src0 == o.src0 && src1 == o.src1 && imm == o.imm;
    }
};

struct ExprKeyHash {
    std::size_t operator()(const ExprKey& k) const noexcept {
        std::size_t h = static_cast<std::size_t>(k.op);
        h ^= static_cast<std::size_t>(k.width) << 16;
        h ^= std::hash<std::uint32_t>{}(k.src0) * 0x9E3779B9U;
        h ^= std::hash<std::uint32_t>{}(k.src1) * 0x85EBCA6BU;
        h ^= std::hash<std::uint64_t>{}(k.imm) * 0xC2B2AE35U;
        return h;
    }
};

[[nodiscard]] bool is_pure_binop(IrOp op) noexcept {
    switch (op) {
        case IrOp::Add:
        case IrOp::Sub:
        case IrOp::Mul:
        case IrOp::And:
        case IrOp::Or:
        case IrOp::Xor:
        case IrOp::Shl:
        case IrOp::LShr:
        case IrOp::AShr:
        case IrOp::UDiv:
        case IrOp::SDiv:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] bool has_side_effect(IrOp op) noexcept {
    switch (op) {
        case IrOp::StoreGuestGpr:
        case IrOp::StoreMem:
        case IrOp::AtomicCas:
        case IrOp::BranchCond:
        case IrOp::BranchUncond:
        case IrOp::FallbackInsn:
        case IrOp::Svc:
            return true;
        default:
            return false;
    }
}

[[nodiscard]] bool sets_flags(IrOp op) noexcept {
    return op == IrOp::AddS || op == IrOp::SubS ||
           op == IrOp::Cmp || op == IrOp::Cmn || op == IrOp::Tst;
}

[[nodiscard]] bool reads_flags(IrOp op) noexcept {
    return op == IrOp::BranchCond || op == IrOp::Select || op == IrOp::FallbackInsn;
}

// Pass 1: ADRP + ADD folding -> FoldedAdrpAdd
void pass_fold_adrp_add(IrBlock& blk, OptStats& stats) {
    std::unordered_map<std::uint32_t, std::uint64_t> const_vals;
    for (auto& inst : blk.insts) {
        if (inst.dead) continue;
        if (inst.op == IrOp::Const64) {
            const_vals[inst.id] = inst.imm;
            continue;
        }
        if (inst.op == IrOp::Add) {
            const auto it0 = const_vals.find(inst.src0);
            const auto it1 = const_vals.find(inst.src1);
            if (it0 != const_vals.end() && it1 != const_vals.end()) {
                if ((it0->second & 0xFFFULL) == 0 && it0->second != 0 && it1->second < 0x1000ULL) {
                    inst.op = IrOp::FoldedAdrpAdd;
                    inst.imm = it0->second + it1->second;
                    inst.src0 = 0;
                    inst.src1 = 0;
                    const_vals[inst.id] = inst.imm;
                    ++stats.adrp_add_folded;
                }
            }
        }
    }
}

// Pass 2: Dead-flag elimination
void pass_dead_flags(IrBlock& blk, OptStats& stats) {
    bool flags_needed = true;
    for (auto it = blk.insts.rbegin(); it != blk.insts.rend(); ++it) {
        if (it->dead) continue;
        if (reads_flags(it->op)) {
            flags_needed = true;
            continue;
        }
        if (sets_flags(it->op)) {
            if (!flags_needed) {
                if (it->flags_live) {
                    it->flags_live = false;
                    ++stats.dead_flags_eliminated;
                }
            } else {
                flags_needed = false;
            }
        }
    }
}

// Pass 3: CMP + B.cc and CMP + CSEL fusion
void pass_fuse_cmp(IrBlock& blk, OptStats& stats) {
    std::size_t last_cmp = blk.insts.size();
    for (std::size_t i = 0; i < blk.insts.size(); ++i) {
        auto& inst = blk.insts[i];
        if (inst.dead) continue;
        if (inst.op == IrOp::Cmp || inst.op == IrOp::Cmn || inst.op == IrOp::Tst) {
            last_cmp = i;
            continue;
        }
        if (last_cmp < blk.insts.size()) {
            if (inst.op == IrOp::BranchCond) {
                inst.fused_cmp = true;
                inst.src2 = blk.insts[last_cmp].id;
                ++stats.cmp_branch_fused;
                last_cmp = blk.insts.size();
            } else if (inst.op == IrOp::Select) {
                inst.fused_cmp = true;
                inst.src2 = blk.insts[last_cmp].id;
                ++stats.cmp_csel_fused;
                last_cmp = blk.insts.size();
            } else if (sets_flags(inst.op) || inst.op == IrOp::FallbackInsn) {
                last_cmp = blk.insts.size();
            }
        }
    }
}

// Pass 4: LL/SC (LDXR/LDAXR ... STXR/STLXR) -> AtomicCas fusion
void pass_fuse_llsc_cas(IrBlock& blk, OptStats& stats) {
    for (std::size_t i = 0; i < blk.insts.size(); ++i) {
        auto& ld = blk.insts[i];
        if (ld.dead || ld.op != IrOp::FallbackInsn) continue;
        const DecodedInsn d_ld = decode_arm64(ld.raw_insn);
        if (d_ld.op != Arm64Op::LDAXR && d_ld.op != Arm64Op::LDXR) continue;

        for (std::size_t j = i + 1; j < blk.insts.size() && j <= i + 8; ++j) {
            auto& st = blk.insts[j];
            if (st.dead || st.op != IrOp::FallbackInsn) continue;
            const DecodedInsn d_st = decode_arm64(st.raw_insn);
            if ((d_st.op == Arm64Op::STLXR || d_st.op == Arm64Op::STXR) && d_st.rn == d_ld.rn) {
                ld.op = IrOp::AtomicCas;
                ld.guest_reg = d_ld.rt;
                ld.imm = d_ld.size;
                ld.src0 = d_ld.rn;
                ld.src1 = d_st.rt;
                st.dead = true;
                ++stats.llsc_cas_fused;
                break;
            }
        }
    }
}

// Pass 5: Constant folding + local GVN/CSE
void pass_const_fold_and_cse(IrBlock& blk, OptStats& stats) {
    std::unordered_map<std::uint32_t, std::uint64_t> const_vals;
    std::unordered_map<std::uint32_t, std::uint32_t> remap;
    std::unordered_map<ExprKey, std::uint32_t, ExprKeyHash> expr_table;

    auto resolve = [&](std::uint32_t id) -> std::uint32_t {
        while (true) {
            const auto it = remap.find(id);
            if (it == remap.end()) return id;
            id = it->second;
        }
    };

    for (auto& inst : blk.insts) {
        if (inst.dead) continue;
        inst.src0 = resolve(inst.src0);
        inst.src1 = resolve(inst.src1);
        inst.src2 = resolve(inst.src2);

        if (inst.op == IrOp::Const64) {
            const_vals[inst.id] = inst.imm;
            ExprKey key{IrOp::Const64, inst.width, 0, 0, inst.imm};
            if (const auto it = expr_table.find(key); it != expr_table.end()) {
                remap[inst.id] = it->second;
                inst.dead = true;
                ++stats.cse_eliminated;
            } else {
                expr_table[key] = inst.id;
            }
            continue;
        }

        if (is_pure_binop(inst.op)) {
            const auto c0 = const_vals.find(inst.src0);
            const auto c1 = const_vals.find(inst.src1);
            if (c0 != const_vals.end() && c1 != const_vals.end()) {
                const std::uint64_t a = c0->second;
                const std::uint64_t b = c1->second;
                bool folded = true;
                std::uint64_t res = 0;
                const bool is32 = (inst.width == 32);
                switch (inst.op) {
                    case IrOp::Add: res = a + b; break;
                    case IrOp::Sub: res = a - b; break;
                    case IrOp::Mul: res = a * b; break;
                    case IrOp::And: res = a & b; break;
                    case IrOp::Or: res = a | b; break;
                    case IrOp::Xor: res = a ^ b; break;
                    case IrOp::Shl:
                        res = is32 ? static_cast<std::uint64_t>(static_cast<std::uint32_t>(a) << (b & 31U))
                                   : (a << (b & 63U));
                        break;
                    case IrOp::LShr:
                        res = is32 ? static_cast<std::uint64_t>(static_cast<std::uint32_t>(a) >> (b & 31U))
                                   : (a >> (b & 63U));
                        break;
                    case IrOp::AShr:
                        res = is32 ? static_cast<std::uint64_t>(static_cast<std::uint32_t>(
                                         static_cast<std::int32_t>(static_cast<std::uint32_t>(a)) >> (b & 31U)))
                                   : static_cast<std::uint64_t>(static_cast<std::int64_t>(a) >> (b & 63U));
                        break;
                    case IrOp::UDiv:
                        res = is32 ? ((static_cast<std::uint32_t>(b) == 0) ? 0ULL
                                         : static_cast<std::uint64_t>(static_cast<std::uint32_t>(a) / static_cast<std::uint32_t>(b)))
                                   : ((b == 0) ? 0ULL : (a / b));
                        break;
                    case IrOp::SDiv:
                        if (is32) {
                            const auto sa = static_cast<std::int32_t>(static_cast<std::uint32_t>(a));
                            const auto sb = static_cast<std::int32_t>(static_cast<std::uint32_t>(b));
                            res = (sb == 0) ? 0ULL
                                : (sa == INT32_MIN && sb == -1) ? static_cast<std::uint64_t>(static_cast<std::uint32_t>(INT32_MIN))
                                : static_cast<std::uint64_t>(static_cast<std::uint32_t>(sa / sb));
                        } else {
                            const auto sa = static_cast<std::int64_t>(a);
                            const auto sb = static_cast<std::int64_t>(b);
                            res = (sb == 0) ? 0ULL
                                : (sa == INT64_MIN && sb == -1) ? static_cast<std::uint64_t>(INT64_MIN)
                                : static_cast<std::uint64_t>(sa / sb);
                        }
                        break;
                    default: folded = false; break;
                }
                if (folded) {
                    if (inst.width == 32) res &= 0xFFFF'FFFFULL;
                    inst.op = IrOp::Const64;
                    inst.src0 = 0;
                    inst.src1 = 0;
                    inst.imm = res;
                    const_vals[inst.id] = res;
                    ++stats.constants_folded;
                    continue;
                }
            }

            ExprKey key{inst.op, inst.width, inst.src0, inst.src1, 0};
            if (const auto it = expr_table.find(key); it != expr_table.end()) {
                remap[inst.id] = it->second;
                inst.dead = true;
                ++stats.cse_eliminated;
            } else {
                expr_table[key] = inst.id;
            }
        }
    }
}

// Pass 6: Dead code elimination (DCE)
void pass_dce(IrBlock& blk, OptStats& stats) {
    std::unordered_set<std::uint32_t> live;
    for (auto it = blk.insts.rbegin(); it != blk.insts.rend(); ++it) {
        if (it->dead) continue;
        const bool needed = has_side_effect(it->op) ||
                            (sets_flags(it->op) && it->flags_live) ||
                            live.contains(it->id);
        if (!needed) {
            it->dead = true;
            ++stats.dce_eliminated;
            continue;
        }
        if (it->src0 != 0) live.insert(it->src0);
        if (it->src1 != 0) live.insert(it->src1);
        if (it->src2 != 0) live.insert(it->src2);
    }
}

} // namespace

OptStats optimize_ir(IrFunction& fn) {
    OptStats stats{};
    for (auto& blk : fn.blocks) {
        pass_fold_adrp_add(blk, stats);
        pass_const_fold_and_cse(blk, stats);
        pass_dead_flags(blk, stats);
        pass_fuse_cmp(blk, stats);
        pass_fuse_llsc_cas(blk, stats);
        pass_dce(blk, stats);
    }
    return stats;
}

} // namespace winxnu::jit
