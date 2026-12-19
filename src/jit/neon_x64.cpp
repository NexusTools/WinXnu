// SPDX-License-Identifier: GPL-3.0-or-later
#include "jit/neon_x64.h"

#include <cstddef>

extern "C" void winxnu_jit_call_c_helper();

namespace winxnu::jit {

namespace {

constexpr std::int32_t vreg_offset(std::uint8_t vreg) noexcept {
    return static_cast<std::int32_t>(offsetof(Arm64CpuState, v) +
                                     static_cast<std::size_t>(vreg & 31u) * 16u);
}

void emit_load_v(X64Assembler& as, XmmReg dst, std::uint8_t vreg) {
    as.movdqa(dst, MemOp::base_disp(Reg64::Rbp, vreg_offset(vreg)));
}

void emit_store_v(X64Assembler& as, std::uint8_t vreg, XmmReg src, bool q_bit) {
    if (!q_bit) {
        // Zero upper 64 bits for 64-bit (8B/4H/2S/1D) AdvSIMD operations.
        as.pxor(XmmReg::Xmm3, XmmReg::Xmm3);
        as.movq_from_xmm(Reg64::Rax, src);
        as.movq_to_xmm(XmmReg::Xmm3, Reg64::Rax);
        as.movdqa(MemOp::base_disp(Reg64::Rbp, vreg_offset(vreg)), XmmReg::Xmm3);
    } else {
        as.movdqa(MemOp::base_disp(Reg64::Rbp, vreg_offset(vreg)), src);
    }
}

} // namespace

void emit_call_exact_insn_helper(X64Assembler& as,
                                 ExactInsnHelperFn fn,
                                 std::uint32_t raw_insn,
                                 std::uint64_t guest_pc) {
    as.mov(Reg64::Rcx, Reg64::Rbp);
    as.mov32_imm(Reg64::Rdx, raw_insn);
    as.mov64_imm(Reg64::R8, guest_pc);
    as.mov64_imm(Reg64::R11, reinterpret_cast<std::uint64_t>(&winxnu_jit_call_c_helper));
    as.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(fn));
    as.call(Reg64::R11);
}

bool emit_neon_or_fp_insn(X64Assembler& as,
                          const DecodedInsn& insn,
                          std::uint64_t guest_pc,
                          const HostCpuFeatures& features,
                          ExactInsnHelperFn fallback_fn) {
    const bool q = insn.q_bit != 0;

    switch (insn.op) {
    case Arm64Op::VEC_AND:
        emit_load_v(as, XmmReg::Xmm0, insn.rn);
        emit_load_v(as, XmmReg::Xmm1, insn.rm);
        as.pand(XmmReg::Xmm0, XmmReg::Xmm1);
        emit_store_v(as, insn.rd, XmmReg::Xmm0, q);
        return true;

    case Arm64Op::VEC_ORR:
        emit_load_v(as, XmmReg::Xmm0, insn.rn);
        emit_load_v(as, XmmReg::Xmm1, insn.rm);
        as.por(XmmReg::Xmm0, XmmReg::Xmm1);
        emit_store_v(as, insn.rd, XmmReg::Xmm0, q);
        return true;

    case Arm64Op::VEC_EOR:
        emit_load_v(as, XmmReg::Xmm0, insn.rn);
        emit_load_v(as, XmmReg::Xmm1, insn.rm);
        if (features.avx2) {
            as.vpxor(XmmReg::Xmm0, XmmReg::Xmm0, XmmReg::Xmm1, false);
        } else {
            as.pxor(XmmReg::Xmm0, XmmReg::Xmm1);
        }
        emit_store_v(as, insn.rd, XmmReg::Xmm0, q);
        return true;

    case Arm64Op::VEC_BIC:
        // Vd = Vn & ~Vm => pandn(Vm, Vn)
        emit_load_v(as, XmmReg::Xmm0, insn.rm);
        emit_load_v(as, XmmReg::Xmm1, insn.rn);
        as.pandn(XmmReg::Xmm0, XmmReg::Xmm1);
        emit_store_v(as, insn.rd, XmmReg::Xmm0, q);
        return true;

    case Arm64Op::VEC_ORN:
        // Vd = Vn | ~Vm
        emit_load_v(as, XmmReg::Xmm0, insn.rm);
        as.pcmpeqd(XmmReg::Xmm2, XmmReg::Xmm2);
        as.pxor(XmmReg::Xmm0, XmmReg::Xmm2);
        emit_load_v(as, XmmReg::Xmm1, insn.rn);
        as.por(XmmReg::Xmm0, XmmReg::Xmm1);
        emit_store_v(as, insn.rd, XmmReg::Xmm0, q);
        return true;

    case Arm64Op::VEC_BSL:
        // Vd = (Vd & Vn) | (~Vd & Vm)
        emit_load_v(as, XmmReg::Xmm0, insn.rd);
        emit_load_v(as, XmmReg::Xmm1, insn.rn);
        emit_load_v(as, XmmReg::Xmm2, insn.rm);
        as.movdqa(XmmReg::Xmm3, XmmReg::Xmm0);
        as.pand(XmmReg::Xmm1, XmmReg::Xmm3);  // Vd & Vn
        as.pandn(XmmReg::Xmm0, XmmReg::Xmm2); // ~Vd & Vm
        as.por(XmmReg::Xmm0, XmmReg::Xmm1);
        emit_store_v(as, insn.rd, XmmReg::Xmm0, q);
        return true;

    case Arm64Op::VEC_ADD:
        if (insn.size == 4) {
            emit_load_v(as, XmmReg::Xmm0, insn.rn);
            emit_load_v(as, XmmReg::Xmm1, insn.rm);
            if (features.avx2) {
                as.vpaddd(XmmReg::Xmm0, XmmReg::Xmm0, XmmReg::Xmm1, false);
            } else {
                as.paddd(XmmReg::Xmm0, XmmReg::Xmm1);
            }
            emit_store_v(as, insn.rd, XmmReg::Xmm0, q);
            return true;
        }
        if (insn.size == 8) {
            emit_load_v(as, XmmReg::Xmm0, insn.rn);
            emit_load_v(as, XmmReg::Xmm1, insn.rm);
            if (features.avx2) {
                as.vpaddq(XmmReg::Xmm0, XmmReg::Xmm0, XmmReg::Xmm1, false);
            } else {
                as.paddq(XmmReg::Xmm0, XmmReg::Xmm1);
            }
            emit_store_v(as, insn.rd, XmmReg::Xmm0, q);
            return true;
        }
        break;

    case Arm64Op::VEC_SUB:
        if (insn.size == 4) {
            emit_load_v(as, XmmReg::Xmm0, insn.rn);
            emit_load_v(as, XmmReg::Xmm1, insn.rm);
            as.psubd(XmmReg::Xmm0, XmmReg::Xmm1);
            emit_store_v(as, insn.rd, XmmReg::Xmm0, q);
            return true;
        }
        if (insn.size == 8) {
            emit_load_v(as, XmmReg::Xmm0, insn.rn);
            emit_load_v(as, XmmReg::Xmm1, insn.rm);
            as.psubq(XmmReg::Xmm0, XmmReg::Xmm1);
            emit_store_v(as, insn.rd, XmmReg::Xmm0, q);
            return true;
        }
        break;

    case Arm64Op::VEC_MUL:
        if (features.sse4_1 && insn.size == 4) {
            emit_load_v(as, XmmReg::Xmm0, insn.rn);
            emit_load_v(as, XmmReg::Xmm1, insn.rm);
            as.pmulld(XmmReg::Xmm0, XmmReg::Xmm1);
            emit_store_v(as, insn.rd, XmmReg::Xmm0, q);
            return true;
        }
        break;

    case Arm64Op::VEC_PMULL:
        if (features.pclmulqdq && insn.size == 8) {
            const std::uint8_t imm = q ? 0x11u : 0x00u; // PMULL2 uses high 64-bit lanes
            emit_load_v(as, XmmReg::Xmm0, insn.rn);
            emit_load_v(as, XmmReg::Xmm1, insn.rm);
            as.pclmulqdq(XmmReg::Xmm0, XmmReg::Xmm1, imm);
            emit_store_v(as, insn.rd, XmmReg::Xmm0, true);
            return true;
        }
        break;

    case Arm64Op::FMOV_FP_FP:
        if (insn.size == 4) {
            as.mov32(Reg64::Rax, MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rn)));
            as.mov(MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rd)), Reg64::Rax);
            as.xor_(Reg64::Rax, Reg64::Rax);
            as.mov(MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rd) + 8), Reg64::Rax);
            return true;
        }
        if (insn.size == 8) {
            as.mov(Reg64::Rax, MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rn)));
            as.mov(MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rd)), Reg64::Rax);
            as.xor_(Reg64::Rax, Reg64::Rax);
            as.mov(MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rd) + 8), Reg64::Rax);
            return true;
        }
        break;

    case Arm64Op::FABS:
        if (insn.size == 4) {
            as.mov32(Reg64::Rax, MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rn)));
            as.mov32_imm(Reg64::Rcx, 0x7FFFFFFFu);
            as.and32(Reg64::Rax, Reg64::Rcx);
            as.mov(MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rd)), Reg64::Rax);
            as.xor_(Reg64::Rax, Reg64::Rax);
            as.mov(MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rd) + 8), Reg64::Rax);
            return true;
        }
        if (insn.size == 8) {
            as.mov(Reg64::Rax, MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rn)));
            as.mov64_imm(Reg64::Rcx, 0x7FFFFFFFFFFFFFFFull);
            as.and_(Reg64::Rax, Reg64::Rcx);
            as.mov(MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rd)), Reg64::Rax);
            as.xor_(Reg64::Rax, Reg64::Rax);
            as.mov(MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rd) + 8), Reg64::Rax);
            return true;
        }
        break;

    case Arm64Op::FNEG:
        if (insn.size == 4) {
            as.mov32(Reg64::Rax, MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rn)));
            as.mov32_imm(Reg64::Rcx, 0x80000000u);
            as.xor32(Reg64::Rax, Reg64::Rcx);
            as.mov(MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rd)), Reg64::Rax);
            as.xor_(Reg64::Rax, Reg64::Rax);
            as.mov(MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rd) + 8), Reg64::Rax);
            return true;
        }
        if (insn.size == 8) {
            as.mov(Reg64::Rax, MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rn)));
            as.mov64_imm(Reg64::Rcx, 0x8000000000000000ull);
            as.xor_(Reg64::Rax, Reg64::Rcx);
            as.mov(MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rd)), Reg64::Rax);
            as.xor_(Reg64::Rax, Reg64::Rax);
            as.mov(MemOp::base_disp(Reg64::Rbp, vreg_offset(insn.rd) + 8), Reg64::Rax);
            return true;
        }
        break;

    case Arm64Op::AESIMC:
        if (features.aes) {
            emit_load_v(as, XmmReg::Xmm0, insn.rn);
            as.aesimc(XmmReg::Xmm0, XmmReg::Xmm0);
            emit_store_v(as, insn.rd, XmmReg::Xmm0, true);
            return true;
        }
        break;

    default:
        break;
    }

    // Exact bit-for-bit fallback via Tier0Interp single-instruction helper.
    if (fallback_fn != nullptr) {
        emit_call_exact_insn_helper(as, fallback_fn, insn.raw, guest_pc);
        return true;
    }
    return false;
}

} // namespace winxnu::jit
