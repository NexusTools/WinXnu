// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_harness.h"

#include "jit/arm64_decode.h"
#include "jit/cpu_state.h"
#include "jit/interp.h"
#include "jit/tier1_jit.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <functional>
#include <vector>

namespace {

using namespace winxnu::jit;

constexpr std::uint64_t kRamBase = 0x100000ULL;
constexpr std::size_t kRamSize = 0x100000u; // 1 MiB

struct GuestRam {
    std::vector<std::uint8_t> bytes;

    GuestRam() : bytes(kRamSize, 0) {}

    void write32(std::uint64_t addr, std::uint32_t v) {
        const std::size_t off = static_cast<std::size_t>(addr - kRamBase);
        std::memcpy(bytes.data() + off, &v, sizeof(v));
    }

    void write64(std::uint64_t addr, std::uint64_t v) {
        const std::size_t off = static_cast<std::size_t>(addr - kRamBase);
        std::memcpy(bytes.data() + off, &v, sizeof(v));
    }

    static bool read_cb(std::uint64_t addr, void* out, std::size_t size, void* ctx) {
        auto* self = static_cast<GuestRam*>(ctx);
        if (addr < kRamBase || addr + size > kRamBase + self->bytes.size()) {
            return false;
        }
        std::memcpy(out, self->bytes.data() + (addr - kRamBase), size);
        return true;
    }

    static bool write_cb(std::uint64_t addr, const void* in, std::size_t size, void* ctx) {
        auto* self = static_cast<GuestRam*>(ctx);
        if (addr < kRamBase || addr + size > kRamBase + self->bytes.size()) {
            return false;
        }
        std::memcpy(self->bytes.data() + (addr - kRamBase), in, size);
        return true;
    }

    InterpMemory as_mem() {
        return InterpMemory{&GuestRam::read_cb, &GuestRam::write_cb, this};
    }
};

struct SvcLog {
    std::vector<std::uint32_t> imms;
    static bool callback(Arm64CpuState& state, std::uint32_t imm, void* ctx) {
        auto* self = static_cast<SvcLog*>(ctx);
        self->imms.push_back(imm);
        state.x[0] = state.x[0] + 0x100ULL;
        return false; // Stop after recording SVC for deterministic comparison.
    }
};

void assert_states_equal(const Arm64CpuState& a,
                         const Arm64CpuState& b,
                         const GuestRam& ram_a,
                         const GuestRam& ram_b) {
    for (int i = 0; i < 31; ++i) {
        CHECK_EQ(a.x[i], b.x[i]);
    }
    CHECK_EQ(a.sp, b.sp);
    CHECK_EQ(a.pc, b.pc);
    CHECK_EQ(a.nzcv, b.nzcv);
    for (int i = 0; i < 32; ++i) {
        CHECK(std::memcmp(a.v[i], b.v[i], 16) == 0);
    }
    CHECK(ram_a.bytes == ram_b.bytes);
}

void run_diff_program(const std::vector<std::uint32_t>& code,
                      const Arm64CpuState& init,
                      const std::function<void(GuestRam&)>& init_ram = {}) {
    GuestRam ram0;
    GuestRam ram1;
    if (init_ram) {
        init_ram(ram0);
        init_ram(ram1);
    }
    for (std::size_t i = 0; i < code.size(); ++i) {
        ram0.write32(kRamBase + i * 4u, code[i]);
        ram1.write32(kRamBase + i * 4u, code[i]);
    }

    Arm64CpuState s0 = init;
    Arm64CpuState s1 = init;
    s0.pc = kRamBase;
    s1.pc = kRamBase;

    SvcLog log0;
    SvcLog log1;

    Tier0Interp interp(ram0.as_mem(), &SvcLog::callback, &log0);
    Tier1Jit jit(ram1.as_mem(), &SvcLog::callback, &log1);

    (void)interp.run(s0, 10000);
    (void)jit.run(s1, 10000);

    assert_states_equal(s0, s1, ram0, ram1);
    CHECK_EQ(log0.imms.size(), log1.imms.size());
    for (std::size_t i = 0; i < log0.imms.size(); ++i) {
        CHECK_EQ(log0.imms[i], log1.imms[i]);
    }
}

constexpr std::uint32_t kHlt0 = 0xD4400000u;
constexpr std::uint32_t kSvc80 = 0xD4001001u;

// Encoders
constexpr std::uint32_t enc_movz(bool sf, std::uint8_t rd, std::uint16_t imm, std::uint8_t hw = 0) {
    return (sf ? 0xD2800000u : 0x52800000u) |
           (static_cast<std::uint32_t>(hw & 3u) << 21) |
           (static_cast<std::uint32_t>(imm) << 5) |
           (rd & 31u);
}

constexpr std::uint32_t enc_add_imm(bool sf, bool s, std::uint8_t rd, std::uint8_t rn, std::uint16_t imm) {
    return (sf ? 0x91000000u : 0x11000000u) |
           (s ? 0x20000000u : 0u) |
           (static_cast<std::uint32_t>(imm & 0xFFFu) << 10) |
           (static_cast<std::uint32_t>(rn & 31u) << 5) |
           (rd & 31u);
}

constexpr std::uint32_t enc_sub_imm(bool sf, bool s, std::uint8_t rd, std::uint8_t rn, std::uint16_t imm) {
    return (sf ? 0xD1000000u : 0x51000000u) |
           (s ? 0x20000000u : 0u) |
           (static_cast<std::uint32_t>(imm & 0xFFFu) << 10) |
           (static_cast<std::uint32_t>(rn & 31u) << 5) |
           (rd & 31u);
}

constexpr std::uint32_t enc_add_reg(bool sf, bool s, std::uint8_t rd, std::uint8_t rn, std::uint8_t rm) {
    return (sf ? 0x8B000000u : 0x0B000000u) |
           (s ? 0x20000000u : 0u) |
           (static_cast<std::uint32_t>(rm & 31u) << 16) |
           (static_cast<std::uint32_t>(rn & 31u) << 5) |
           (rd & 31u);
}

constexpr std::uint32_t enc_sub_reg(bool sf, bool s, std::uint8_t rd, std::uint8_t rn, std::uint8_t rm) {
    return (sf ? 0xCB000000u : 0x4B000000u) |
           (s ? 0x20000000u : 0u) |
           (static_cast<std::uint32_t>(rm & 31u) << 16) |
           (static_cast<std::uint32_t>(rn & 31u) << 5) |
           (rd & 31u);
}

constexpr std::uint32_t enc_b_cond(std::uint8_t cond, std::int32_t imm19_words) {
    return 0x54000000u |
           ((static_cast<std::uint32_t>(imm19_words) & 0x7FFFFu) << 5) |
           (cond & 0xFu);
}

constexpr std::uint32_t enc_bl(std::int32_t imm26_words) {
    return 0x94000000u | (static_cast<std::uint32_t>(imm26_words) & 0x03FFFFFFu);
}

constexpr std::uint32_t enc_ret(std::uint8_t rn = 30) {
    return 0xD65F0000u | (static_cast<std::uint32_t>(rn & 31u) << 5);
}

struct XorShift64 {
    std::uint64_t s = 0x9E3779B97F4A7C15ULL;
    std::uint64_t next() noexcept {
        std::uint64_t x = s;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        s = x;
        return x;
    }
};

} // namespace

WINXNU_TEST(jit_diff_flags_carry_overflow) {
    Arm64CpuState init{};
    init.x[0] = 0x7FFFFFFFFFFFFFFFULL;
    init.x[1] = 1ULL;
    init.x[2] = 0xFFFFFFFFFFFFFFFFULL;
    init.x[3] = 2ULL;

    const std::vector<std::uint32_t> code = {
        enc_add_reg(true, true, 4, 0, 1),  // ADDS X4, X0, X1 (V=1, N=1)
        enc_add_reg(true, true, 5, 2, 3),  // ADDS X5, X2, X3 (C=1)
        enc_sub_reg(true, true, 6, 3, 2),  // SUBS X6, X3, X2 (C=0, borrow)
        enc_sub_reg(true, true, 7, 2, 2),  // SUBS X7, X2, X2 (Z=1, C=1)
        enc_sub_imm(true, true, 8, 1, 1),  // SUBS X8, X1, #1 (Z=1, C=1)
        enc_b_cond(0x0, 2),                // B.EQ +2
        enc_movz(true, 9, 0xDEAD),
        enc_movz(true, 10, 0xBEEF),
        kHlt0,
    };
    run_diff_program(code, init);
}

WINXNU_TEST(jit_diff_bitfields_mul_div) {
    Arm64CpuState init{};
    init.x[0] = 0xFFFFFFFF80000000ULL;
    init.x[1] = 0x00000000FFFFFFFFULL;
    init.x[2] = 0x8000000000000000ULL;
    init.x[3] = 0;

    const std::vector<std::uint32_t> code = {
        0x9AC30844u, // UDIV X4, X2, X3 (div by zero -> 0)
        0x9AC10C45u, // SDIV X5, X2, X1
        0x9B010046u, // MADD X6, X2, X1, X0
        0xD3443C07u, // UBFM X7, X0, #4, #15
        0x93443C08u, // SBFM X8, X0, #4, #15
        kHlt0,
    };
    run_diff_program(code, init);
}

WINXNU_TEST(jit_diff_loop_bl_ret) {
    Arm64CpuState init{};
    init.x[0] = 0;
    init.x[1] = 8;

    const std::vector<std::uint32_t> code = {
        enc_bl(2),                         // BL +2 (helper)
        kHlt0,                             // halt on return
        enc_add_reg(true, false, 0, 0, 1), // helper: X0 += X1
        enc_sub_imm(true, true, 1, 1, 1),  // X1 -= 1
        enc_b_cond(0x1, -2),               // B.NE -2
        enc_ret(30),
    };
    run_diff_program(code, init);
}

WINXNU_TEST(jit_diff_load_store_pair_atomics) {
    Arm64CpuState init{};
    init.sp = kRamBase + 0x20000ULL;
    init.x[0] = 0x1122334455667788ULL;
    init.x[1] = 0x99AABBCCDDEEFF00ULL;
    init.x[2] = kRamBase + 0x18000ULL;

    const std::vector<std::uint32_t> code = {
        0xA90007E0u, // STP X0, X1, [SP]
        0xA9400FE3u, // LDP X3, X4, [SP]
        0xF8000040u, // STUR X0, [X2]
        0xF8400045u, // LDUR X5, [X2]
        0xF8210046u, // LDADD X1, X6, [X2]
        0xC8DFFC47u, // LDAR X7, [X2]
        kHlt0,
    };
    run_diff_program(code, init);
}

WINXNU_TEST(jit_diff_neon_vec_and_fp) {
    Arm64CpuState init{};
    for (int i = 0; i < 16; ++i) {
        init.v[0][i] = static_cast<std::uint8_t>(i * 3 + 1);
        init.v[1][i] = static_cast<std::uint8_t>(0xA5u ^ (i * 5));
    }

    const std::vector<std::uint32_t> code = {
        0x4EA18402u, // ADD V2.4S, V0.4S, V1.4S
        0x6EA18403u, // SUB V3.4S, V0.4S, V1.4S
        0x4E211C04u, // AND V4.16B, V0.16B, V1.16B
        0x4EA11C05u, // ORR V5.16B, V0.16B, V1.16B
        0x6E211C06u, // EOR V6.16B, V0.16B, V1.16B
        0x4E611C07u, // BIC V7.16B, V0.16B, V1.16B
        0x4EE11C08u, // ORN V8.16B, V0.16B, V1.16B
        0x6E611C09u, // BSL V9.16B, V0.16B, V1.16B
        kHlt0,
    };
    run_diff_program(code, init);
}

WINXNU_TEST(jit_diff_inline_svc) {
    Arm64CpuState init{};
    init.x[0] = 0x42ULL;

    const std::vector<std::uint32_t> code = {
        enc_add_imm(true, false, 0, 0, 1),
        kSvc80,
        kHlt0,
    };
    run_diff_program(code, init);
}

WINXNU_TEST(jit_diff_fuzz_100k_instructions) {
    XorShift64 rng;
    constexpr std::size_t kTotalInsns = 100000;
    constexpr std::size_t kBatchSize = 64;
    const std::size_t batches = kTotalInsns / kBatchSize;

    for (std::size_t b = 0; b < batches; ++b) {
        Arm64CpuState init{};
        init.sp = kRamBase + 0x40000ULL;
        for (int r = 0; r < 16; ++r) {
            init.x[r] = rng.next();
        }
        for (int v = 0; v < 4; ++v) {
            const std::uint64_t lo = rng.next();
            const std::uint64_t hi = rng.next();
            std::memcpy(init.v[v], &lo, 8);
            std::memcpy(init.v[v] + 8, &hi, 8);
        }

        std::vector<std::uint32_t> code;
        code.reserve(kBatchSize + 1);
        for (std::size_t i = 0; i < kBatchSize; ++i) {
            const std::uint64_t pick = rng.next() % 12u;
            const std::uint8_t rd = static_cast<std::uint8_t>(rng.next() % 16u);
            const std::uint8_t rn = static_cast<std::uint8_t>(rng.next() % 16u);
            const std::uint8_t rm = static_cast<std::uint8_t>(rng.next() % 16u);
            const bool sf = (rng.next() & 1u) != 0;
            const bool s = (rng.next() & 1u) != 0;
            switch (pick) {
            case 0: code.push_back(enc_add_reg(sf, s, rd, rn, rm)); break;
            case 1: code.push_back(enc_sub_reg(sf, s, rd, rn, rm)); break;
            case 2: code.push_back(enc_add_imm(sf, s, rd, rn, static_cast<std::uint16_t>(rng.next() & 0xFFFu))); break;
            case 3: code.push_back(enc_sub_imm(sf, s, rd, rn, static_cast<std::uint16_t>(rng.next() & 0xFFFu))); break;
            case 4: code.push_back(enc_movz(sf, rd, static_cast<std::uint16_t>(rng.next()), static_cast<std::uint8_t>(rng.next() & (sf ? 3u : 1u)))); break;
            case 5: code.push_back(0x4EA08400u | (static_cast<std::uint32_t>(rm & 3u) << 16) | (static_cast<std::uint32_t>(rn & 3u) << 5) | (rd & 3u)); break; // VEC_ADD.4S
            case 6: code.push_back(0x6EA08400u | (static_cast<std::uint32_t>(rm & 3u) << 16) | (static_cast<std::uint32_t>(rn & 3u) << 5) | (rd & 3u)); break; // VEC_SUB.4S
            case 7: code.push_back(0x4E201C00u | (static_cast<std::uint32_t>(rm & 3u) << 16) | (static_cast<std::uint32_t>(rn & 3u) << 5) | (rd & 3u)); break; // VEC_AND.16B
            case 8: code.push_back(0x4EA01C00u | (static_cast<std::uint32_t>(rm & 3u) << 16) | (static_cast<std::uint32_t>(rn & 3u) << 5) | (rd & 3u)); break; // VEC_ORR.16B
            case 9: code.push_back(0x6E201C00u | (static_cast<std::uint32_t>(rm & 3u) << 16) | (static_cast<std::uint32_t>(rn & 3u) << 5) | (rd & 3u)); break; // VEC_EOR.16B
            case 10: code.push_back(0x9AC00800u | (static_cast<std::uint32_t>(rm) << 16) | (static_cast<std::uint32_t>(rn) << 5) | rd); break; // UDIV
            default: code.push_back(0x9B000000u | (static_cast<std::uint32_t>(rm) << 16) | (static_cast<std::uint32_t>(rd) << 10) | (static_cast<std::uint32_t>(rn) << 5) | rd); break; // MADD
            }
        }
        code.push_back(kHlt0);
        run_diff_program(code, init);
    }
}
