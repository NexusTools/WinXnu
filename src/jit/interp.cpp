// SPDX-License-Identifier: GPL-3.0-or-later
#include "jit/interp.h"

#include "jit/arm64_decode.h"
#include "jit/pac_emu.h"

#include <array>
#include <bit>
#include <cmath>
#include <cstring>

namespace winxnu::jit {
namespace {

constexpr std::uint32_t kFlagN = 1U << 31;
constexpr std::uint32_t kFlagZ = 1U << 30;
constexpr std::uint32_t kFlagC = 1U << 29;
constexpr std::uint32_t kFlagV = 1U << 28;

[[nodiscard]] constexpr std::uint64_t read_gpr(const Arm64CpuState& s, std::uint8_t r, bool sp_mode = false) noexcept {
    if (r < 31) return s.x[r];
    return sp_mode ? s.sp : 0ULL;
}

constexpr void write_gpr(Arm64CpuState& s, std::uint8_t r, std::uint64_t val, std::uint8_t sf, bool sp_mode = false) noexcept {
    const std::uint64_t masked = sf ? val : (val & 0xFFFF'FFFFULL);
    if (r < 31) s.x[r] = masked;
    else if (sp_mode) s.sp = masked;
}

[[nodiscard]] constexpr bool eval_cond(std::uint32_t nzcv, std::uint8_t cond) noexcept {
    const bool n = (nzcv & kFlagN) != 0;
    const bool z = (nzcv & kFlagZ) != 0;
    const bool c = (nzcv & kFlagC) != 0;
    const bool v = (nzcv & kFlagV) != 0;
    bool res = false;
    switch (cond >> 1) {
        case 0: res = z; break;
        case 1: res = c; break;
        case 2: res = n; break;
        case 3: res = v; break;
        case 4: res = c && !z; break;
        case 5: res = (n == v); break;
        case 6: res = (n == v) && !z; break;
        case 7: res = true; break;
        default: break;
    }
    return ((cond & 1U) != 0 && (cond >> 1) != 7) ? !res : res;
}

struct AddResult {
    std::uint64_t value;
    std::uint32_t nzcv;
};

[[nodiscard]] constexpr AddResult add_with_carry(std::uint64_t a,
                                                 std::uint64_t b,
                                                 std::uint64_t carry_in,
                                                 std::uint8_t sf) noexcept {
    if (sf) {
        const std::uint64_t s1 = a + b;
        const bool c1 = s1 < a;
        const std::uint64_t res = s1 + carry_in;
        const bool c2 = res < s1;
        const bool c = c1 || c2;
        const bool v = ((~(a ^ b)) & (a ^ res) & (1ULL << 63)) != 0;
        std::uint32_t flags = 0;
        if (res & (1ULL << 63)) flags |= kFlagN;
        if (res == 0) flags |= kFlagZ;
        if (c) flags |= kFlagC;
        if (v) flags |= kFlagV;
        return {res, flags};
    }
    const std::uint32_t a32 = static_cast<std::uint32_t>(a);
    const std::uint32_t b32 = static_cast<std::uint32_t>(b);
    const std::uint64_t sum = static_cast<std::uint64_t>(a32) + b32 + carry_in;
    const std::uint32_t res = static_cast<std::uint32_t>(sum);
    const bool c = (sum >> 32) != 0;
    const bool v = ((~(a32 ^ b32)) & (a32 ^ res) & (1U << 31)) != 0;
    std::uint32_t flags = 0;
    if (res & (1U << 31)) flags |= kFlagN;
    if (res == 0) flags |= kFlagZ;
    if (c) flags |= kFlagC;
    if (v) flags |= kFlagV;
    return {static_cast<std::uint64_t>(res), flags};
}

[[nodiscard]] constexpr std::uint64_t shift_reg(std::uint64_t val,
                                                std::uint8_t type,
                                                std::uint8_t amt,
                                                std::uint8_t sf) noexcept {
    if (!sf) val &= 0xFFFF'FFFFULL;
    const unsigned width = sf ? 64U : 32U;
    const unsigned s = static_cast<unsigned>(amt) % width;
    if (s == 0) return val;
    switch (type) {
        case 0: return sf ? (val << s) : ((val << s) & 0xFFFF'FFFFULL);
        case 1: return val >> s;
        case 2:
            if (sf) return static_cast<std::uint64_t>(static_cast<std::int64_t>(val) >> s);
            return static_cast<std::uint64_t>(static_cast<std::uint32_t>(static_cast<std::int32_t>(val) >> s));
        case 3:
            if (sf) return std::rotr(val, static_cast<int>(s));
            return static_cast<std::uint64_t>(std::rotr(static_cast<std::uint32_t>(val), static_cast<int>(s)));
        default: return val;
    }
}

[[nodiscard]] constexpr std::uint64_t extend_reg(std::uint64_t val,
                                                 std::uint8_t ext,
                                                 std::uint8_t shift,
                                                 std::uint8_t sf) noexcept {
    std::uint64_t v = 0;
    switch (ext) {
        case 0: v = val & 0xFFULL; break; // UXTB
        case 1: v = val & 0xFFFFULL; break; // UXTH
        case 2: v = val & 0xFFFF'FFFFULL; break; // UXTW
        case 3: v = val; break; // UXTX
        case 4: v = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int8_t>(val))); break; // SXTB
        case 5: v = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int16_t>(val))); break; // SXTH
        case 6: v = static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(val))); break; // SXTW
        case 7: v = val; break; // SXTX
        default: v = val; break;
    }
    v <<= shift;
    return sf ? v : (v & 0xFFFF'FFFFULL);
}

[[nodiscard]] constexpr std::uint32_t logic_nzcv(std::uint64_t res, std::uint8_t sf) noexcept {
    std::uint32_t flags = 0;
    const std::uint64_t sign = sf ? (1ULL << 63) : (1ULL << 31);
    const std::uint64_t masked = sf ? res : (res & 0xFFFF'FFFFULL);
    if (masked & sign) flags |= kFlagN;
    if (masked == 0) flags |= kFlagZ;
    return flags;
}

template <typename T>
[[nodiscard]] T read_vec_fp(const Arm64CpuState& s, std::uint8_t idx) noexcept {
    T val{};
    std::memcpy(&val, s.v[idx], sizeof(T));
    return val;
}

template <typename T>
void write_vec_fp(Arm64CpuState& s, std::uint8_t idx, T val) noexcept {
    std::memset(s.v[idx], 0, 16);
    std::memcpy(s.v[idx], &val, sizeof(T));
}

// IEEE-754 half-precision (FP16) <-> single-precision (FP32) helpers
[[nodiscard]] float fp16_to_fp32(std::uint16_t h) noexcept {
    const std::uint32_t sign = (static_cast<std::uint32_t>(h) >> 15) << 31;
    std::uint32_t exp = (static_cast<std::uint32_t>(h) >> 10) & 0x1FU;
    std::uint32_t mant = static_cast<std::uint32_t>(h) & 0x3FFU;
    std::uint32_t f = 0;
    if (exp == 0) {
        if (mant == 0) {
            f = sign;
        } else {
            exp = 1;
            while ((mant & 0x400U) == 0) {
                mant <<= 1;
                --exp;
            }
            mant &= 0x3FFU;
            f = sign | ((exp + 127 - 15) << 23) | (mant << 13);
        }
    } else if (exp == 31) {
        f = sign | 0x7F80'0000U | (mant << 13);
    } else {
        f = sign | ((exp + 127 - 15) << 23) | (mant << 13);
    }
    return std::bit_cast<float>(f);
}

[[nodiscard]] std::uint16_t fp32_to_fp16(float fv) noexcept {
    const std::uint32_t f = std::bit_cast<std::uint32_t>(fv);
    const std::uint16_t sign = static_cast<std::uint16_t>((f >> 16) & 0x8000U);
    const std::int32_t exp = static_cast<std::int32_t>((f >> 23) & 0xFFU) - 127 + 15;
    std::uint32_t mant = f & 0x7F'FFFFU;
    if (exp <= 0) {
        if (exp < -10) return sign;
        mant |= 0x80'0000U;
        return static_cast<std::uint16_t>(sign | (mant >> (14 - exp)));
    }
    if (exp >= 31) {
        return static_cast<std::uint16_t>(sign | 0x7C00U | (mant ? 0x200U : 0U));
    }
    return static_cast<std::uint16_t>(sign | (static_cast<std::uint32_t>(exp) << 10) | (mant >> 13));
}

// AES S-box & inverse S-box
constexpr std::array<std::uint8_t, 256> kAesSbox = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

constexpr std::array<std::uint8_t, 256> kAesInvSbox = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

[[nodiscard]] constexpr std::uint8_t gf_mul(std::uint8_t a, std::uint8_t b) noexcept {
    std::uint8_t p = 0;
    for (int i = 0; i < 8; ++i) {
        if (b & 1U) p ^= a;
        const bool hi = (a & 0x80U) != 0;
        a <<= 1;
        if (hi) a ^= 0x1BU;
        b >>= 1;
    }
    return p;
}

void aes_shift_rows(std::uint8_t s[16]) noexcept {
    const std::uint8_t t[16] = {
        s[0], s[5], s[10], s[15],
        s[4], s[9], s[14], s[3],
        s[8], s[13], s[2], s[7],
        s[12], s[1], s[6], s[11]
    };
    std::memcpy(s, t, 16);
}

void aes_inv_shift_rows(std::uint8_t s[16]) noexcept {
    const std::uint8_t t[16] = {
        s[0], s[13], s[10], s[7],
        s[4], s[1], s[14], s[11],
        s[8], s[5], s[2], s[15],
        s[12], s[9], s[6], s[3]
    };
    std::memcpy(s, t, 16);
}

void aes_mix_columns(std::uint8_t s[16]) noexcept {
    for (int c = 0; c < 4; ++c) {
        const std::uint8_t a0 = s[c * 4 + 0];
        const std::uint8_t a1 = s[c * 4 + 1];
        const std::uint8_t a2 = s[c * 4 + 2];
        const std::uint8_t a3 = s[c * 4 + 3];
        s[c * 4 + 0] = static_cast<std::uint8_t>(gf_mul(a0, 2) ^ gf_mul(a1, 3) ^ a2 ^ a3);
        s[c * 4 + 1] = static_cast<std::uint8_t>(a0 ^ gf_mul(a1, 2) ^ gf_mul(a2, 3) ^ a3);
        s[c * 4 + 2] = static_cast<std::uint8_t>(a0 ^ a1 ^ gf_mul(a2, 2) ^ gf_mul(a3, 3));
        s[c * 4 + 3] = static_cast<std::uint8_t>(gf_mul(a0, 3) ^ a1 ^ a2 ^ gf_mul(a3, 2));
    }
}

void aes_inv_mix_columns(std::uint8_t s[16]) noexcept {
    for (int c = 0; c < 4; ++c) {
        const std::uint8_t a0 = s[c * 4 + 0];
        const std::uint8_t a1 = s[c * 4 + 1];
        const std::uint8_t a2 = s[c * 4 + 2];
        const std::uint8_t a3 = s[c * 4 + 3];
        s[c * 4 + 0] = static_cast<std::uint8_t>(gf_mul(a0, 14) ^ gf_mul(a1, 11) ^ gf_mul(a2, 13) ^ gf_mul(a3, 9));
        s[c * 4 + 1] = static_cast<std::uint8_t>(gf_mul(a0, 9) ^ gf_mul(a1, 14) ^ gf_mul(a2, 11) ^ gf_mul(a3, 13));
        s[c * 4 + 2] = static_cast<std::uint8_t>(gf_mul(a0, 13) ^ gf_mul(a1, 9) ^ gf_mul(a2, 14) ^ gf_mul(a3, 11));
        s[c * 4 + 3] = static_cast<std::uint8_t>(gf_mul(a0, 11) ^ gf_mul(a1, 13) ^ gf_mul(a2, 9) ^ gf_mul(a3, 14));
    }
}

[[nodiscard]] std::uint64_t read_le_sized(const InterpMemory& mem, std::uint64_t addr, std::size_t size, bool& ok) noexcept {
    std::uint64_t val = 0;
    ok = mem.read(addr, &val, size);
    return val;
}

bool write_le_sized(const InterpMemory& mem, std::uint64_t addr, std::uint64_t val, std::size_t size) noexcept {
    return mem.write(addr, &val, size);
}

[[nodiscard]] constexpr std::uint64_t sign_extend_sized(std::uint64_t val, std::size_t size) noexcept {
    switch (size) {
        case 1: return static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int8_t>(val)));
        case 2: return static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int16_t>(val)));
        case 4: return static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(val)));
        default: return val;
    }
}

} // namespace

bool InterpMemory::read(std::uint64_t addr, void* out, std::size_t size) const noexcept {
    if (read_fn != nullptr) {
        return read_fn(addr, out, size, ctx);
    }
    if (addr == 0) {
        return false;
    }
    std::memcpy(out, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(addr)), size);
    return true;
}

bool InterpMemory::write(std::uint64_t addr, const void* in, std::size_t size) const noexcept {
    if (write_fn != nullptr) {
        return write_fn(addr, in, size, ctx);
    }
    if (addr == 0) {
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(addr)), in, size);
    return true;
}

bool Tier0Interp::step(Arm64CpuState& s) const noexcept {
    std::uint32_t raw = 0;
    if (!mem_.read(s.pc, &raw, 4)) {
        s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault);
        return false;
    }
    const DecodedInsn d = decode_arm64(raw);
    const std::uint64_t next_pc = s.pc + 4;
    const bool strict = (s.strict_pac != 0);

    switch (d.op) {
        case Arm64Op::NOP:
        case Arm64Op::YIELD:
        case Arm64Op::WFE:
        case Arm64Op::WFI:
        case Arm64Op::SEV:
        case Arm64Op::SEVL:
        case Arm64Op::HINT:
        case Arm64Op::DMB:
        case Arm64Op::DSB:
        case Arm64Op::ISB:
            s.pc = next_pc;
            return true;

        case Arm64Op::CLREX:
            s.excl_size = 0;
            s.pc = next_pc;
            return true;

        case Arm64Op::SVC:
            s.svc_imm = static_cast<std::uint32_t>(d.imm);
            s.exit_reason = static_cast<std::uint32_t>(ExitReason::Svc);
            s.pc = next_pc;
            if (svc_cb_ != nullptr) {
                return svc_cb_(s, s.svc_imm, svc_ctx_);
            }
            return false;

        case Arm64Op::BRK:
            s.svc_imm = static_cast<std::uint32_t>(d.imm);
            s.exit_reason = static_cast<std::uint32_t>(ExitReason::Brk);
            return false;

        case Arm64Op::HLT:
            s.svc_imm = static_cast<std::uint32_t>(d.imm);
            s.exit_reason = static_cast<std::uint32_t>(ExitReason::Hlt);
            return false;

        case Arm64Op::MRS:
            if (d.sys_reg == 0x5E82U) write_gpr(s, d.rt, s.tpidr_el0, 1);
            else if (d.sys_reg == 0x5E83U) write_gpr(s, d.rt, s.tpidrro_el0, 1);
            else if (d.sys_reg == 0x5A10U) write_gpr(s, d.rt, s.nzcv, 1);
            else write_gpr(s, d.rt, 0, 1);
            s.pc = next_pc;
            return true;

        case Arm64Op::MSR:
            if (d.sys_reg == 0x5E82U) s.tpidr_el0 = read_gpr(s, d.rt);
            else if (d.sys_reg == 0x5A10U) s.nzcv = static_cast<std::uint32_t>(read_gpr(s, d.rt)) & 0xF000'0000U;
            s.pc = next_pc;
            return true;

        // PC-rel addressing
        case Arm64Op::ADR:
            write_gpr(s, d.rd, s.pc + static_cast<std::uint64_t>(d.imm), 1);
            s.pc = next_pc;
            return true;
        case Arm64Op::ADRP:
            write_gpr(s, d.rd, (s.pc & ~0xFFFULL) + static_cast<std::uint64_t>(d.imm), 1);
            s.pc = next_pc;
            return true;

        // Add/Sub immediate
        case Arm64Op::ADD_IMM:
            write_gpr(s, d.rd, read_gpr(s, d.rn, true) + static_cast<std::uint64_t>(d.imm), d.sf, true);
            s.pc = next_pc;
            return true;
        case Arm64Op::ADDS_IMM: {
            const auto r = add_with_carry(read_gpr(s, d.rn, true), static_cast<std::uint64_t>(d.imm), 0, d.sf);
            write_gpr(s, d.rd, r.value, d.sf, false);
            s.nzcv = r.nzcv;
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::SUB_IMM:
            write_gpr(s, d.rd, read_gpr(s, d.rn, true) - static_cast<std::uint64_t>(d.imm), d.sf, true);
            s.pc = next_pc;
            return true;
        case Arm64Op::SUBS_IMM: {
            const std::uint64_t rhs = ~static_cast<std::uint64_t>(d.imm);
            const auto r = add_with_carry(read_gpr(s, d.rn, true), rhs, 1, d.sf);
            write_gpr(s, d.rd, r.value, d.sf, false);
            s.nzcv = r.nzcv;
            s.pc = next_pc;
            return true;
        }

        // Logical immediate
        case Arm64Op::AND_IMM:
            write_gpr(s, d.rd, read_gpr(s, d.rn) & static_cast<std::uint64_t>(d.imm), d.sf, true);
            s.pc = next_pc;
            return true;
        case Arm64Op::ORR_IMM:
            write_gpr(s, d.rd, read_gpr(s, d.rn) | static_cast<std::uint64_t>(d.imm), d.sf, true);
            s.pc = next_pc;
            return true;
        case Arm64Op::EOR_IMM:
            write_gpr(s, d.rd, read_gpr(s, d.rn) ^ static_cast<std::uint64_t>(d.imm), d.sf, true);
            s.pc = next_pc;
            return true;
        case Arm64Op::ANDS_IMM: {
            const std::uint64_t res = read_gpr(s, d.rn) & static_cast<std::uint64_t>(d.imm);
            write_gpr(s, d.rd, res, d.sf, false);
            s.nzcv = logic_nzcv(res, d.sf);
            s.pc = next_pc;
            return true;
        }

        // Move wide immediate
        case Arm64Op::MOVZ:
            write_gpr(s, d.rd, static_cast<std::uint64_t>(d.imm) << (d.hw * 16), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::MOVN:
            write_gpr(s, d.rd, ~(static_cast<std::uint64_t>(d.imm) << (d.hw * 16)), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::MOVK: {
            const int sh = d.hw * 16;
            const std::uint64_t mask = 0xFFFFULL << sh;
            const std::uint64_t cur = read_gpr(s, d.rd);
            write_gpr(s, d.rd, (cur & ~mask) | (static_cast<std::uint64_t>(d.imm) << sh), d.sf);
            s.pc = next_pc;
            return true;
        }

        // Bitfield (SBFM / BFM / UBFM)
        case Arm64Op::SBFM:
        case Arm64Op::BFM:
        case Arm64Op::UBFM: {
            const int width = d.sf ? 64 : 32;
            const std::uint64_t src = d.sf ? read_gpr(s, d.rn) : (read_gpr(s, d.rn) & 0xFFFF'FFFFULL);
            const std::uint64_t dst = (d.op == Arm64Op::BFM) ? read_gpr(s, d.rd) : 0ULL;
            std::uint64_t out = 0;
            if (d.imms >= d.immr) {
                const int len = d.imms - d.immr + 1;
                const std::uint64_t field_mask = (len == 64) ? ~0ULL : ((1ULL << len) - 1ULL);
                const std::uint64_t field = (src >> d.immr) & field_mask;
                if (d.op == Arm64Op::SBFM) {
                    const int sh = 64 - len;
                    out = static_cast<std::uint64_t>(static_cast<std::int64_t>(field << sh) >> sh);
                } else if (d.op == Arm64Op::UBFM) {
                    out = field;
                } else {
                    out = (dst & ~field_mask) | field;
                }
            } else {
                const int lsb = width - d.immr;
                const int len = d.imms + 1;
                const std::uint64_t field_mask = (len == 64) ? ~0ULL : ((1ULL << len) - 1ULL);
                const std::uint64_t field = src & field_mask;
                if (d.op == Arm64Op::SBFM) {
                    const int sh = 64 - len;
                    const std::uint64_t sext = static_cast<std::uint64_t>(static_cast<std::int64_t>(field << sh) >> sh);
                    out = sext << lsb;
                } else if (d.op == Arm64Op::UBFM) {
                    out = field << lsb;
                } else {
                    out = (dst & ~(field_mask << lsb)) | (field << lsb);
                }
            }
            write_gpr(s, d.rd, out, d.sf);
            s.pc = next_pc;
            return true;
        }

        case Arm64Op::EXTR: {
            const unsigned width = d.sf ? 64U : 32U;
            const std::uint64_t hi = read_gpr(s, d.rn);
            const std::uint64_t lo = read_gpr(s, d.rm);
            const unsigned lsb = d.imms % width;
            std::uint64_t out = 0;
            if (lsb == 0) out = lo;
            else if (d.sf) out = (lo >> lsb) | (hi << (64U - lsb));
            else out = ((lo & 0xFFFF'FFFFULL) >> lsb) | ((hi & 0xFFFF'FFFFULL) << (32U - lsb));
            write_gpr(s, d.rd, out, d.sf);
            s.pc = next_pc;
            return true;
        }

        // Branches
        case Arm64Op::B:
            s.pc = s.pc + static_cast<std::uint64_t>(d.imm);
            return true;
        case Arm64Op::BL:
            s.x[30] = next_pc;
            s.pc = s.pc + static_cast<std::uint64_t>(d.imm);
            return true;
        case Arm64Op::B_COND:
            s.pc = eval_cond(s.nzcv, d.cond) ? (s.pc + static_cast<std::uint64_t>(d.imm)) : next_pc;
            return true;
        case Arm64Op::CBZ: {
            const std::uint64_t v = d.sf ? read_gpr(s, d.rt) : (read_gpr(s, d.rt) & 0xFFFF'FFFFULL);
            s.pc = (v == 0) ? (s.pc + static_cast<std::uint64_t>(d.imm)) : next_pc;
            return true;
        }
        case Arm64Op::CBNZ: {
            const std::uint64_t v = d.sf ? read_gpr(s, d.rt) : (read_gpr(s, d.rt) & 0xFFFF'FFFFULL);
            s.pc = (v != 0) ? (s.pc + static_cast<std::uint64_t>(d.imm)) : next_pc;
            return true;
        }
        case Arm64Op::TBZ:
            s.pc = ((read_gpr(s, d.rt) >> d.shift_amt) & 1ULL) == 0
                ? (s.pc + static_cast<std::uint64_t>(d.imm)) : next_pc;
            return true;
        case Arm64Op::TBNZ:
            s.pc = ((read_gpr(s, d.rt) >> d.shift_amt) & 1ULL) != 0
                ? (s.pc + static_cast<std::uint64_t>(d.imm)) : next_pc;
            return true;
        case Arm64Op::BR:
            s.pc = strip_pac_ptr(read_gpr(s, d.rn));
            return true;
        case Arm64Op::BLR:
            s.x[30] = next_pc;
            s.pc = strip_pac_ptr(read_gpr(s, d.rn));
            return true;
        case Arm64Op::RET:
            s.pc = strip_pac_ptr(read_gpr(s, d.rn));
            return true;

        // PAC (arm64e)
        case Arm64Op::PACIA:
        case Arm64Op::PACIB:
            write_gpr(s, d.rd, pac_sign(read_gpr(s, d.rd), read_gpr(s, d.rn, true), s.pac_key_ia, false, strict), 1);
            s.pc = next_pc;
            return true;
        case Arm64Op::PACIZA:
        case Arm64Op::PACIZB:
            write_gpr(s, d.rd, pac_sign(read_gpr(s, d.rd), 0, s.pac_key_ia, false, strict), 1);
            s.pc = next_pc;
            return true;
        case Arm64Op::PACDA:
        case Arm64Op::PACDB:
            write_gpr(s, d.rd, pac_sign(read_gpr(s, d.rd), read_gpr(s, d.rn, true), s.pac_key_da, true, strict), 1);
            s.pc = next_pc;
            return true;
        case Arm64Op::PACDZA:
        case Arm64Op::PACDZB:
            write_gpr(s, d.rd, pac_sign(read_gpr(s, d.rd), 0, s.pac_key_da, true, strict), 1);
            s.pc = next_pc;
            return true;
        case Arm64Op::AUTIA:
        case Arm64Op::AUTIB:
            write_gpr(s, d.rd, pac_auth(read_gpr(s, d.rd), read_gpr(s, d.rn, true), s.pac_key_ia, false, strict), 1);
            s.pc = next_pc;
            return true;
        case Arm64Op::AUTIZA:
        case Arm64Op::AUTIZB:
            write_gpr(s, d.rd, pac_auth(read_gpr(s, d.rd), 0, s.pac_key_ia, false, strict), 1);
            s.pc = next_pc;
            return true;
        case Arm64Op::AUTDA:
        case Arm64Op::AUTDB:
            write_gpr(s, d.rd, pac_auth(read_gpr(s, d.rd), read_gpr(s, d.rn, true), s.pac_key_da, true, strict), 1);
            s.pc = next_pc;
            return true;
        case Arm64Op::AUTDZA:
        case Arm64Op::AUTDZB:
            write_gpr(s, d.rd, pac_auth(read_gpr(s, d.rd), 0, s.pac_key_da, true, strict), 1);
            s.pc = next_pc;
            return true;
        case Arm64Op::XPACI:
        case Arm64Op::XPACD:
            write_gpr(s, d.rd, strip_pac_ptr(read_gpr(s, d.rd)), 1);
            s.pc = next_pc;
            return true;
        case Arm64Op::PACGA:
            write_gpr(s, d.rd, pacga_siphash(s.pac_key_ga[0], s.pac_key_ga[1], read_gpr(s, d.rn), read_gpr(s, d.rm, true)), 1);
            s.pc = next_pc;
            return true;
        case Arm64Op::BRAA:
        case Arm64Op::BRAB:
            s.pc = pac_auth(read_gpr(s, d.rn), read_gpr(s, d.rm, true), s.pac_key_ia, false, strict);
            return true;
        case Arm64Op::BRAAZ:
        case Arm64Op::BRABZ:
            s.pc = pac_auth(read_gpr(s, d.rn), 0, s.pac_key_ia, false, strict);
            return true;
        case Arm64Op::BLRAA:
        case Arm64Op::BLRAB:
            s.x[30] = next_pc;
            s.pc = pac_auth(read_gpr(s, d.rn), read_gpr(s, d.rm, true), s.pac_key_ia, false, strict);
            return true;
        case Arm64Op::BLRAAZ:
        case Arm64Op::BLRABZ:
            s.x[30] = next_pc;
            s.pc = pac_auth(read_gpr(s, d.rn), 0, s.pac_key_ia, false, strict);
            return true;
        case Arm64Op::RETAA:
        case Arm64Op::RETAB:
            s.pc = pac_auth(s.x[30], s.sp, s.pac_key_ia, false, strict);
            return true;
        case Arm64Op::LDRAA:
        case Arm64Op::LDRAB: {
            const std::uint64_t base = pac_auth(read_gpr(s, d.rn, true), 0, s.pac_key_da, true, strict);
            const std::uint64_t addr = base + static_cast<std::uint64_t>(d.imm);
            bool ok = false;
            const std::uint64_t val = read_le_sized(mem_, addr, 8, ok);
            if (!ok) { s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault); return false; }
            write_gpr(s, d.rt, val, 1);
            if (d.writeback) write_gpr(s, d.rn, addr, 1, true);
            s.pc = next_pc;
            return true;
        }

        // Data Processing - Register
        case Arm64Op::ADD_REG:
            write_gpr(s, d.rd, read_gpr(s, d.rn) + shift_reg(read_gpr(s, d.rm), d.shift_type, d.shift_amt, d.sf), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::ADDS_REG: {
            const auto r = add_with_carry(read_gpr(s, d.rn), shift_reg(read_gpr(s, d.rm), d.shift_type, d.shift_amt, d.sf), 0, d.sf);
            write_gpr(s, d.rd, r.value, d.sf);
            s.nzcv = r.nzcv;
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::SUB_REG:
            write_gpr(s, d.rd, read_gpr(s, d.rn) - shift_reg(read_gpr(s, d.rm), d.shift_type, d.shift_amt, d.sf), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::SUBS_REG: {
            const std::uint64_t rhs = ~shift_reg(read_gpr(s, d.rm), d.shift_type, d.shift_amt, d.sf);
            const auto r = add_with_carry(read_gpr(s, d.rn), rhs, 1, d.sf);
            write_gpr(s, d.rd, r.value, d.sf);
            s.nzcv = r.nzcv;
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::ADD_EXT:
            write_gpr(s, d.rd, read_gpr(s, d.rn, true) + extend_reg(read_gpr(s, d.rm), d.extend_type, d.shift_amt, d.sf), d.sf, true);
            s.pc = next_pc;
            return true;
        case Arm64Op::ADDS_EXT: {
            const auto r = add_with_carry(read_gpr(s, d.rn, true), extend_reg(read_gpr(s, d.rm), d.extend_type, d.shift_amt, d.sf), 0, d.sf);
            write_gpr(s, d.rd, r.value, d.sf);
            s.nzcv = r.nzcv;
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::SUB_EXT:
            write_gpr(s, d.rd, read_gpr(s, d.rn, true) - extend_reg(read_gpr(s, d.rm), d.extend_type, d.shift_amt, d.sf), d.sf, true);
            s.pc = next_pc;
            return true;
        case Arm64Op::SUBS_EXT: {
            const std::uint64_t rhs = ~extend_reg(read_gpr(s, d.rm), d.extend_type, d.shift_amt, d.sf);
            const auto r = add_with_carry(read_gpr(s, d.rn, true), rhs, 1, d.sf);
            write_gpr(s, d.rd, r.value, d.sf);
            s.nzcv = r.nzcv;
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::ADC:
        case Arm64Op::ADCS: {
            const std::uint64_t cin = (s.nzcv & kFlagC) ? 1ULL : 0ULL;
            const auto r = add_with_carry(read_gpr(s, d.rn), read_gpr(s, d.rm), cin, d.sf);
            write_gpr(s, d.rd, r.value, d.sf);
            if (d.set_flags) s.nzcv = r.nzcv;
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::SBC:
        case Arm64Op::SBCS: {
            const std::uint64_t cin = (s.nzcv & kFlagC) ? 1ULL : 0ULL;
            const auto r = add_with_carry(read_gpr(s, d.rn), ~read_gpr(s, d.rm), cin, d.sf);
            write_gpr(s, d.rd, r.value, d.sf);
            if (d.set_flags) s.nzcv = r.nzcv;
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::AND_REG:
            write_gpr(s, d.rd, read_gpr(s, d.rn) & shift_reg(read_gpr(s, d.rm), d.shift_type, d.shift_amt, d.sf), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::BIC_REG:
            write_gpr(s, d.rd, read_gpr(s, d.rn) & ~shift_reg(read_gpr(s, d.rm), d.shift_type, d.shift_amt, d.sf), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::ORR_REG:
            write_gpr(s, d.rd, read_gpr(s, d.rn) | shift_reg(read_gpr(s, d.rm), d.shift_type, d.shift_amt, d.sf), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::ORN_REG:
            write_gpr(s, d.rd, read_gpr(s, d.rn) | ~shift_reg(read_gpr(s, d.rm), d.shift_type, d.shift_amt, d.sf), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::EOR_REG:
            write_gpr(s, d.rd, read_gpr(s, d.rn) ^ shift_reg(read_gpr(s, d.rm), d.shift_type, d.shift_amt, d.sf), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::EON_REG:
            write_gpr(s, d.rd, read_gpr(s, d.rn) ^ ~shift_reg(read_gpr(s, d.rm), d.shift_type, d.shift_amt, d.sf), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::ANDS_REG: {
            const std::uint64_t res = read_gpr(s, d.rn) & shift_reg(read_gpr(s, d.rm), d.shift_type, d.shift_amt, d.sf);
            write_gpr(s, d.rd, res, d.sf);
            s.nzcv = logic_nzcv(res, d.sf);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::BICS_REG: {
            const std::uint64_t res = read_gpr(s, d.rn) & ~shift_reg(read_gpr(s, d.rm), d.shift_type, d.shift_amt, d.sf);
            write_gpr(s, d.rd, res, d.sf);
            s.nzcv = logic_nzcv(res, d.sf);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::LSLV:
            write_gpr(s, d.rd, shift_reg(read_gpr(s, d.rn), 0, static_cast<std::uint8_t>(read_gpr(s, d.rm)), d.sf), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::LSRV:
            write_gpr(s, d.rd, shift_reg(read_gpr(s, d.rn), 1, static_cast<std::uint8_t>(read_gpr(s, d.rm)), d.sf), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::ASRV:
            write_gpr(s, d.rd, shift_reg(read_gpr(s, d.rn), 2, static_cast<std::uint8_t>(read_gpr(s, d.rm)), d.sf), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::RORV:
            write_gpr(s, d.rd, shift_reg(read_gpr(s, d.rn), 3, static_cast<std::uint8_t>(read_gpr(s, d.rm)), d.sf), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::MADD:
            write_gpr(s, d.rd, read_gpr(s, d.ra) + read_gpr(s, d.rn) * read_gpr(s, d.rm), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::MSUB:
            write_gpr(s, d.rd, read_gpr(s, d.ra) - read_gpr(s, d.rn) * read_gpr(s, d.rm), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::UDIV: {
            const std::uint64_t a = d.sf ? read_gpr(s, d.rn) : (read_gpr(s, d.rn) & 0xFFFF'FFFFULL);
            const std::uint64_t b = d.sf ? read_gpr(s, d.rm) : (read_gpr(s, d.rm) & 0xFFFF'FFFFULL);
            write_gpr(s, d.rd, b == 0 ? 0ULL : (a / b), d.sf);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::SDIV: {
            const std::int64_t a = d.sf ? static_cast<std::int64_t>(read_gpr(s, d.rn))
                                        : static_cast<std::int32_t>(read_gpr(s, d.rn));
            const std::int64_t b = d.sf ? static_cast<std::int64_t>(read_gpr(s, d.rm))
                                        : static_cast<std::int32_t>(read_gpr(s, d.rm));
            std::int64_t res = 0;
            if (b != 0) {
                if (d.sf && a == INT64_MIN && b == -1) res = INT64_MIN;
                else if (!d.sf && a == INT32_MIN && b == -1) res = INT32_MIN;
                else res = a / b;
            }
            write_gpr(s, d.rd, static_cast<std::uint64_t>(res), d.sf);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::CSEL:
            write_gpr(s, d.rd, eval_cond(s.nzcv, d.cond) ? read_gpr(s, d.rn) : read_gpr(s, d.rm), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::CSINC:
            write_gpr(s, d.rd, eval_cond(s.nzcv, d.cond) ? read_gpr(s, d.rn) : (read_gpr(s, d.rm) + 1), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::CSINV:
            write_gpr(s, d.rd, eval_cond(s.nzcv, d.cond) ? read_gpr(s, d.rn) : ~read_gpr(s, d.rm), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::CSNEG:
            write_gpr(s, d.rd, eval_cond(s.nzcv, d.cond) ? read_gpr(s, d.rn) : (0ULL - read_gpr(s, d.rm)), d.sf);
            s.pc = next_pc;
            return true;
        case Arm64Op::CCMP:
        case Arm64Op::CCMN: {
            if (eval_cond(s.nzcv, d.cond)) {
                const std::uint64_t rhs_raw = d.is_vector ? static_cast<std::uint64_t>(d.rm) : read_gpr(s, d.rm);
                const std::uint64_t rhs = (d.op == Arm64Op::CCMP) ? ~rhs_raw : rhs_raw;
                const std::uint64_t cin = (d.op == Arm64Op::CCMP) ? 1ULL : 0ULL;
                s.nzcv = add_with_carry(read_gpr(s, d.rn), rhs, cin, d.sf).nzcv;
            } else {
                s.nzcv = static_cast<std::uint32_t>(d.imm) << 28;
            }
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::CLZ: {
            const std::uint64_t v = read_gpr(s, d.rn);
            write_gpr(s, d.rd, d.sf ? static_cast<std::uint64_t>(std::countl_zero(v))
                                    : static_cast<std::uint64_t>(std::countl_zero(static_cast<std::uint32_t>(v))), d.sf);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::REV: {
            const std::uint64_t v = read_gpr(s, d.rn);
            std::uint64_t out = 0;
            if (d.sf) {
                for (int i = 0; i < 8; ++i) out |= ((v >> (i * 8)) & 0xFFULL) << ((7 - i) * 8);
            } else {
                for (int i = 0; i < 4; ++i) out |= ((v >> (i * 8)) & 0xFFULL) << ((3 - i) * 8);
            }
            write_gpr(s, d.rd, out, d.sf);
            s.pc = next_pc;
            return true;
        }

        // Loads & Stores
        case Arm64Op::LDR_IMM:
        case Arm64Op::LDRB_IMM:
        case Arm64Op::LDRH_IMM:
        case Arm64Op::LDRSB_IMM:
        case Arm64Op::LDRSH_IMM:
        case Arm64Op::LDRSW_IMM:
        case Arm64Op::LDUR: {
            const std::uint64_t base = read_gpr(s, d.rn, true);
            const std::uint64_t addr = d.post_index ? base : (base + static_cast<std::uint64_t>(d.imm));
            bool ok = false;
            std::uint64_t val = read_le_sized(mem_, addr, d.size, ok);
            if (!ok) { s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault); return false; }
            if (d.is_signed) val = sign_extend_sized(val, d.size);
            write_gpr(s, d.rt, val, d.sf);
            if (d.writeback) write_gpr(s, d.rn, base + static_cast<std::uint64_t>(d.imm), 1, true);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::STR_IMM:
        case Arm64Op::STRB_IMM:
        case Arm64Op::STRH_IMM:
        case Arm64Op::STUR: {
            const std::uint64_t base = read_gpr(s, d.rn, true);
            const std::uint64_t addr = d.post_index ? base : (base + static_cast<std::uint64_t>(d.imm));
            if (!write_le_sized(mem_, addr, read_gpr(s, d.rt), d.size)) {
                s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault);
                return false;
            }
            if (d.writeback) write_gpr(s, d.rn, base + static_cast<std::uint64_t>(d.imm), 1, true);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::LDR_LIT: {
            const std::uint64_t addr = s.pc + static_cast<std::uint64_t>(d.imm);
            bool ok = false;
            std::uint64_t val = read_le_sized(mem_, addr, d.size, ok);
            if (!ok) { s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault); return false; }
            if (d.is_signed) val = sign_extend_sized(val, d.size);
            write_gpr(s, d.rt, val, d.size == 8 || d.is_signed);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::LDP: {
            const std::uint64_t base = read_gpr(s, d.rn, true);
            const std::uint64_t addr = d.post_index ? base : (base + static_cast<std::uint64_t>(d.imm));
            bool ok1 = false;
            bool ok2 = false;
            std::uint64_t v1 = read_le_sized(mem_, addr, d.size, ok1);
            std::uint64_t v2 = read_le_sized(mem_, addr + d.size, d.size, ok2);
            if (!ok1 || !ok2) { s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault); return false; }
            if (d.is_signed) { v1 = sign_extend_sized(v1, d.size); v2 = sign_extend_sized(v2, d.size); }
            write_gpr(s, d.rt, v1, d.sf || d.is_signed);
            write_gpr(s, d.rt2, v2, d.sf || d.is_signed);
            if (d.writeback) write_gpr(s, d.rn, base + static_cast<std::uint64_t>(d.imm), 1, true);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::STP: {
            const std::uint64_t base = read_gpr(s, d.rn, true);
            const std::uint64_t addr = d.post_index ? base : (base + static_cast<std::uint64_t>(d.imm));
            if (!write_le_sized(mem_, addr, read_gpr(s, d.rt), d.size) ||
                !write_le_sized(mem_, addr + d.size, read_gpr(s, d.rt2), d.size)) {
                s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault);
                return false;
            }
            if (d.writeback) write_gpr(s, d.rn, base + static_cast<std::uint64_t>(d.imm), 1, true);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::LDAR: {
            const std::uint64_t addr = read_gpr(s, d.rn, true);
            bool ok = false;
            const std::uint64_t val = read_le_sized(mem_, addr, d.size, ok);
            if (!ok) { s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault); return false; }
            write_gpr(s, d.rt, val, d.sf);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::STLR: {
            const std::uint64_t addr = read_gpr(s, d.rn, true);
            if (!write_le_sized(mem_, addr, read_gpr(s, d.rt), d.size)) {
                s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault);
                return false;
            }
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::LDXR:
        case Arm64Op::LDAXR: {
            const std::uint64_t addr = read_gpr(s, d.rn, true);
            bool ok = false;
            const std::uint64_t val = read_le_sized(mem_, addr, d.size, ok);
            if (!ok) { s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault); return false; }
            s.excl_addr = addr;
            s.excl_val_lo = val;
            s.excl_val_hi = 0;
            s.excl_size = d.size;
            write_gpr(s, d.rt, val, d.sf);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::STXR:
        case Arm64Op::STLXR: {
            const std::uint64_t addr = read_gpr(s, d.rn, true);
            if (s.excl_size == d.size && s.excl_addr == addr) {
                bool ok = false;
                const std::uint64_t cur = read_le_sized(mem_, addr, d.size, ok);
                if (ok && cur == s.excl_val_lo && write_le_sized(mem_, addr, read_gpr(s, d.rt), d.size)) {
                    write_gpr(s, d.rs, 0, 0); // success
                } else {
                    write_gpr(s, d.rs, 1, 0); // failure
                }
            } else {
                write_gpr(s, d.rs, 1, 0); // failure
            }
            s.excl_size = 0;
            s.pc = next_pc;
            return true;
        }

        // LSE Atomics
        case Arm64Op::LDADD:
        case Arm64Op::LDCLR:
        case Arm64Op::LDEOR:
        case Arm64Op::LDSET:
        case Arm64Op::LDSMAX:
        case Arm64Op::LDSMIN:
        case Arm64Op::LDUMAX:
        case Arm64Op::LDUMIN:
        case Arm64Op::SWP: {
            const std::uint64_t addr = read_gpr(s, d.rn, true);
            bool ok = false;
            const std::uint64_t old_val = read_le_sized(mem_, addr, d.size, ok);
            if (!ok) { s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault); return false; }
            const std::uint64_t arg = read_gpr(s, d.rs);
            std::uint64_t new_val = old_val;
            switch (d.op) {
                case Arm64Op::LDADD: new_val = old_val + arg; break;
                case Arm64Op::LDCLR: new_val = old_val & ~arg; break;
                case Arm64Op::LDEOR: new_val = old_val ^ arg; break;
                case Arm64Op::LDSET: new_val = old_val | arg; break;
                case Arm64Op::SWP: new_val = arg; break;
                case Arm64Op::LDUMAX: new_val = (old_val > arg) ? old_val : arg; break;
                case Arm64Op::LDUMIN: new_val = (old_val < arg) ? old_val : arg; break;
                case Arm64Op::LDSMAX: {
                    const std::int64_t oa = static_cast<std::int64_t>(sign_extend_sized(old_val, d.size));
                    const std::int64_t ob = static_cast<std::int64_t>(sign_extend_sized(arg, d.size));
                    new_val = static_cast<std::uint64_t>(oa > ob ? oa : ob);
                    break;
                }
                case Arm64Op::LDSMIN: {
                    const std::int64_t oa = static_cast<std::int64_t>(sign_extend_sized(old_val, d.size));
                    const std::int64_t ob = static_cast<std::int64_t>(sign_extend_sized(arg, d.size));
                    new_val = static_cast<std::uint64_t>(oa < ob ? oa : ob);
                    break;
                }
                default: break;
            }
            if (!write_le_sized(mem_, addr, new_val, d.size)) {
                s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault);
                return false;
            }
            write_gpr(s, d.rt, old_val, d.sf);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::CAS: {
            const std::uint64_t addr = read_gpr(s, d.rn, true);
            bool ok = false;
            const std::uint64_t old_val = read_le_sized(mem_, addr, d.size, ok);
            if (!ok) { s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault); return false; }
            const std::uint64_t mask = (d.size == 8) ? ~0ULL : ((1ULL << (d.size * 8)) - 1ULL);
            if ((old_val & mask) == (read_gpr(s, d.rs) & mask)) {
                if (!write_le_sized(mem_, addr, read_gpr(s, d.rt), d.size)) {
                    s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault);
                    return false;
                }
            }
            write_gpr(s, d.rs, old_val, d.sf);
            s.pc = next_pc;
            return true;
        }

        // Scalar FP (incl. FP16 & FJCVTZS)
        case Arm64Op::FADD:
        case Arm64Op::FSUB:
        case Arm64Op::FMUL:
        case Arm64Op::FDIV: {
            if (d.size == 1) { // FP64
                const double a = read_vec_fp<double>(s, d.rn);
                const double b = read_vec_fp<double>(s, d.rm);
                double r = 0.0;
                if (d.op == Arm64Op::FADD) r = a + b;
                else if (d.op == Arm64Op::FSUB) r = a - b;
                else if (d.op == Arm64Op::FMUL) r = a * b;
                else r = a / b;
                write_vec_fp<double>(s, d.rd, r);
            } else if (d.size == 3) { // FP16
                const float a = fp16_to_fp32(read_vec_fp<std::uint16_t>(s, d.rn));
                const float b = fp16_to_fp32(read_vec_fp<std::uint16_t>(s, d.rm));
                float r = 0.0f;
                if (d.op == Arm64Op::FADD) r = a + b;
                else if (d.op == Arm64Op::FSUB) r = a - b;
                else if (d.op == Arm64Op::FMUL) r = a * b;
                else r = a / b;
                write_vec_fp<std::uint16_t>(s, d.rd, fp32_to_fp16(r));
            } else { // FP32
                const float a = read_vec_fp<float>(s, d.rn);
                const float b = read_vec_fp<float>(s, d.rm);
                float r = 0.0f;
                if (d.op == Arm64Op::FADD) r = a + b;
                else if (d.op == Arm64Op::FSUB) r = a - b;
                else if (d.op == Arm64Op::FMUL) r = a * b;
                else r = a / b;
                write_vec_fp<float>(s, d.rd, r);
            }
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::FSQRT:
        case Arm64Op::FABS:
        case Arm64Op::FNEG:
        case Arm64Op::FMOV_FP_FP: {
            if (d.size == 1) {
                const double a = read_vec_fp<double>(s, d.rn);
                const double r = (d.op == Arm64Op::FSQRT) ? std::sqrt(a)
                               : (d.op == Arm64Op::FABS) ? std::fabs(a)
                               : (d.op == Arm64Op::FNEG) ? -a : a;
                write_vec_fp<double>(s, d.rd, r);
            } else {
                const float a = (d.size == 3) ? fp16_to_fp32(read_vec_fp<std::uint16_t>(s, d.rn))
                                              : read_vec_fp<float>(s, d.rn);
                const float r = (d.op == Arm64Op::FSQRT) ? std::sqrt(a)
                              : (d.op == Arm64Op::FABS) ? std::fabs(a)
                              : (d.op == Arm64Op::FNEG) ? -a : a;
                if (d.size == 3) write_vec_fp<std::uint16_t>(s, d.rd, fp32_to_fp16(r));
                else write_vec_fp<float>(s, d.rd, r);
            }
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::FJCVTZS: {
            const double val = read_vec_fp<double>(s, d.rn);
            std::int32_t res = 0;
            bool exact = false;
            if (std::isfinite(val)) {
                const double trunc_val = std::trunc(val);
                const double mod = std::fmod(trunc_val, 4294967296.0);
                std::int64_t iv = static_cast<std::int64_t>(mod);
                res = static_cast<std::int32_t>(iv);
                exact = (trunc_val == val) && (static_cast<double>(res) == val);
            }
            write_gpr(s, d.rd, static_cast<std::uint32_t>(res), 0);
            s.nzcv = exact ? kFlagZ : 0U;
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::FCMP:
        case Arm64Op::FCMPE: {
            const double a = (d.size == 1) ? read_vec_fp<double>(s, d.rn)
                           : (d.size == 3) ? static_cast<double>(fp16_to_fp32(read_vec_fp<std::uint16_t>(s, d.rn)))
                                           : static_cast<double>(read_vec_fp<float>(s, d.rn));
            const double b = (d.imm != 0) ? 0.0
                           : (d.size == 1) ? read_vec_fp<double>(s, d.rm)
                           : (d.size == 3) ? static_cast<double>(fp16_to_fp32(read_vec_fp<std::uint16_t>(s, d.rm)))
                                           : static_cast<double>(read_vec_fp<float>(s, d.rm));
            if (std::isnan(a) || std::isnan(b)) s.nzcv = kFlagC | kFlagV;
            else if (a == b) s.nzcv = kFlagZ | kFlagC;
            else if (a < b) s.nzcv = kFlagN;
            else s.nzcv = kFlagC;
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::FCVTZS:
        case Arm64Op::FCVTZU: {
            const double a = (d.size == 1) ? read_vec_fp<double>(s, d.rn)
                                           : static_cast<double>(read_vec_fp<float>(s, d.rn));
            if (d.op == Arm64Op::FCVTZS) {
                write_gpr(s, d.rd, static_cast<std::uint64_t>(static_cast<std::int64_t>(std::trunc(a))), d.sf);
            } else {
                write_gpr(s, d.rd, static_cast<std::uint64_t>(std::trunc(a)), d.sf);
            }
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::SCVTF:
        case Arm64Op::UCVTF: {
            const double v = (d.op == Arm64Op::SCVTF)
                ? static_cast<double>(d.sf ? static_cast<std::int64_t>(read_gpr(s, d.rn))
                                           : static_cast<std::int32_t>(read_gpr(s, d.rn)))
                : static_cast<double>(d.sf ? read_gpr(s, d.rn)
                                           : (read_gpr(s, d.rn) & 0xFFFF'FFFFULL));
            if (d.size == 1) write_vec_fp<double>(s, d.rd, v);
            else if (d.size == 3) write_vec_fp<std::uint16_t>(s, d.rd, fp32_to_fp16(static_cast<float>(v)));
            else write_vec_fp<float>(s, d.rd, static_cast<float>(v));
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::LDR_FP: {
            const std::uint64_t base = read_gpr(s, d.rn, true);
            const std::uint64_t addr = d.post_index ? base : (base + static_cast<std::uint64_t>(d.imm));
            std::uint8_t buf[16]{};
            if (!mem_.read(addr, buf, d.size)) {
                s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault);
                return false;
            }
            std::memcpy(s.v[d.rt], buf, 16);
            if (d.writeback) write_gpr(s, d.rn, base + static_cast<std::uint64_t>(d.imm), 1, true);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::STR_FP: {
            const std::uint64_t base = read_gpr(s, d.rn, true);
            const std::uint64_t addr = d.post_index ? base : (base + static_cast<std::uint64_t>(d.imm));
            if (!mem_.write(addr, s.v[d.rt], d.size)) {
                s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault);
                return false;
            }
            if (d.writeback) write_gpr(s, d.rn, base + static_cast<std::uint64_t>(d.imm), 1, true);
            s.pc = next_pc;
            return true;
        }

        // AdvSIMD / NEON
        case Arm64Op::VEC_ADD:
        case Arm64Op::VEC_SUB:
        case Arm64Op::VEC_MUL: {
            const int bytes = d.q_bit ? 16 : 8;
            const int elem = 1 << d.size;
            std::memset(s.v[d.rd], 0, 16);
            for (int off = 0; off < bytes; off += elem) {
                if (elem == 1) {
                    const std::uint8_t a = s.v[d.rn][off];
                    const std::uint8_t b = s.v[d.rm][off];
                    s.v[d.rd][off] = static_cast<std::uint8_t>(
                        d.op == Arm64Op::VEC_ADD ? a + b : (d.op == Arm64Op::VEC_SUB ? a - b : a * b));
                } else if (elem == 2) {
                    std::uint16_t a = 0, b = 0;
                    std::memcpy(&a, &s.v[d.rn][off], 2);
                    std::memcpy(&b, &s.v[d.rm][off], 2);
                    const std::uint16_t r = static_cast<std::uint16_t>(
                        d.op == Arm64Op::VEC_ADD ? a + b : (d.op == Arm64Op::VEC_SUB ? a - b : a * b));
                    std::memcpy(&s.v[d.rd][off], &r, 2);
                } else if (elem == 4) {
                    std::uint32_t a = 0, b = 0;
                    std::memcpy(&a, &s.v[d.rn][off], 4);
                    std::memcpy(&b, &s.v[d.rm][off], 4);
                    const std::uint32_t r = d.op == Arm64Op::VEC_ADD ? a + b : (d.op == Arm64Op::VEC_SUB ? a - b : a * b);
                    std::memcpy(&s.v[d.rd][off], &r, 4);
                } else {
                    std::uint64_t a = 0, b = 0;
                    std::memcpy(&a, &s.v[d.rn][off], 8);
                    std::memcpy(&b, &s.v[d.rm][off], 8);
                    const std::uint64_t r = d.op == Arm64Op::VEC_ADD ? a + b : (d.op == Arm64Op::VEC_SUB ? a - b : a * b);
                    std::memcpy(&s.v[d.rd][off], &r, 8);
                }
            }
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::VEC_AND:
        case Arm64Op::VEC_BIC:
        case Arm64Op::VEC_ORR:
        case Arm64Op::VEC_ORN:
        case Arm64Op::VEC_EOR:
        case Arm64Op::VEC_BSL: {
            const int bytes = d.q_bit ? 16 : 8;
            for (int i = 0; i < bytes; ++i) {
                const std::uint8_t a = s.v[d.rn][i];
                const std::uint8_t b = s.v[d.rm][i];
                const std::uint8_t c = s.v[d.rd][i];
                switch (d.op) {
                    case Arm64Op::VEC_AND: s.v[d.rd][i] = static_cast<std::uint8_t>(a & b); break;
                    case Arm64Op::VEC_BIC: s.v[d.rd][i] = static_cast<std::uint8_t>(a & ~b); break;
                    case Arm64Op::VEC_ORR: s.v[d.rd][i] = static_cast<std::uint8_t>(a | b); break;
                    case Arm64Op::VEC_ORN: s.v[d.rd][i] = static_cast<std::uint8_t>(a | ~b); break;
                    case Arm64Op::VEC_EOR: s.v[d.rd][i] = static_cast<std::uint8_t>(a ^ b); break;
                    case Arm64Op::VEC_BSL: s.v[d.rd][i] = static_cast<std::uint8_t>((c & a) | (~c & b)); break;
                    default: break;
                }
            }
            if (!d.q_bit) std::memset(&s.v[d.rd][8], 0, 8);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::VEC_CNT: {
            const int bytes = d.q_bit ? 16 : 8;
            std::memset(s.v[d.rd], 0, 16);
            for (int i = 0; i < bytes; ++i) {
                s.v[d.rd][i] = static_cast<std::uint8_t>(std::popcount(s.v[d.rn][i]));
            }
            s.pc = next_pc;
            return true;
        }

        // Crypto: AES
        case Arm64Op::AESE: {
            std::uint8_t st[16]{};
            for (int i = 0; i < 16; ++i) st[i] = static_cast<std::uint8_t>(s.v[d.rd][i] ^ s.v[d.rn][i]);
            aes_shift_rows(st);
            for (int i = 0; i < 16; ++i) st[i] = kAesSbox[st[i]];
            std::memcpy(s.v[d.rd], st, 16);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::AESD: {
            std::uint8_t st[16]{};
            for (int i = 0; i < 16; ++i) st[i] = static_cast<std::uint8_t>(s.v[d.rd][i] ^ s.v[d.rn][i]);
            aes_inv_shift_rows(st);
            for (int i = 0; i < 16; ++i) st[i] = kAesInvSbox[st[i]];
            std::memcpy(s.v[d.rd], st, 16);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::AESMC: {
            std::uint8_t st[16]{};
            std::memcpy(st, s.v[d.rn], 16);
            aes_mix_columns(st);
            std::memcpy(s.v[d.rd], st, 16);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::AESIMC: {
            std::uint8_t st[16]{};
            std::memcpy(st, s.v[d.rn], 16);
            aes_inv_mix_columns(st);
            std::memcpy(s.v[d.rd], st, 16);
            s.pc = next_pc;
            return true;
        }

        // Crypto: SHA1H & SHA256SU0
        case Arm64Op::SHA1H: {
            std::uint32_t x = 0;
            std::memcpy(&x, s.v[d.rn], 4);
            const std::uint32_t r = std::rotl(x, 30);
            std::memset(s.v[d.rd], 0, 16);
            std::memcpy(s.v[d.rd], &r, 4);
            s.pc = next_pc;
            return true;
        }
        case Arm64Op::SHA256SU0: {
            std::uint32_t x[4]{}, y[4]{}, res[4]{};
            std::memcpy(x, s.v[d.rd], 16);
            std::memcpy(y, s.v[d.rn], 16);
            const std::uint32_t t[4] = {x[1], x[2], x[3], y[0]};
            for (int i = 0; i < 4; ++i) {
                const std::uint32_t s0 = std::rotr(t[i], 7) ^ std::rotr(t[i], 18) ^ (t[i] >> 3);
                res[i] = x[i] + s0;
            }
            std::memcpy(s.v[d.rd], res, 16);
            s.pc = next_pc;
            return true;
        }

        default:
            s.exit_reason = static_cast<std::uint32_t>(ExitReason::Fault);
            return false;
    }
}

std::uint64_t Tier0Interp::run(Arm64CpuState& state, std::uint64_t max_insns) const noexcept {
    std::uint64_t count = 0;
    while (count < max_insns) {
        if (!step(state)) {
            ++count;
            break;
        }
        ++count;
    }
    return count;
}

} // namespace winxnu::jit
