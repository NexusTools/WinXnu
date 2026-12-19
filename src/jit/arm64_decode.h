// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>

namespace winxnu::jit {

enum class Arm64Op : std::uint16_t {
    Unknown = 0,

    // Data Processing - Immediate
    ADR,
    ADRP,
    ADD_IMM,
    ADDS_IMM,
    SUB_IMM,
    SUBS_IMM,
    AND_IMM,
    ORR_IMM,
    EOR_IMM,
    ANDS_IMM,
    MOVN,
    MOVZ,
    MOVK,
    SBFM,
    BFM,
    UBFM,
    EXTR,

    // Branches & System
    B,
    BL,
    B_COND,
    CBZ,
    CBNZ,
    TBZ,
    TBNZ,
    BR,
    BLR,
    RET,
    SVC,
    BRK,
    HLT,
    NOP,
    DMB,
    DSB,
    ISB,
    MRS,
    MSR,
    HINT,
    WFI,
    WFE,
    YIELD,
    SEVL,
    SEV,

    // PAC (arm64e)
    PACIA,
    PACIB,
    PACDA,
    PACDB,
    AUTIA,
    AUTIB,
    AUTDA,
    AUTDB,
    PACIZA,
    PACIZB,
    PACDZA,
    PACDZB,
    AUTIZA,
    AUTIZB,
    AUTDZA,
    AUTDZB,
    XPACI,
    XPACD,
    PACGA,
    BRAA,
    BRAB,
    BRAAZ,
    BRABZ,
    BLRAA,
    BLRAB,
    BLRAAZ,
    BLRABZ,
    RETAA,
    RETAB,
    LDRAA,
    LDRAB,

    // Loads & Stores
    LDR_IMM,
    LDRB_IMM,
    LDRH_IMM,
    LDRSB_IMM,
    LDRSH_IMM,
    LDRSW_IMM,
    STR_IMM,
    STRB_IMM,
    STRH_IMM,
    LDR_REG,
    STR_REG,
    LDP,
    STP,
    LDUR,
    STUR,
    LDR_LIT,
    LDAR,
    STLR,
    LDXR,
    STXR,
    LDAXR,
    STLXR,
    CLREX,

    // LSE Atomics (ARMv8.1)
    LDADD,
    LDCLR,
    LDEOR,
    LDSET,
    LDSMAX,
    LDSMIN,
    LDUMAX,
    LDUMIN,
    SWP,
    CAS,

    // Data Processing - Register
    ADD_REG,
    ADDS_REG,
    SUB_REG,
    SUBS_REG,
    ADC,
    ADCS,
    SBC,
    SBCS,
    AND_REG,
    BIC_REG,
    ORR_REG,
    ORN_REG,
    EOR_REG,
    EON_REG,
    ANDS_REG,
    BICS_REG,
    ADD_EXT,
    ADDS_EXT,
    SUB_EXT,
    SUBS_EXT,
    LSLV,
    LSRV,
    ASRV,
    RORV,
    MADD,
    MSUB,
    SMADDL,
    SMSUBL,
    SMULH,
    UMADDL,
    UMSUBL,
    UMULH,
    UDIV,
    SDIV,
    CSEL,
    CSINC,
    CSINV,
    CSNEG,
    CCMN,
    CCMP,
    CLZ,
    CLS,
    RBIT,
    REV,
    REV16,
    REV32,

    // Scalar FP (incl. FP16 & JSCVT)
    FMOV_GP_FP,
    FMOV_FP_FP,
    FMOV_IMM,
    FADD,
    FSUB,
    FMUL,
    FDIV,
    FSQRT,
    FABS,
    FNEG,
    FCMP,
    FCMPE,
    FCSEL,
    FCVT,
    FCVTZS,
    FCVTZU,
    SCVTF,
    UCVTF,
    FJCVTZS,
    FMADD,
    FMSUB,
    LDR_FP,
    STR_FP,
    LDP_FP,
    STP_FP,

    // AdvSIMD / NEON
    VEC_ADD,
    VEC_SUB,
    VEC_MUL,
    VEC_AND,
    VEC_ORR,
    VEC_EOR,
    VEC_BIC,
    VEC_ORN,
    VEC_BSL,
    VEC_DUP_GP,
    VEC_DUP_ELEM,
    VEC_MOVI,
    VEC_LD1,
    VEC_ST1,
    VEC_LD2,
    VEC_ST2,
    VEC_LD3,
    VEC_ST3,
    VEC_LD4,
    VEC_ST4,
    VEC_UMOV,
    VEC_INS,
    VEC_CNT,
    VEC_PMULL,

    // Crypto (AES / SHA1 / SHA256)
    AESE,
    AESD,
    AESMC,
    AESIMC,
    SHA1H,
    SHA1C,
    SHA1P,
    SHA1M,
    SHA1SU0,
    SHA1SU1,
    SHA256H,
    SHA256H2,
    SHA256SU0,
    SHA256SU1,
};

struct DecodedInsn {
    std::uint32_t raw = 0;
    Arm64Op op = Arm64Op::Unknown;
    std::uint8_t rd = 0;
    std::uint8_t rn = 0;
    std::uint8_t rm = 0;
    std::uint8_t ra = 0;
    std::uint8_t rt = 0;
    std::uint8_t rt2 = 0;
    std::uint8_t rs = 0;
    std::uint8_t cond = 0;
    std::uint8_t shift_type = 0; // 0=LSL, 1=LSR, 2=ASR, 3=ROR
    std::uint8_t shift_amt = 0;
    std::uint8_t extend_type = 0;
    std::uint8_t size = 0;       // element/access size in bytes (1,2,4,8,16) or ftype
    std::uint8_t sf = 1;         // 0=32-bit, 1=64-bit
    std::uint8_t set_flags = 0;
    std::uint8_t is_signed = 0;
    std::uint8_t is_vector = 0;
    std::uint8_t q_bit = 0;      // 0=64-bit D/8B, 1=128-bit Q/16B
    std::uint8_t pre_index = 0;
    std::uint8_t post_index = 0;
    std::uint8_t writeback = 0;
    std::uint8_t acquire = 0;
    std::uint8_t release = 0;
    std::uint8_t hw = 0;         // MOVZ/MOVN/MOVK shift (hw * 16)
    std::uint8_t n_bit = 0;
    std::uint8_t immr = 0;
    std::uint8_t imms = 0;
    std::uint16_t sys_reg = 0;   // op0:op1:CRn:CRm:op2
    std::int64_t imm = 0;
};

[[nodiscard]] DecodedInsn decode_arm64(std::uint32_t raw) noexcept;
[[nodiscard]] std::string format_arm64(const DecodedInsn& insn, std::uint64_t pc);

// Helper to decode ARM64 logical bitmask immediate (N, immr, imms).
[[nodiscard]] std::uint64_t decode_bitmask_imm(std::uint8_t sf,
                                               std::uint8_t n,
                                               std::uint8_t immr,
                                               std::uint8_t imms) noexcept;

} // namespace winxnu::jit
