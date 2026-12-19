// SPDX-License-Identifier: GPL-3.0-or-later
#include "jit/flags.h"

#include "jit/cpu_state.h"

#include <cstddef>

namespace winxnu::jit {

namespace {

constexpr std::int32_t kNzcvOffset = static_cast<std::int32_t>(offsetof(Arm64CpuState, nzcv));
constexpr std::int32_t kBitN = 1 << 31;
constexpr std::int32_t kBitZ = 1 << 30;
constexpr std::int32_t kBitC = 1 << 29;
constexpr std::int32_t kBitV = 1 << 28;

void emit_capture_nzcv_common(X64Assembler& as,
                              Reg64 scratch1,
                              Reg64 scratch2,
                              Cond carry_cond) {
    // Capture all 4 condition flags before any flag-modifying instruction.
    // setcc and push do not modify RFLAGS.
    as.setcc(Cond::S, scratch1);        // N
    as.push(scratch1);
    as.setcc(Cond::E, scratch1);        // Z
    as.push(scratch1);
    as.setcc(carry_cond, scratch1);     // C (CF for add, !CF for sub)
    as.setcc(Cond::O, scratch2);        // V

    as.movzx8(scratch2, scratch2);
    as.shl(scratch2, 28);               // V -> bit 28
    as.movzx8(scratch1, scratch1);
    as.shl(scratch1, 29);               // C -> bit 29
    as.or_(scratch2, scratch1);

    as.pop(scratch1);                   // Z
    as.movzx8(scratch1, scratch1);
    as.shl(scratch1, 30);               // Z -> bit 30
    as.or_(scratch2, scratch1);

    as.pop(scratch1);                   // N
    as.movzx8(scratch1, scratch1);
    as.shl(scratch1, 31);               // N -> bit 31
    as.or_(scratch2, scratch1);

    as.mov32(MemOp::base_disp(Reg64::Rbp, kNzcvOffset), scratch2);
}

void emit_test_arm64_cond_flags(X64Assembler& as,
                                std::uint8_t arm_cond,
                                Reg64 scratch,
                                bool invert_jump,
                                Label* target,
                                Reg64* out_dst) {
    const std::uint8_t c = arm_cond & 0xFu;
    if (c == 0xEu || c == 0xFu) {
        if (target != nullptr) {
            if (!invert_jump) {
                as.jmp(*target);
            }
        } else if (out_dst != nullptr) {
            as.mov32_imm(*out_dst, 1u);
        }
        return;
    }

    as.mov32(scratch, MemOp::base_disp(Reg64::Rbp, kNzcvOffset));

    Cond cc = Cond::E;
    switch (c) {
    case 0x0u: // EQ: Z == 1
        as.test(scratch, kBitZ);
        cc = Cond::NE;
        break;
    case 0x1u: // NE: Z == 0
        as.test(scratch, kBitZ);
        cc = Cond::E;
        break;
    case 0x2u: // CS/HS: C == 1
        as.test(scratch, kBitC);
        cc = Cond::NE;
        break;
    case 0x3u: // CC/LO: C == 0
        as.test(scratch, kBitC);
        cc = Cond::E;
        break;
    case 0x4u: // MI: N == 1
        as.test(scratch, kBitN);
        cc = Cond::NE;
        break;
    case 0x5u: // PL: N == 0
        as.test(scratch, kBitN);
        cc = Cond::E;
        break;
    case 0x6u: // VS: V == 1
        as.test(scratch, kBitV);
        cc = Cond::NE;
        break;
    case 0x7u: // VC: V == 0
        as.test(scratch, kBitV);
        cc = Cond::E;
        break;
    case 0x8u: // HI: C == 1 && Z == 0
        as.and_(scratch, kBitC | kBitZ);
        as.cmp32(scratch, kBitC);
        cc = Cond::E;
        break;
    case 0x9u: // LS: !(C == 1 && Z == 0)
        as.and_(scratch, kBitC | kBitZ);
        as.cmp32(scratch, kBitC);
        cc = Cond::NE;
        break;
    case 0xAu: // GE: N == V
        as.shr(scratch, 28); // bit3=N, bit0=V
        as.and_(scratch, 0x9); // keep only N(8) and V(1)
        // Equal iff value is 0 or 9.
        as.cmp32(scratch, 0);
        if (target != nullptr) {
            Label is_true;
            as.jcc(Cond::E, is_true);
            as.cmp32(scratch, 9);
            as.jcc(invert_jump ? Cond::NE : Cond::E, *target);
            as.bind(is_true);
            if (!invert_jump) {
                as.jmp(*target);
            }
        } else if (out_dst != nullptr) {
            Label done;
            as.mov32_imm(*out_dst, 1u);
            as.jcc(Cond::E, done);
            as.cmp32(scratch, 9);
            as.setcc(Cond::E, *out_dst);
            as.movzx8(*out_dst, *out_dst);
            as.bind(done);
        }
        return;
    case 0xBu: // LT: N != V
        as.shr(scratch, 28);
        as.and_(scratch, 0x9);
        // Not equal iff value is 1 or 8.
        as.cmp32(scratch, 1);
        if (target != nullptr) {
            Label is_true;
            as.jcc(Cond::E, is_true);
            as.cmp32(scratch, 8);
            as.jcc(invert_jump ? Cond::NE : Cond::E, *target);
            as.bind(is_true);
            if (!invert_jump) {
                as.jmp(*target);
            }
        } else if (out_dst != nullptr) {
            Label done;
            as.mov32_imm(*out_dst, 1u);
            as.jcc(Cond::E, done);
            as.cmp32(scratch, 8);
            as.setcc(Cond::E, *out_dst);
            as.movzx8(*out_dst, *out_dst);
            as.bind(done);
        }
        return;
    case 0xCu: // GT: Z == 0 && N == V
        as.shr(scratch, 28);
        as.and_(scratch, 0xD); // N(8), Z(4), V(1)
        // Z==0 && N==V iff value is 0 (0000) or 9 (1001).
        as.cmp32(scratch, 0);
        if (target != nullptr) {
            Label is_true;
            as.jcc(Cond::E, is_true);
            as.cmp32(scratch, 9);
            as.jcc(invert_jump ? Cond::NE : Cond::E, *target);
            as.bind(is_true);
            if (!invert_jump) {
                as.jmp(*target);
            }
        } else if (out_dst != nullptr) {
            Label done;
            as.mov32_imm(*out_dst, 1u);
            as.jcc(Cond::E, done);
            as.cmp32(scratch, 9);
            as.setcc(Cond::E, *out_dst);
            as.movzx8(*out_dst, *out_dst);
            as.bind(done);
        }
        return;
    case 0xDu: // LE: !(Z == 0 && N == V)
        as.shr(scratch, 28);
        as.and_(scratch, 0xD);
        // True iff value != 0 && value != 9.
        as.cmp32(scratch, 0);
        if (target != nullptr) {
            Label is_false;
            as.jcc(Cond::E, is_false);
            as.cmp32(scratch, 9);
            as.jcc(invert_jump ? Cond::E : Cond::NE, *target);
            as.bind(is_false);
            if (invert_jump) {
                as.jmp(*target);
            }
        } else if (out_dst != nullptr) {
            Label is_false;
            Label done;
            as.mov32_imm(*out_dst, 0u);
            as.jcc(Cond::E, is_false);
            as.cmp32(scratch, 9);
            as.setcc(Cond::NE, *out_dst);
            as.movzx8(*out_dst, *out_dst);
            as.jmp(done);
            as.bind(is_false);
            as.bind(done);
        }
        return;
    default:
        break;
    }

    if (target != nullptr) {
        as.jcc(cc, *target);
    } else if (out_dst != nullptr) {
        as.setcc(cc, *out_dst);
        as.movzx8(*out_dst, *out_dst);
    }
}

} // namespace

void emit_capture_nzcv_add(X64Assembler& as, Reg64 scratch1, Reg64 scratch2) {
    emit_capture_nzcv_common(as, scratch1, scratch2, Cond::B);
}

void emit_capture_nzcv_sub(X64Assembler& as, Reg64 scratch1, Reg64 scratch2) {
    emit_capture_nzcv_common(as, scratch1, scratch2, Cond::AE);
}

void emit_capture_nzcv_logic(X64Assembler& as, Reg64 scratch1) {
    // Capture N and Z before modifying flags. Use stack briefly to avoid needing a second scratch.
    as.setcc(Cond::S, scratch1);
    as.push(scratch1);
    as.setcc(Cond::E, scratch1);

    as.movzx8(scratch1, scratch1);
    as.shl(scratch1, 30); // Z -> bit 30
    as.push(scratch1);
    // Stack: [Z_shifted, N_byte]
    as.mov(scratch1, MemOp::base_disp(Reg64::Rsp, 8));
    as.movzx8(scratch1, scratch1);
    as.shl(scratch1, 31); // N -> bit 31
    as.or_(scratch1, MemOp::base_disp(Reg64::Rsp, 0));
    as.add(Reg64::Rsp, 16);

    as.mov32(MemOp::base_disp(Reg64::Rbp, kNzcvOffset), scratch1);
}

void emit_branch_if_arm64_cond(X64Assembler& as,
                               std::uint8_t arm_cond,
                               Label& taken,
                               Reg64 scratch) {
    emit_test_arm64_cond_flags(as, arm_cond, scratch, false, &taken, nullptr);
}

void emit_eval_arm64_cond(X64Assembler& as,
                          std::uint8_t arm_cond,
                          Reg64 dst,
                          Reg64 scratch) {
    emit_test_arm64_cond_flags(as, arm_cond, scratch, false, nullptr, &dst);
}

} // namespace winxnu::jit
