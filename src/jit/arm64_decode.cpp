// SPDX-License-Identifier: GPL-3.0-or-later
#include "jit/arm64_decode.h"

#include <bit>
#include <cstdio>

namespace winxnu::jit {
namespace {

[[nodiscard]] constexpr std::uint32_t bits(std::uint32_t v, int hi, int lo) noexcept {
    const int width = hi - lo + 1;
    const std::uint32_t mask = (width == 32) ? 0xFFFF'FFFFU : ((1U << width) - 1U);
    return (v >> lo) & mask;
}

[[nodiscard]] constexpr std::int64_t sign_ext(std::uint64_t v, int width) noexcept {
    const int shift = 64 - width;
    return static_cast<std::int64_t>(v << shift) >> shift;
}

[[nodiscard]] const char* cond_name(std::uint8_t c) noexcept {
    static constexpr const char* kNames[16] = {
        "eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
        "hi", "ls", "ge", "lt", "gt", "le", "al", "nv"
    };
    return kNames[c & 0xFU];
}

[[nodiscard]] const char* op_name(Arm64Op op) noexcept {
    switch (op) {
        case Arm64Op::ADR: return "adr";
        case Arm64Op::ADRP: return "adrp";
        case Arm64Op::ADD_IMM: return "add";
        case Arm64Op::ADDS_IMM: return "adds";
        case Arm64Op::SUB_IMM: return "sub";
        case Arm64Op::SUBS_IMM: return "subs";
        case Arm64Op::AND_IMM: return "and";
        case Arm64Op::ORR_IMM: return "orr";
        case Arm64Op::EOR_IMM: return "eor";
        case Arm64Op::ANDS_IMM: return "ands";
        case Arm64Op::MOVN: return "movn";
        case Arm64Op::MOVZ: return "movz";
        case Arm64Op::MOVK: return "movk";
        case Arm64Op::SBFM: return "sbfm";
        case Arm64Op::BFM: return "bfm";
        case Arm64Op::UBFM: return "ubfm";
        case Arm64Op::EXTR: return "extr";
        case Arm64Op::B: return "b";
        case Arm64Op::BL: return "bl";
        case Arm64Op::B_COND: return "b.";
        case Arm64Op::CBZ: return "cbz";
        case Arm64Op::CBNZ: return "cbnz";
        case Arm64Op::TBZ: return "tbz";
        case Arm64Op::TBNZ: return "tbnz";
        case Arm64Op::BR: return "br";
        case Arm64Op::BLR: return "blr";
        case Arm64Op::RET: return "ret";
        case Arm64Op::SVC: return "svc";
        case Arm64Op::BRK: return "brk";
        case Arm64Op::HLT: return "hlt";
        case Arm64Op::NOP: return "nop";
        case Arm64Op::DMB: return "dmb";
        case Arm64Op::DSB: return "dsb";
        case Arm64Op::ISB: return "isb";
        case Arm64Op::MRS: return "mrs";
        case Arm64Op::MSR: return "msr";
        case Arm64Op::HINT: return "hint";
        case Arm64Op::WFI: return "wfi";
        case Arm64Op::WFE: return "wfe";
        case Arm64Op::YIELD: return "yield";
        case Arm64Op::SEVL: return "sevl";
        case Arm64Op::SEV: return "sev";
        case Arm64Op::PACIA: return "pacia";
        case Arm64Op::PACIB: return "pacib";
        case Arm64Op::PACDA: return "pacda";
        case Arm64Op::PACDB: return "pacdb";
        case Arm64Op::AUTIA: return "autia";
        case Arm64Op::AUTIB: return "autib";
        case Arm64Op::AUTDA: return "autda";
        case Arm64Op::AUTDB: return "autdb";
        case Arm64Op::PACIZA: return "paciza";
        case Arm64Op::PACIZB: return "pacizb";
        case Arm64Op::PACDZA: return "pacdza";
        case Arm64Op::PACDZB: return "pacdzb";
        case Arm64Op::AUTIZA: return "autiza";
        case Arm64Op::AUTIZB: return "autizb";
        case Arm64Op::AUTDZA: return "autdza";
        case Arm64Op::AUTDZB: return "autdzb";
        case Arm64Op::XPACI: return "xpaci";
        case Arm64Op::XPACD: return "xpacd";
        case Arm64Op::PACGA: return "pacga";
        case Arm64Op::BRAA: return "braa";
        case Arm64Op::BRAB: return "brab";
        case Arm64Op::BRAAZ: return "braaz";
        case Arm64Op::BRABZ: return "brabz";
        case Arm64Op::BLRAA: return "blraa";
        case Arm64Op::BLRAB: return "blrab";
        case Arm64Op::BLRAAZ: return "blraaz";
        case Arm64Op::BLRABZ: return "blrabz";
        case Arm64Op::RETAA: return "retaa";
        case Arm64Op::RETAB: return "retab";
        case Arm64Op::LDRAA: return "ldraa";
        case Arm64Op::LDRAB: return "ldrab";
        case Arm64Op::LDR_IMM: return "ldr";
        case Arm64Op::LDRB_IMM: return "ldrb";
        case Arm64Op::LDRH_IMM: return "ldrh";
        case Arm64Op::LDRSB_IMM: return "ldrsb";
        case Arm64Op::LDRSH_IMM: return "ldrsh";
        case Arm64Op::LDRSW_IMM: return "ldrsw";
        case Arm64Op::STR_IMM: return "str";
        case Arm64Op::STRB_IMM: return "strb";
        case Arm64Op::STRH_IMM: return "strh";
        case Arm64Op::LDR_REG: return "ldr";
        case Arm64Op::STR_REG: return "str";
        case Arm64Op::LDP: return "ldp";
        case Arm64Op::STP: return "stp";
        case Arm64Op::LDUR: return "ldur";
        case Arm64Op::STUR: return "stur";
        case Arm64Op::LDR_LIT: return "ldr";
        case Arm64Op::LDAR: return "ldar";
        case Arm64Op::STLR: return "stlr";
        case Arm64Op::LDXR: return "ldxr";
        case Arm64Op::STXR: return "stxr";
        case Arm64Op::LDAXR: return "ldaxr";
        case Arm64Op::STLXR: return "stlxr";
        case Arm64Op::CLREX: return "clrex";
        case Arm64Op::LDADD: return "ldadd";
        case Arm64Op::LDCLR: return "ldclr";
        case Arm64Op::LDEOR: return "ldeor";
        case Arm64Op::LDSET: return "ldset";
        case Arm64Op::LDSMAX: return "ldsmax";
        case Arm64Op::LDSMIN: return "ldsmin";
        case Arm64Op::LDUMAX: return "ldumax";
        case Arm64Op::LDUMIN: return "ldumin";
        case Arm64Op::SWP: return "swp";
        case Arm64Op::CAS: return "cas";
        case Arm64Op::ADD_REG: return "add";
        case Arm64Op::ADDS_REG: return "adds";
        case Arm64Op::SUB_REG: return "sub";
        case Arm64Op::SUBS_REG: return "subs";
        case Arm64Op::ADC: return "adc";
        case Arm64Op::ADCS: return "adcs";
        case Arm64Op::SBC: return "sbc";
        case Arm64Op::SBCS: return "sbcs";
        case Arm64Op::AND_REG: return "and";
        case Arm64Op::BIC_REG: return "bic";
        case Arm64Op::ORR_REG: return "orr";
        case Arm64Op::ORN_REG: return "orn";
        case Arm64Op::EOR_REG: return "eor";
        case Arm64Op::EON_REG: return "eon";
        case Arm64Op::ANDS_REG: return "ands";
        case Arm64Op::BICS_REG: return "bics";
        case Arm64Op::ADD_EXT: return "add";
        case Arm64Op::ADDS_EXT: return "adds";
        case Arm64Op::SUB_EXT: return "sub";
        case Arm64Op::SUBS_EXT: return "subs";
        case Arm64Op::LSLV: return "lslv";
        case Arm64Op::LSRV: return "lsrv";
        case Arm64Op::ASRV: return "asrv";
        case Arm64Op::RORV: return "rorv";
        case Arm64Op::MADD: return "madd";
        case Arm64Op::MSUB: return "msub";
        case Arm64Op::SMADDL: return "smaddl";
        case Arm64Op::SMSUBL: return "smsubl";
        case Arm64Op::SMULH: return "smulh";
        case Arm64Op::UMADDL: return "umaddl";
        case Arm64Op::UMSUBL: return "umsubl";
        case Arm64Op::UMULH: return "umulh";
        case Arm64Op::UDIV: return "udiv";
        case Arm64Op::SDIV: return "sdiv";
        case Arm64Op::CSEL: return "csel";
        case Arm64Op::CSINC: return "csinc";
        case Arm64Op::CSINV: return "csinv";
        case Arm64Op::CSNEG: return "csneg";
        case Arm64Op::CCMN: return "ccmn";
        case Arm64Op::CCMP: return "ccmp";
        case Arm64Op::CLZ: return "clz";
        case Arm64Op::CLS: return "cls";
        case Arm64Op::RBIT: return "rbit";
        case Arm64Op::REV: return "rev";
        case Arm64Op::REV16: return "rev16";
        case Arm64Op::REV32: return "rev32";
        case Arm64Op::FMOV_GP_FP: return "fmov";
        case Arm64Op::FMOV_FP_FP: return "fmov";
        case Arm64Op::FMOV_IMM: return "fmov";
        case Arm64Op::FADD: return "fadd";
        case Arm64Op::FSUB: return "fsub";
        case Arm64Op::FMUL: return "fmul";
        case Arm64Op::FDIV: return "fdiv";
        case Arm64Op::FSQRT: return "fsqrt";
        case Arm64Op::FABS: return "fabs";
        case Arm64Op::FNEG: return "fneg";
        case Arm64Op::FCMP: return "fcmp";
        case Arm64Op::FCMPE: return "fcmpe";
        case Arm64Op::FCSEL: return "fcsel";
        case Arm64Op::FCVT: return "fcvt";
        case Arm64Op::FCVTZS: return "fcvtzs";
        case Arm64Op::FCVTZU: return "fcvtzu";
        case Arm64Op::SCVTF: return "scvtf";
        case Arm64Op::UCVTF: return "ucvtf";
        case Arm64Op::FJCVTZS: return "fjcvtzs";
        case Arm64Op::FMADD: return "fmadd";
        case Arm64Op::FMSUB: return "fmsub";
        case Arm64Op::LDR_FP: return "ldr";
        case Arm64Op::STR_FP: return "str";
        case Arm64Op::LDP_FP: return "ldp";
        case Arm64Op::STP_FP: return "stp";
        case Arm64Op::VEC_ADD: return "add";
        case Arm64Op::VEC_SUB: return "sub";
        case Arm64Op::VEC_MUL: return "mul";
        case Arm64Op::VEC_AND: return "and";
        case Arm64Op::VEC_ORR: return "orr";
        case Arm64Op::VEC_EOR: return "eor";
        case Arm64Op::VEC_BIC: return "bic";
        case Arm64Op::VEC_ORN: return "orn";
        case Arm64Op::VEC_BSL: return "bsl";
        case Arm64Op::VEC_DUP_GP: return "dup";
        case Arm64Op::VEC_DUP_ELEM: return "dup";
        case Arm64Op::VEC_MOVI: return "movi";
        case Arm64Op::VEC_LD1: return "ld1";
        case Arm64Op::VEC_ST1: return "st1";
        case Arm64Op::VEC_LD2: return "ld2";
        case Arm64Op::VEC_ST2: return "st2";
        case Arm64Op::VEC_LD3: return "ld3";
        case Arm64Op::VEC_ST3: return "st3";
        case Arm64Op::VEC_LD4: return "ld4";
        case Arm64Op::VEC_ST4: return "st4";
        case Arm64Op::VEC_UMOV: return "umov";
        case Arm64Op::VEC_INS: return "ins";
        case Arm64Op::VEC_CNT: return "cnt";
        case Arm64Op::VEC_PMULL: return "pmull";
        case Arm64Op::AESE: return "aese";
        case Arm64Op::AESD: return "aesd";
        case Arm64Op::AESMC: return "aesmc";
        case Arm64Op::AESIMC: return "aesimc";
        case Arm64Op::SHA1H: return "sha1h";
        case Arm64Op::SHA1C: return "sha1c";
        case Arm64Op::SHA1P: return "sha1p";
        case Arm64Op::SHA1M: return "sha1m";
        case Arm64Op::SHA1SU0: return "sha1su0";
        case Arm64Op::SHA1SU1: return "sha1su1";
        case Arm64Op::SHA256H: return "sha256h";
        case Arm64Op::SHA256H2: return "sha256h2";
        case Arm64Op::SHA256SU0: return "sha256su0";
        case Arm64Op::SHA256SU1: return "sha256su1";
        case Arm64Op::Unknown:
        default: return "unknown";
    }
}

void decode_dp_imm(std::uint32_t raw, DecodedInsn& d) noexcept {
    d.sf = static_cast<std::uint8_t>(bits(raw, 31, 31));
    d.rd = static_cast<std::uint8_t>(bits(raw, 4, 0));
    d.rn = static_cast<std::uint8_t>(bits(raw, 9, 5));
    const std::uint32_t op0 = bits(raw, 25, 23);

    if (op0 == 0b000 || op0 == 0b001) { // PC-rel addressing (ADR / ADRP)
        const std::uint64_t immlo = bits(raw, 30, 29);
        const std::uint64_t immhi = bits(raw, 23, 5);
        const std::int64_t imm21 = sign_ext((immhi << 2) | immlo, 21);
        d.sf = 1;
        if (bits(raw, 31, 31) != 0) {
            d.op = Arm64Op::ADRP;
            d.imm = imm21 * 4096;
        } else {
            d.op = Arm64Op::ADR;
            d.imm = imm21;
        }
        return;
    }
    if (op0 == 0b010 || op0 == 0b011) { // Add/sub immediate
        const std::uint32_t op = bits(raw, 30, 30);
        const std::uint32_t s = bits(raw, 29, 29);
        const std::uint32_t sh = bits(raw, 22, 22);
        const std::uint64_t imm12 = bits(raw, 21, 10);
        d.imm = static_cast<std::int64_t>(sh ? (imm12 << 12) : imm12);
        d.set_flags = static_cast<std::uint8_t>(s);
        if (op == 0) {
            d.op = s ? Arm64Op::ADDS_IMM : Arm64Op::ADD_IMM;
        } else {
            d.op = s ? Arm64Op::SUBS_IMM : Arm64Op::SUB_IMM;
        }
        return;
    }
    if (op0 == 0b100) { // Logical immediate
        d.n_bit = static_cast<std::uint8_t>(bits(raw, 22, 22));
        d.immr = static_cast<std::uint8_t>(bits(raw, 21, 16));
        d.imms = static_cast<std::uint8_t>(bits(raw, 15, 10));
        d.imm = static_cast<std::int64_t>(decode_bitmask_imm(d.sf, d.n_bit, d.immr, d.imms));
        const std::uint32_t opc = bits(raw, 30, 29);
        switch (opc) {
            case 0: d.op = Arm64Op::AND_IMM; break;
            case 1: d.op = Arm64Op::ORR_IMM; break;
            case 2: d.op = Arm64Op::EOR_IMM; break;
            case 3: d.op = Arm64Op::ANDS_IMM; d.set_flags = 1; break;
            default: break;
        }
        return;
    }
    if (op0 == 0b101) { // Move wide immediate
        d.hw = static_cast<std::uint8_t>(bits(raw, 22, 21));
        d.imm = static_cast<std::int64_t>(bits(raw, 20, 5));
        const std::uint32_t opc = bits(raw, 30, 29);
        switch (opc) {
            case 0: d.op = Arm64Op::MOVN; break;
            case 2: d.op = Arm64Op::MOVZ; break;
            case 3: d.op = Arm64Op::MOVK; break;
            default: break;
        }
        return;
    }
    if (op0 == 0b110) { // Bitfield
        d.n_bit = static_cast<std::uint8_t>(bits(raw, 22, 22));
        d.immr = static_cast<std::uint8_t>(bits(raw, 21, 16));
        d.imms = static_cast<std::uint8_t>(bits(raw, 15, 10));
        const std::uint32_t opc = bits(raw, 30, 29);
        switch (opc) {
            case 0: d.op = Arm64Op::SBFM; break;
            case 1: d.op = Arm64Op::BFM; break;
            case 2: d.op = Arm64Op::UBFM; break;
            default: break;
        }
        return;
    }
    if (op0 == 0b111) { // Extract
        d.rm = static_cast<std::uint8_t>(bits(raw, 20, 16));
        d.imms = static_cast<std::uint8_t>(bits(raw, 15, 10));
        d.op = Arm64Op::EXTR;
        return;
    }
}

void decode_branch_sys(std::uint32_t raw, DecodedInsn& d) noexcept {
    // Unconditional branch immediate: B / BL
    if ((raw & 0x7C00'0000U) == 0x1400'0000U) {
        d.op = (raw & 0x8000'0000U) ? Arm64Op::BL : Arm64Op::B;
        d.imm = sign_ext(bits(raw, 25, 0), 26) * 4;
        return;
    }
    // Conditional branch immediate: B.cond
    if ((raw & 0xFF00'0010U) == 0x5400'0000U) {
        d.op = Arm64Op::B_COND;
        d.cond = static_cast<std::uint8_t>(bits(raw, 3, 0));
        d.imm = sign_ext(bits(raw, 23, 5), 19) * 4;
        return;
    }
    // Compare and branch: CBZ / CBNZ
    if ((raw & 0x7E00'0000U) == 0x3400'0000U) {
        d.sf = static_cast<std::uint8_t>(bits(raw, 31, 31));
        d.rt = static_cast<std::uint8_t>(bits(raw, 4, 0));
        d.op = bits(raw, 24, 24) ? Arm64Op::CBNZ : Arm64Op::CBZ;
        d.imm = sign_ext(bits(raw, 23, 5), 19) * 4;
        return;
    }
    // Test and branch: TBZ / TBNZ
    if ((raw & 0x7E00'0000U) == 0x3600'0000U) {
        d.rt = static_cast<std::uint8_t>(bits(raw, 4, 0));
        d.shift_amt = static_cast<std::uint8_t>((bits(raw, 31, 31) << 5) | bits(raw, 23, 19));
        d.op = bits(raw, 24, 24) ? Arm64Op::TBNZ : Arm64Op::TBZ;
        d.imm = sign_ext(bits(raw, 18, 5), 14) * 4;
        return;
    }
    // Exception generation: SVC / BRK / HLT
    if ((raw & 0xFF00'0000U) == 0xD400'0000U) {
        const std::uint32_t opc = bits(raw, 23, 21);
        const std::uint32_t ll = bits(raw, 4, 0);
        d.imm = static_cast<std::int64_t>(bits(raw, 20, 5));
        if (opc == 0 && ll == 1) d.op = Arm64Op::SVC;
        else if (opc == 1 && ll == 0) d.op = Arm64Op::BRK;
        else if (opc == 2 && ll == 0) d.op = Arm64Op::HLT;
        return;
    }
    // Hints / NOP / Barriers
    if ((raw & 0xFFFF'F01FU) == 0xD503'201FU) {
        const std::uint32_t crm = bits(raw, 11, 8);
        const std::uint32_t op2 = bits(raw, 7, 5);
        const std::uint32_t hint = (crm << 3) | op2;
        switch (hint) {
            case 0: d.op = Arm64Op::NOP; break;
            case 1: d.op = Arm64Op::YIELD; break;
            case 2: d.op = Arm64Op::WFE; break;
            case 3: d.op = Arm64Op::WFI; break;
            case 4: d.op = Arm64Op::SEV; break;
            case 5: d.op = Arm64Op::SEVL; break;
            default: d.op = Arm64Op::HINT; d.imm = hint; break;
        }
        return;
    }
    if ((raw & 0xFFFF'F0FFU) == 0xD503'30BFU) { d.op = Arm64Op::DMB; d.imm = bits(raw, 11, 8); return; }
    if ((raw & 0xFFFF'F0FFU) == 0xD503'309FU) { d.op = Arm64Op::DSB; d.imm = bits(raw, 11, 8); return; }
    if ((raw & 0xFFFF'F0FFU) == 0xD503'30DFU) { d.op = Arm64Op::ISB; d.imm = bits(raw, 11, 8); return; }
    if ((raw & 0xFFFF'F0FFU) == 0xD503'305FU) { d.op = Arm64Op::CLREX; d.imm = bits(raw, 11, 8); return; }

    // MRS / MSR (register)
    if ((raw & 0xFFD0'0000U) == 0xD510'0000U || (raw & 0xFFD0'0000U) == 0xD530'0000U) {
        const bool is_mrs = (bits(raw, 21, 21) != 0);
        d.op = is_mrs ? Arm64Op::MRS : Arm64Op::MSR;
        d.rt = static_cast<std::uint8_t>(bits(raw, 4, 0));
        d.sys_reg = static_cast<std::uint16_t>(bits(raw, 19, 5));
        return;
    }

    // Unconditional branch (register) incl. PAC BRAA/BLRAA/RETAA
    if ((raw & 0xFE00'0000U) == 0xD600'0000U) {
        const std::uint32_t opc = bits(raw, 24, 21);
        const std::uint32_t op2 = bits(raw, 20, 16);
        const std::uint32_t op3 = bits(raw, 15, 10);
        d.rn = static_cast<std::uint8_t>(bits(raw, 9, 5));
        d.rm = static_cast<std::uint8_t>(bits(raw, 4, 0));
        if (op2 == 0b11111) {
            if (opc == 0b0000 && op3 == 0) { d.op = Arm64Op::BR; return; }
            if (opc == 0b0001 && op3 == 0) { d.op = Arm64Op::BLR; return; }
            if (opc == 0b0010 && op3 == 0) { d.op = Arm64Op::RET; return; }
            if (opc == 0b0000 && op3 == 0b000010) { d.op = Arm64Op::BRAAZ; return; }
            if (opc == 0b0000 && op3 == 0b000011) { d.op = Arm64Op::BRABZ; return; }
            if (opc == 0b0001 && op3 == 0b000010) { d.op = Arm64Op::BLRAAZ; return; }
            if (opc == 0b0001 && op3 == 0b000011) { d.op = Arm64Op::BLRABZ; return; }
            if (opc == 0b0010 && op3 == 0b000010) { d.op = Arm64Op::RETAA; return; }
            if (opc == 0b0010 && op3 == 0b000011) { d.op = Arm64Op::RETAB; return; }
            if (opc == 0b1000 && op3 == 0b000010) { d.op = Arm64Op::BRAA; return; }
            if (opc == 0b1000 && op3 == 0b000011) { d.op = Arm64Op::BRAB; return; }
            if (opc == 0b1001 && op3 == 0b000010) { d.op = Arm64Op::BLRAA; return; }
            if (opc == 0b1001 && op3 == 0b000011) { d.op = Arm64Op::BLRAB; return; }
        }
    }
}

void decode_dp_reg(std::uint32_t raw, DecodedInsn& d) noexcept {
    d.sf = static_cast<std::uint8_t>(bits(raw, 31, 31));
    d.rd = static_cast<std::uint8_t>(bits(raw, 4, 0));
    d.rn = static_cast<std::uint8_t>(bits(raw, 9, 5));
    d.rm = static_cast<std::uint8_t>(bits(raw, 20, 16));

    // PAC data-processing (2 source) / PACGA: 1001 1010 110 Rm 001100 Rn Rd
    if ((raw & 0xFFE0'FC00U) == 0x9AC0'3000U) {
        d.op = Arm64Op::PACGA;
        d.sf = 1;
        return;
    }

    // PAC data-processing (1 source): 1101 1010 1100 0001 000x xxxx Rn Rd
    if ((raw & 0xFFFF'E000U) == 0xDAC1'0000U) {
        const std::uint32_t op1 = bits(raw, 12, 10);
        const std::uint32_t z = bits(raw, 11, 11);
        const std::uint32_t k = bits(raw, 10, 10);
        const std::uint32_t opcode = bits(raw, 15, 10);
        (void)op1; (void)z; (void)k;
        d.sf = 1;
        switch (opcode) {
            case 0b000000: d.op = Arm64Op::PACIA; return;
            case 0b000001: d.op = Arm64Op::PACIB; return;
            case 0b000010: d.op = Arm64Op::PACDA; return;
            case 0b000011: d.op = Arm64Op::PACDB; return;
            case 0b000100: d.op = Arm64Op::AUTIA; return;
            case 0b000101: d.op = Arm64Op::AUTIB; return;
            case 0b000110: d.op = Arm64Op::AUTDA; return;
            case 0b000111: d.op = Arm64Op::AUTDB; return;
            case 0b001000: d.op = Arm64Op::PACIZA; return;
            case 0b001001: d.op = Arm64Op::PACIZB; return;
            case 0b001010: d.op = Arm64Op::PACDZA; return;
            case 0b001011: d.op = Arm64Op::PACDZB; return;
            case 0b001100: d.op = Arm64Op::AUTIZA; return;
            case 0b001101: d.op = Arm64Op::AUTIZB; return;
            case 0b001110: d.op = Arm64Op::AUTDZA; return;
            case 0b001111: d.op = Arm64Op::AUTDZB; return;
            case 0b010000: d.op = Arm64Op::XPACI; return;
            case 0b010001: d.op = Arm64Op::XPACD; return;
            default: break;
        }
    }

    // Logical (shifted register)
    if ((raw & 0x1F00'0000U) == 0x0A00'0000U) {
        d.shift_type = static_cast<std::uint8_t>(bits(raw, 23, 22));
        d.shift_amt = static_cast<std::uint8_t>(bits(raw, 15, 10));
        const std::uint32_t opc = bits(raw, 30, 29);
        const std::uint32_t n = bits(raw, 21, 21);
        d.set_flags = static_cast<std::uint8_t>(opc == 3);
        const std::uint32_t sel = (opc << 1) | n;
        switch (sel) {
            case 0: d.op = Arm64Op::AND_REG; break;
            case 1: d.op = Arm64Op::BIC_REG; break;
            case 2: d.op = Arm64Op::ORR_REG; break;
            case 3: d.op = Arm64Op::ORN_REG; break;
            case 4: d.op = Arm64Op::EOR_REG; break;
            case 5: d.op = Arm64Op::EON_REG; break;
            case 6: d.op = Arm64Op::ANDS_REG; break;
            case 7: d.op = Arm64Op::BICS_REG; break;
            default: break;
        }
        return;
    }

    // Add/sub (shifted register)
    if ((raw & 0x1F20'0000U) == 0x0B00'0000U) {
        d.shift_type = static_cast<std::uint8_t>(bits(raw, 23, 22));
        d.shift_amt = static_cast<std::uint8_t>(bits(raw, 15, 10));
        const std::uint32_t op = bits(raw, 30, 30);
        const std::uint32_t s = bits(raw, 29, 29);
        d.set_flags = static_cast<std::uint8_t>(s);
        d.op = op ? (s ? Arm64Op::SUBS_REG : Arm64Op::SUB_REG)
                  : (s ? Arm64Op::ADDS_REG : Arm64Op::ADD_REG);
        return;
    }

    // Add/sub (extended register)
    if ((raw & 0x1F20'0000U) == 0x0B20'0000U) {
        d.extend_type = static_cast<std::uint8_t>(bits(raw, 15, 13));
        d.shift_amt = static_cast<std::uint8_t>(bits(raw, 12, 10));
        const std::uint32_t op = bits(raw, 30, 30);
        const std::uint32_t s = bits(raw, 29, 29);
        d.set_flags = static_cast<std::uint8_t>(s);
        d.op = op ? (s ? Arm64Op::SUBS_EXT : Arm64Op::SUB_EXT)
                  : (s ? Arm64Op::ADDS_EXT : Arm64Op::ADD_EXT);
        return;
    }

    // Add/sub with carry: ADC/ADCS/SBC/SBCS
    if ((raw & 0x1FE0'FC00U) == 0x1A00'0000U) {
        const std::uint32_t op = bits(raw, 30, 30);
        const std::uint32_t s = bits(raw, 29, 29);
        d.set_flags = static_cast<std::uint8_t>(s);
        d.op = op ? (s ? Arm64Op::SBCS : Arm64Op::SBC)
                  : (s ? Arm64Op::ADCS : Arm64Op::ADC);
        return;
    }

    // Conditional compare (reg/imm): CCMN / CCMP
    if ((raw & 0x1FE0'0400U) == 0x1A40'0000U) {
        d.cond = static_cast<std::uint8_t>(bits(raw, 15, 12));
        d.imm = static_cast<std::int64_t>(bits(raw, 3, 0)); // nzcv
        d.is_vector = static_cast<std::uint8_t>(bits(raw, 11, 11)); // 1 = imm5 in rm
        d.op = bits(raw, 30, 30) ? Arm64Op::CCMP : Arm64Op::CCMN;
        d.set_flags = 1;
        return;
    }

    // Conditional select: CSEL/CSINC/CSINV/CSNEG
    if ((raw & 0x1FE0'0800U) == 0x1A80'0000U) {
        d.cond = static_cast<std::uint8_t>(bits(raw, 15, 12));
        const std::uint32_t op = bits(raw, 30, 30);
        const std::uint32_t o2 = bits(raw, 10, 10);
        if (!op && !o2) d.op = Arm64Op::CSEL;
        else if (!op && o2) d.op = Arm64Op::CSINC;
        else if (op && !o2) d.op = Arm64Op::CSINV;
        else d.op = Arm64Op::CSNEG;
        return;
    }

    // Data-processing (2 source): UDIV/SDIV/LSLV/LSRV/ASRV/RORV
    if ((raw & 0x5FE0'0000U) == 0x1AC0'0000U) {
        const std::uint32_t opcode = bits(raw, 15, 10);
        switch (opcode) {
            case 2: d.op = Arm64Op::UDIV; return;
            case 3: d.op = Arm64Op::SDIV; return;
            case 8: d.op = Arm64Op::LSLV; return;
            case 9: d.op = Arm64Op::LSRV; return;
            case 10: d.op = Arm64Op::ASRV; return;
            case 11: d.op = Arm64Op::RORV; return;
            default: break;
        }
    }

    // Data-processing (1 source): RBIT/REV16/REV32/REV/CLZ/CLS
    if ((raw & 0x5FE0'0000U) == 0x5AC0'0000U) {
        const std::uint32_t opcode = bits(raw, 15, 10);
        switch (opcode) {
            case 0: d.op = Arm64Op::RBIT; return;
            case 1: d.op = Arm64Op::REV16; return;
            case 2: d.op = d.sf ? Arm64Op::REV32 : Arm64Op::REV; return;
            case 3: d.op = Arm64Op::REV; return;
            case 4: d.op = Arm64Op::CLZ; return;
            case 5: d.op = Arm64Op::CLS; return;
            default: break;
        }
    }

    // Data-processing (3 source): MADD/MSUB/SMADDL/UMADDL/SMULH/UMULH
    if ((raw & 0x1F00'0000U) == 0x1B00'0000U) {
        d.ra = static_cast<std::uint8_t>(bits(raw, 14, 10));
        const std::uint32_t op31 = bits(raw, 23, 21);
        const std::uint32_t o0 = bits(raw, 15, 15);
        switch (op31) {
            case 0: d.op = o0 ? Arm64Op::MSUB : Arm64Op::MADD; return;
            case 1: d.op = o0 ? Arm64Op::SMSUBL : Arm64Op::SMADDL; return;
            case 2: d.op = Arm64Op::SMULH; return;
            case 5: d.op = o0 ? Arm64Op::UMSUBL : Arm64Op::UMADDL; return;
            case 6: d.op = Arm64Op::UMULH; return;
            default: break;
        }
    }
}

void decode_load_store(std::uint32_t raw, DecodedInsn& d) noexcept {
    d.rt = static_cast<std::uint8_t>(bits(raw, 4, 0));
    d.rn = static_cast<std::uint8_t>(bits(raw, 9, 5));
    const std::uint32_t sz_bits = bits(raw, 31, 30);
    d.size = static_cast<std::uint8_t>(1U << sz_bits);
    const std::uint32_t v = bits(raw, 26, 26);

    // Load/Store Exclusive & Ordered (LDXR/STXR/LDAXR/STLXR/LDAR/STLR)
    if ((raw & 0x3F00'0000U) == 0x0800'0000U) {
        d.rs = static_cast<std::uint8_t>(bits(raw, 20, 16));
        d.rt2 = static_cast<std::uint8_t>(bits(raw, 14, 10));
        const std::uint32_t o2 = bits(raw, 23, 23);
        const std::uint32_t l = bits(raw, 22, 22);
        const std::uint32_t o1 = bits(raw, 21, 21);
        const std::uint32_t o0 = bits(raw, 15, 15);
        d.acquire = static_cast<std::uint8_t>(l && o0);
        d.release = static_cast<std::uint8_t>(!l && o0);
        d.sf = static_cast<std::uint8_t>(sz_bits == 3);
        if (o2 == 0 && o1 == 0) {
            if (l) d.op = o0 ? Arm64Op::LDAXR : Arm64Op::LDXR;
            else d.op = o0 ? Arm64Op::STLXR : Arm64Op::STXR;
            return;
        }
        if (o2 == 1 && o1 == 0 && o0 == 1) {
            d.op = l ? Arm64Op::LDAR : Arm64Op::STLR;
            return;
        }
        if (o2 == 0 && o1 == 1) { // CAS
            d.op = Arm64Op::CAS;
            d.acquire = static_cast<std::uint8_t>(l);
            d.release = static_cast<std::uint8_t>(o0);
            return;
        }
    }

    // LSE Atomic memory operations (LDADD/LDCLR/LDEOR/LDSET/LDSMAX/LDSMIN/LDUMAX/LDUMIN/SWP)
    if ((raw & 0x3B20'0C00U) == 0x3820'0000U) {
        d.rs = static_cast<std::uint8_t>(bits(raw, 20, 16));
        d.acquire = static_cast<std::uint8_t>(bits(raw, 23, 23));
        d.release = static_cast<std::uint8_t>(bits(raw, 22, 22));
        d.sf = static_cast<std::uint8_t>(sz_bits == 3);
        const std::uint32_t opc = bits(raw, 15, 12);
        switch (opc) {
            case 0b0000: d.op = Arm64Op::LDADD; return;
            case 0b0001: d.op = Arm64Op::LDCLR; return;
            case 0b0010: d.op = Arm64Op::LDEOR; return;
            case 0b0011: d.op = Arm64Op::LDSET; return;
            case 0b0100: d.op = Arm64Op::LDSMAX; return;
            case 0b0101: d.op = Arm64Op::LDSMIN; return;
            case 0b0110: d.op = Arm64Op::LDUMAX; return;
            case 0b0111: d.op = Arm64Op::LDUMIN; return;
            case 0b1000: d.op = Arm64Op::SWP; return;
            default: break;
        }
    }

    // PAC LDRAA / LDRAB: 1111 1000 0x1 imm9 W 1 Rn Rt
    if ((raw & 0xFF20'0400U) == 0xF820'0400U) {
        d.size = 8;
        d.sf = 1;
        d.writeback = static_cast<std::uint8_t>(bits(raw, 11, 11));
        d.pre_index = d.writeback;
        const std::uint64_t s = bits(raw, 22, 22);
        const std::uint64_t imm9 = bits(raw, 20, 12);
        d.imm = sign_ext((s << 9) | imm9, 10) * 8;
        d.op = bits(raw, 23, 23) ? Arm64Op::LDRAB : Arm64Op::LDRAA;
        return;
    }

    // NEON Load/Store multiple structures (LD1-4 / ST1-4)
    if ((raw & 0xBFFF'0000U) == 0x0C00'0000U || (raw & 0xBFFF'0000U) == 0x0C40'0000U) {
        d.q_bit = static_cast<std::uint8_t>(bits(raw, 30, 30));
        d.is_vector = 1;
        d.size = static_cast<std::uint8_t>(1U << bits(raw, 11, 10));
        const bool is_load = (bits(raw, 22, 22) != 0);
        const std::uint32_t opcode = bits(raw, 15, 12);
        switch (opcode) {
            case 0b0111: d.op = is_load ? Arm64Op::VEC_LD1 : Arm64Op::VEC_ST1; return;
            case 0b1000: d.op = is_load ? Arm64Op::VEC_LD2 : Arm64Op::VEC_ST2; return;
            case 0b0100: d.op = is_load ? Arm64Op::VEC_LD3 : Arm64Op::VEC_ST3; return;
            case 0b0000: d.op = is_load ? Arm64Op::VEC_LD4 : Arm64Op::VEC_ST4; return;
            default: d.op = is_load ? Arm64Op::VEC_LD1 : Arm64Op::VEC_ST1; return;
        }
    }

    // Load register (literal)
    if ((raw & 0x3B00'0000U) == 0x1800'0000U) {
        const std::uint32_t opc = bits(raw, 31, 30);
        d.imm = sign_ext(bits(raw, 23, 5), 19) * 4;
        if (v) {
            d.is_vector = 1;
            d.size = static_cast<std::uint8_t>(opc == 0 ? 4 : (opc == 1 ? 8 : 16));
            d.op = Arm64Op::LDR_FP;
        } else {
            d.size = static_cast<std::uint8_t>(opc == 0 ? 4 : 8);
            d.is_signed = static_cast<std::uint8_t>(opc == 2);
            d.op = Arm64Op::LDR_LIT;
        }
        return;
    }

    // Load/Store pair (LDP / STP)
    if ((raw & 0x3A00'0000U) == 0x2800'0000U) {
        d.rt2 = static_cast<std::uint8_t>(bits(raw, 14, 10));
        const std::uint32_t opc = bits(raw, 31, 30);
        const std::uint32_t mode = bits(raw, 24, 23);
        const bool is_load = (bits(raw, 22, 22) != 0);
        d.post_index = static_cast<std::uint8_t>(mode == 1);
        d.pre_index = static_cast<std::uint8_t>(mode == 3);
        d.writeback = static_cast<std::uint8_t>(mode == 1 || mode == 3);
        if (v) {
            d.is_vector = 1;
            d.size = static_cast<std::uint8_t>(4U << opc);
            d.op = is_load ? Arm64Op::LDP_FP : Arm64Op::STP_FP;
        } else {
            d.size = static_cast<std::uint8_t>(opc == 2 ? 8 : 4);
            d.is_signed = static_cast<std::uint8_t>(opc == 1);
            d.sf = static_cast<std::uint8_t>(opc == 2);
            d.op = is_load ? Arm64Op::LDP : Arm64Op::STP;
        }
        d.imm = sign_ext(bits(raw, 21, 15), 7) * d.size;
        return;
    }

    // Load/Store register (unsigned immediate)
    if ((raw & 0x3B00'0000U) == 0x3900'0000U) {
        const std::uint32_t opc = bits(raw, 31, 30);
        const std::uint32_t op = bits(raw, 23, 22);
        const std::uint64_t imm12 = bits(raw, 21, 10);
        if (v) {
            d.is_vector = 1;
            const bool is_q = (opc == 0 && (op & 2) != 0);
            d.size = static_cast<std::uint8_t>(is_q ? 16 : (1U << opc));
            d.imm = static_cast<std::int64_t>(imm12 * d.size);
            d.op = (op & 1) ? Arm64Op::LDR_FP : Arm64Op::STR_FP;
            return;
        }
        d.imm = static_cast<std::int64_t>(imm12 * d.size);
        if (op == 0) {
            d.op = (d.size == 1) ? Arm64Op::STRB_IMM
                 : (d.size == 2) ? Arm64Op::STRH_IMM
                                 : Arm64Op::STR_IMM;
        } else if (op == 1) {
            d.op = (d.size == 1) ? Arm64Op::LDRB_IMM
                 : (d.size == 2) ? Arm64Op::LDRH_IMM
                                 : Arm64Op::LDR_IMM;
        } else {
            d.is_signed = 1;
            d.sf = static_cast<std::uint8_t>(op == 2);
            d.op = (d.size == 1) ? Arm64Op::LDRSB_IMM
                 : (d.size == 2) ? Arm64Op::LDRSH_IMM
                                 : Arm64Op::LDRSW_IMM;
        }
        return;
    }

    // Load/Store register (unscaled / pre / post immediate)
    if ((raw & 0x3B20'0000U) == 0x3800'0000U) {
        const std::uint32_t mode = bits(raw, 11, 10);
        const std::uint32_t op = bits(raw, 23, 22);
        d.imm = sign_ext(bits(raw, 20, 12), 9);
        d.post_index = static_cast<std::uint8_t>(mode == 1);
        d.pre_index = static_cast<std::uint8_t>(mode == 3);
        d.writeback = static_cast<std::uint8_t>(mode == 1 || mode == 3);
        if (v) {
            d.is_vector = 1;
            const std::uint32_t opc = bits(raw, 31, 30);
            d.size = static_cast<std::uint8_t>((opc == 0 && (op & 2)) ? 16 : (1U << opc));
            d.op = (op & 1) ? Arm64Op::LDR_FP : Arm64Op::STR_FP;
            return;
        }
        d.op = (op == 0) ? Arm64Op::STUR : Arm64Op::LDUR;
        if (op >= 2) {
            d.is_signed = 1;
            d.sf = static_cast<std::uint8_t>(op == 2);
        }
        return;
    }

    // Load/Store register (register offset)
    if ((raw & 0x3B20'0C00U) == 0x3820'0800U) {
        d.rm = static_cast<std::uint8_t>(bits(raw, 20, 16));
        d.extend_type = static_cast<std::uint8_t>(bits(raw, 15, 13));
        d.shift_amt = static_cast<std::uint8_t>(bits(raw, 12, 12));
        const std::uint32_t op = bits(raw, 23, 22);
        if (v) {
            d.is_vector = 1;
            d.op = (op & 1) ? Arm64Op::LDR_FP : Arm64Op::STR_FP;
            return;
        }
        d.op = (op == 0) ? Arm64Op::STR_REG : Arm64Op::LDR_REG;
        if (op >= 2) d.is_signed = 1;
        return;
    }
}

void decode_fp_simd(std::uint32_t raw, DecodedInsn& d) noexcept {
    d.rd = static_cast<std::uint8_t>(bits(raw, 4, 0));
    d.rn = static_cast<std::uint8_t>(bits(raw, 9, 5));
    d.rm = static_cast<std::uint8_t>(bits(raw, 20, 16));
    d.q_bit = static_cast<std::uint8_t>(bits(raw, 30, 30));
    d.is_vector = 1;

    // Crypto AES: 0100 1110 0010 1000 010x x10 Rn Rd
    if ((raw & 0xFFFF'FC00U) == 0x4E28'4800U) { d.op = Arm64Op::AESE; return; }
    if ((raw & 0xFFFF'FC00U) == 0x4E28'5800U) { d.op = Arm64Op::AESD; return; }
    if ((raw & 0xFFFF'FC00U) == 0x4E28'6800U) { d.op = Arm64Op::AESMC; return; }
    if ((raw & 0xFFFF'FC00U) == 0x4E28'7800U) { d.op = Arm64Op::AESIMC; return; }

    // Crypto SHA1
    if ((raw & 0xFFFF'FC00U) == 0x5E28'0800U) { d.op = Arm64Op::SHA1H; return; }
    if ((raw & 0xFFE0'FC00U) == 0x5E00'0000U) { d.op = Arm64Op::SHA1C; return; }
    if ((raw & 0xFFE0'FC00U) == 0x5E00'1000U) { d.op = Arm64Op::SHA1P; return; }
    if ((raw & 0xFFE0'FC00U) == 0x5E00'2000U) { d.op = Arm64Op::SHA1M; return; }
    if ((raw & 0xFFE0'FC00U) == 0x5E00'3000U) { d.op = Arm64Op::SHA1SU0; return; }
    if ((raw & 0xFFFF'FC00U) == 0x5E28'1800U) { d.op = Arm64Op::SHA1SU1; return; }

    // Crypto SHA256
    if ((raw & 0xFFE0'FC00U) == 0x5E00'4000U) { d.op = Arm64Op::SHA256H; return; }
    if ((raw & 0xFFE0'FC00U) == 0x5E00'5000U) { d.op = Arm64Op::SHA256H2; return; }
    if ((raw & 0xFFFF'FC00U) == 0x5E28'2800U) { d.op = Arm64Op::SHA256SU0; return; }
    if ((raw & 0xFFE0'FC00U) == 0x5E00'6000U) { d.op = Arm64Op::SHA256SU1; return; }

    // FJCVTZS (ARMv8.3 JS convert): 0001 1110 0111 1110 0000 00 Rn Rd
    if ((raw & 0xFFFF'FC00U) == 0x1E7E'0000U) {
        d.op = Arm64Op::FJCVTZS;
        d.is_vector = 0;
        d.sf = 0;
        return;
    }

    // Scalar FP <-> GP conversions (FMOV, FCVTZS, FCVTZU, SCVTF, UCVTF)
    if ((raw & 0x5F20'FC00U) == 0x1E20'0000U) {
        d.sf = static_cast<std::uint8_t>(bits(raw, 31, 31));
        d.size = static_cast<std::uint8_t>(bits(raw, 23, 22)); // ftype: 0=S, 1=D, 3=H
        d.is_vector = 0;
        const std::uint32_t rmode = bits(raw, 20, 19);
        const std::uint32_t opcode = bits(raw, 18, 16);
        if (rmode == 0 && opcode == 0b110) { d.op = Arm64Op::FMOV_GP_FP; return; }
        if (rmode == 0 && opcode == 0b111) { d.op = Arm64Op::FMOV_GP_FP; return; }
        if (rmode == 0 && opcode == 0b010) { d.op = Arm64Op::SCVTF; return; }
        if (rmode == 0 && opcode == 0b011) { d.op = Arm64Op::UCVTF; return; }
        if (rmode == 0b11 && opcode == 0b000) { d.op = Arm64Op::FCVTZS; return; }
        if (rmode == 0b11 && opcode == 0b001) { d.op = Arm64Op::FCVTZU; return; }
    }

    // Scalar FP data-processing (1 source): FMOV/FABS/FNEG/FSQRT/FCVT
    if ((raw & 0xFF20'7C00U) == 0x1E20'4000U) {
        d.size = static_cast<std::uint8_t>(bits(raw, 23, 22));
        d.is_vector = 0;
        const std::uint32_t opc = bits(raw, 20, 15);
        switch (opc) {
            case 0: d.op = Arm64Op::FMOV_FP_FP; return;
            case 1: d.op = Arm64Op::FABS; return;
            case 2: d.op = Arm64Op::FNEG; return;
            case 3: d.op = Arm64Op::FSQRT; return;
            case 4: case 5: case 7: d.op = Arm64Op::FCVT; d.hw = static_cast<std::uint8_t>(opc & 3); return;
            default: break;
        }
    }

    // Scalar FP compare: FCMP / FCMPE
    if ((raw & 0xFF20'3C00U) == 0x1E20'2000U) {
        d.size = static_cast<std::uint8_t>(bits(raw, 23, 22));
        d.is_vector = 0;
        d.set_flags = 1;
        d.imm = static_cast<std::int64_t>(bits(raw, 3, 3)); // 1 = compare with 0.0
        d.op = bits(raw, 4, 4) ? Arm64Op::FCMPE : Arm64Op::FCMP;
        return;
    }

    // Scalar FP conditional select: FCSEL
    if ((raw & 0xFF20'0C00U) == 0x1E20'0C00U) {
        d.size = static_cast<std::uint8_t>(bits(raw, 23, 22));
        d.cond = static_cast<std::uint8_t>(bits(raw, 15, 12));
        d.is_vector = 0;
        d.op = Arm64Op::FCSEL;
        return;
    }

    // Scalar FP immediate: FMOV imm8
    if ((raw & 0xFF20'1C00U) == 0x1E20'1000U) {
        d.size = static_cast<std::uint8_t>(bits(raw, 23, 22));
        d.imm = static_cast<std::int64_t>(bits(raw, 20, 13));
        d.is_vector = 0;
        d.op = Arm64Op::FMOV_IMM;
        return;
    }

    // Scalar FP data-processing (2 source): FADD/FSUB/FMUL/FDIV
    if ((raw & 0xFF20'0C00U) == 0x1E20'0800U) {
        d.size = static_cast<std::uint8_t>(bits(raw, 23, 22));
        d.is_vector = 0;
        const std::uint32_t opc = bits(raw, 15, 12);
        switch (opc) {
            case 0: d.op = Arm64Op::FMUL; return;
            case 1: d.op = Arm64Op::FDIV; return;
            case 2: d.op = Arm64Op::FADD; return;
            case 3: d.op = Arm64Op::FSUB; return;
            default: break;
        }
    }

    // Scalar FP data-processing (3 source): FMADD/FMSUB
    if ((raw & 0xFF20'0000U) == 0x1F00'0000U) {
        d.size = static_cast<std::uint8_t>(bits(raw, 23, 22));
        d.ra = static_cast<std::uint8_t>(bits(raw, 14, 10));
        d.is_vector = 0;
        const std::uint32_t o0 = bits(raw, 15, 15);
        d.op = o0 ? Arm64Op::FMSUB : Arm64Op::FMADD;
        return;
    }

    // AdvSIMD modified immediate: MOVI
    if ((raw & 0x9FF8'0000U) == 0x0F00'0000U) {
        const std::uint64_t abc = bits(raw, 18, 16);
        const std::uint64_t defgh = bits(raw, 9, 5);
        d.imm = static_cast<std::int64_t>((abc << 5) | defgh);
        d.shift_amt = static_cast<std::uint8_t>(bits(raw, 15, 12)); // cmode
        d.op = Arm64Op::VEC_MOVI;
        return;
    }

    // AdvSIMD copy: DUP (general), DUP (element), UMOV, INS
    if ((raw & 0x9FE0'8400U) == 0x0E00'0400U) {
        const std::uint32_t imm5 = bits(raw, 20, 16);
        const std::uint32_t imm4 = bits(raw, 14, 11);
        d.imm = static_cast<std::int64_t>(imm5);
        d.shift_amt = static_cast<std::uint8_t>(imm4);
        const std::uint32_t op = bits(raw, 29, 29);
        if (op == 0 && imm4 == 0b0001) { d.op = Arm64Op::VEC_DUP_GP; return; }
        if (op == 0 && imm4 == 0b0000) { d.op = Arm64Op::VEC_DUP_ELEM; return; }
        if (op == 0 && imm4 == 0b0111) { d.op = Arm64Op::VEC_UMOV; return; }
        if (op == 1) { d.op = Arm64Op::VEC_INS; return; }
    }

    // AdvSIMD 2-reg misc: CNT
    if ((raw & 0xBF3F'FC00U) == 0x0E20'5800U) {
        d.op = Arm64Op::VEC_CNT;
        return;
    }

    // AdvSIMD 3-diff: PMULL
    if ((raw & 0xBF20'FC00U) == 0x0E20'E000U) {
        d.size = static_cast<std::uint8_t>(bits(raw, 23, 22));
        d.op = Arm64Op::VEC_PMULL;
        return;
    }

    // AdvSIMD 3-same: ADD, SUB, MUL, AND, BIC, ORR, ORN, EOR, BSL
    if ((raw & 0x9F20'0400U) == 0x0E20'0400U) {
        d.size = static_cast<std::uint8_t>(bits(raw, 23, 22)); // 0=B,1=H,2=S,3=D
        const std::uint32_t u = bits(raw, 29, 29);
        const std::uint32_t opcode = bits(raw, 15, 11);
        if (opcode == 0b10000) { d.op = u ? Arm64Op::VEC_SUB : Arm64Op::VEC_ADD; return; }
        if (opcode == 0b10011 && !u) { d.op = Arm64Op::VEC_MUL; return; }
        if (opcode == 0b00011) {
            if (!u && d.size == 0) { d.op = Arm64Op::VEC_AND; return; }
            if (!u && d.size == 1) { d.op = Arm64Op::VEC_BIC; return; }
            if (!u && d.size == 2) { d.op = Arm64Op::VEC_ORR; return; }
            if (!u && d.size == 3) { d.op = Arm64Op::VEC_ORN; return; }
            if (u && d.size == 0) { d.op = Arm64Op::VEC_EOR; return; }
            if (u && d.size == 1) { d.op = Arm64Op::VEC_BSL; return; }
        }
    }
}

} // namespace

std::uint64_t decode_bitmask_imm(std::uint8_t sf,
                                 std::uint8_t n,
                                 std::uint8_t immr,
                                 std::uint8_t imms) noexcept {
    const int reg_size = sf ? 64 : 32;
    const std::uint32_t not_imms = (~static_cast<std::uint32_t>(imms)) & 0x3FU;
    const std::uint32_t combined = (static_cast<std::uint32_t>(n) << 6) | not_imms;
    if (combined == 0) {
        return 0;
    }
    const int len = 31 - std::countl_zero(combined);
    if (len < 1) {
        return 0;
    }
    const int esize = 1 << len;
    const int levels = esize - 1;
    const int s = static_cast<int>(imms) & levels;
    const int r = static_cast<int>(immr) & levels;

    std::uint64_t welem = (s == 63) ? ~0ULL : ((1ULL << (s + 1)) - 1ULL);
    if (r != 0) {
        if (esize == 64) {
            welem = std::rotr(welem, r);
        } else {
            const std::uint64_t mask = (1ULL << esize) - 1ULL;
            welem = ((welem >> r) | (welem << (esize - r))) & mask;
        }
    }

    std::uint64_t result = 0;
    for (int i = 0; i < reg_size; i += esize) {
        result |= (welem << i);
    }
    return sf ? result : (result & 0xFFFF'FFFFULL);
}

DecodedInsn decode_arm64(std::uint32_t raw) noexcept {
    DecodedInsn d{};
    d.raw = raw;
    const std::uint32_t op0 = bits(raw, 28, 25);

    if ((op0 & 0b1110) == 0b1000) {
        decode_dp_imm(raw, d);
    } else if ((op0 & 0b1110) == 0b1010) {
        decode_branch_sys(raw, d);
    } else if ((op0 & 0b0101) == 0b0100) {
        decode_load_store(raw, d);
    } else if ((op0 & 0b0111) == 0b0101) {
        decode_dp_reg(raw, d);
    } else if ((op0 & 0b0111) == 0b0111) {
        decode_fp_simd(raw, d);
    }
    return d;
}

std::string format_arm64(const DecodedInsn& insn, std::uint64_t pc) {
    char buf[128]{};
    const char r = insn.sf ? 'x' : 'w';
    switch (insn.op) {
        case Arm64Op::NOP:
        case Arm64Op::RETAA:
        case Arm64Op::RETAB:
        case Arm64Op::CLREX:
        case Arm64Op::YIELD:
        case Arm64Op::WFE:
        case Arm64Op::WFI:
        case Arm64Op::SEV:
        case Arm64Op::SEVL:
            return op_name(insn.op);
        case Arm64Op::B:
        case Arm64Op::BL:
            std::snprintf(buf, sizeof(buf), "%s #0x%llx",
                          op_name(insn.op),
                          static_cast<unsigned long long>(pc + static_cast<std::uint64_t>(insn.imm)));
            return buf;
        case Arm64Op::B_COND:
            std::snprintf(buf, sizeof(buf), "b.%s #0x%llx",
                          cond_name(insn.cond),
                          static_cast<unsigned long long>(pc + static_cast<std::uint64_t>(insn.imm)));
            return buf;
        case Arm64Op::SVC:
        case Arm64Op::BRK:
        case Arm64Op::HLT:
            std::snprintf(buf, sizeof(buf), "%s #0x%llx",
                          op_name(insn.op), static_cast<unsigned long long>(insn.imm));
            return buf;
        case Arm64Op::ADR:
        case Arm64Op::ADRP:
            std::snprintf(buf, sizeof(buf), "%s x%u, #0x%llx",
                          op_name(insn.op), insn.rd,
                          static_cast<unsigned long long>(
                              (insn.op == Arm64Op::ADRP ? (pc & ~0xFFFULL) : pc) +
                              static_cast<std::uint64_t>(insn.imm)));
            return buf;
        case Arm64Op::ADD_IMM:
        case Arm64Op::ADDS_IMM:
        case Arm64Op::SUB_IMM:
        case Arm64Op::SUBS_IMM:
            std::snprintf(buf, sizeof(buf), "%s %c%u, %c%u, #0x%llx",
                          op_name(insn.op), r, insn.rd, r, insn.rn,
                          static_cast<unsigned long long>(insn.imm));
            return buf;
        case Arm64Op::MOVZ:
        case Arm64Op::MOVN:
        case Arm64Op::MOVK:
            std::snprintf(buf, sizeof(buf), "%s %c%u, #0x%llx, lsl #%u",
                          op_name(insn.op), r, insn.rd,
                          static_cast<unsigned long long>(insn.imm),
                          static_cast<unsigned>(insn.hw * 16));
            return buf;
        case Arm64Op::RET:
        case Arm64Op::BR:
        case Arm64Op::BLR:
            std::snprintf(buf, sizeof(buf), "%s x%u", op_name(insn.op), insn.rn);
            return buf;
        case Arm64Op::Unknown:
            std::snprintf(buf, sizeof(buf), ".inst 0x%08x", insn.raw);
            return buf;
        default:
            std::snprintf(buf, sizeof(buf), "%s %c%u, %c%u, %c%u",
                          op_name(insn.op), r, insn.rd, r, insn.rn, r, insn.rm);
            return buf;
    }
}

} // namespace winxnu::jit
