// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_harness.h"

#include "jit/aot_cache.h"
#include "jit/cpu_state.h"
#include "jit/interp.h"
#include "jit/ir.h"
#include "jit/tier1_jit.h"
#include "jit/tier2_jit.h"
#include "jit/tier2_opt.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <vector>

namespace {

using namespace winxnu::jit;

constexpr std::uint64_t kRamBase = 0x200000ULL;
constexpr std::size_t kRamSize = 0x100000u;

struct GuestRam {
    std::vector<std::uint8_t> bytes;
    GuestRam() : bytes(kRamSize, 0) {}

    void write32(std::uint64_t addr, std::uint32_t v) {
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

constexpr std::uint32_t kHlt0 = 0xD4400000u;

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

struct XorShift64 {
    std::uint64_t s = 0xD6E8FEB86659FD93ULL;
    std::uint64_t next() noexcept {
        std::uint64_t x = s;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        s = x;
        return x;
    }
};

void assert_states_equal(const Arm64CpuState& a, const Arm64CpuState& b) {
    for (int i = 0; i < 31; ++i) {
        CHECK_EQ(a.x[i], b.x[i]);
    }
    CHECK_EQ(a.sp, b.sp);
    CHECK_EQ(a.pc, b.pc);
    CHECK_EQ(a.nzcv, b.nzcv);
}

} // namespace

WINXNU_TEST(tier2_opt_passes_stats) {
    GuestRam ram;
    const std::vector<std::uint32_t> code = {
        0x90000000u,                         // ADRP X0, #0
        enc_add_imm(true, false, 0, 0, 0x40),// ADD X0, X0, #0x40 (folds with ADRP)
        enc_movz(true, 1, 10),               // MOVZ X1, #10
        enc_movz(true, 2, 20),               // MOVZ X2, #20
        enc_add_reg(true, true, 3, 1, 2),    // ADDS X3, X1, X2 (const fold + dead flags)
        enc_sub_reg(true, true, 31, 1, 2),   // CMP X1, X2
        enc_b_cond(0x1, 1),                  // B.NE +1 (CMP+B.cc fuse)
        kHlt0,
    };
    for (std::size_t i = 0; i < code.size(); ++i) {
        ram.write32(kRamBase + i * 4u, code[i]);
    }

    IrFunction fn = lift_region_to_ir(kRamBase, ram.as_mem());
    const OptStats stats = optimize_ir(fn);
    const std::uint32_t total_opts =
        stats.adrp_add_folded +
        stats.dead_flags_eliminated +
        stats.cmp_branch_fused +
        stats.cmp_csel_fused +
        stats.constants_folded +
        stats.dce_eliminated;
    CHECK(total_opts > 0u);
}

WINXNU_TEST(tier2_diff_fuzz_250k) {
    XorShift64 rng;
    constexpr std::size_t kTotalInsns = 250000;
    constexpr std::size_t kBatchSize = 100;
    const std::size_t batches = kTotalInsns / kBatchSize;

    for (std::size_t b = 0; b < batches; ++b) {
        GuestRam ram0;
        GuestRam ram1;
        GuestRam ram2;

        std::vector<std::uint32_t> code;
        code.reserve(kBatchSize + 1);
        for (std::size_t i = 0; i < kBatchSize; ++i) {
            const std::uint64_t pick = rng.next() % 5u;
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
            default: code.push_back(enc_movz(sf, rd, static_cast<std::uint16_t>(rng.next()), static_cast<std::uint8_t>(rng.next() & (sf ? 3u : 1u)))); break;
            }
        }
        code.push_back(kHlt0);

        for (std::size_t i = 0; i < code.size(); ++i) {
            ram0.write32(kRamBase + i * 4u, code[i]);
            ram1.write32(kRamBase + i * 4u, code[i]);
            ram2.write32(kRamBase + i * 4u, code[i]);
        }

        Arm64CpuState s0{};
        s0.sp = kRamBase + 0x40000ULL;
        s0.pc = kRamBase;
        for (int r = 0; r < 16; ++r) {
            s0.x[r] = rng.next();
        }
        Arm64CpuState s1 = s0;
        Arm64CpuState s2 = s0;

        Tier0Interp interp(ram0.as_mem());
        Tier1Jit t1(ram1.as_mem());
        Tier2Jit t2(ram2.as_mem());

        (void)interp.run(s0, 5000);
        (void)t1.run(s1, 5000);
        (void)t2.run_tier2(s2, 5000);

        assert_states_equal(s0, s1);
        assert_states_equal(s0, s2);
    }
}

WINXNU_TEST(tiered_hot_loop_promotion) {
    GuestRam ram0;
    GuestRam ram1;
    const std::vector<std::uint32_t> code = {
        enc_add_imm(true, false, 0, 0, 1),   // X0 += 1
        enc_sub_imm(true, true, 1, 1, 1),    // X1 -= 1
        enc_b_cond(0x1, -2),                 // B.NE -2
        kHlt0,
    };
    for (std::size_t i = 0; i < code.size(); ++i) {
        ram0.write32(kRamBase + i * 4u, code[i]);
        ram1.write32(kRamBase + i * 4u, code[i]);
    }

    Arm64CpuState s0{};
    s0.pc = kRamBase;
    s0.x[0] = 0;
    s0.x[1] = 400; // > Tier2Jit::kHotThreshold (256)
    Arm64CpuState s1 = s0;

    Tier0Interp interp(ram0.as_mem());
    Tier2Jit tiered(ram1.as_mem());

    (void)interp.run(s0, 5000);
    (void)tiered.run_tiered(s1, 5000);

    assert_states_equal(s0, s1);
    CHECK(tiered.promoted_count() >= 1u);
}

WINXNU_TEST(aot_cache_roundtrip_and_tamper_reject) {
    const std::filesystem::path tmp_dir =
        std::filesystem::temp_directory_path() / "winxnu_aot_cache_test";
    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);

    const ImageUuid uuid = {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF,
                            0x10, 0x32, 0x54, 0x76, 0x98, 0xBA, 0xDC, 0xFE};
    constexpr std::uint64_t kFeatures = 0x55AAULL;

    AotBlockRecord rec{};
    rec.rel_guest_pc = 0x1000;
    rec.guest_size = 16;
    rec.code = {0x90, 0x90, 0x90, 0xC3};
    rec.pc_map = {PcMapEntry{0, 0x1000}, PcMapEntry{3, 0x1004}};

    const winxnu::Status save_st = AotCache::save(tmp_dir, uuid, kFeatures, {rec});
    REQUIRE(save_st.ok());

    auto loaded = AotCache::load(tmp_dir, uuid, kFeatures);
    REQUIRE(loaded.ok());
    REQUIRE_EQ(loaded.value().size(), std::size_t{1});
    CHECK_EQ(loaded.value()[0].rel_guest_pc, rec.rel_guest_pc);
    CHECK(loaded.value()[0].code == rec.code);

    CodeCache cc;
    auto count_res = AotCache::load_into_code_cache(tmp_dir, uuid, 0x400000ULL, kFeatures, cc);
    REQUIRE(count_res.ok());
    CHECK_EQ(count_res.value(), std::size_t{1});
    CHECK(cc.lookup_block(0x401000ULL) != nullptr);

    // Mismatched CPU feature mask must fail.
    auto bad_mask = AotCache::load(tmp_dir, uuid, kFeatures ^ 1ULL);
    CHECK(!bad_mask.ok());

    // Tampered file must fail SHA-256 verification.
    const std::filesystem::path file_path = AotCache::cache_file_path(tmp_dir, uuid);
    {
        std::fstream fs(file_path, std::ios::binary | std::ios::in | std::ios::out);
        REQUIRE(fs.is_open());
        fs.seekg(0, std::ios::beg);
        char byte = 0;
        fs.read(&byte, 1);
        byte = static_cast<char>(byte ^ 0xFF);
        fs.seekp(0, std::ios::beg);
        fs.write(&byte, 1);
    }
    auto tampered = AotCache::load(tmp_dir, uuid, kFeatures);
    CHECK(!tampered.ok());

    std::filesystem::remove_all(tmp_dir, ec);
}

WINXNU_TEST(tier2_micro_benchmark) {
    GuestRam ram0;
    GuestRam ram1;
    GuestRam ram2;
    const std::vector<std::uint32_t> code = {
        enc_add_imm(true, false, 0, 0, 3),
        enc_sub_imm(true, true, 1, 1, 1),
        enc_b_cond(0x1, -2),
        kHlt0,
    };
    for (std::size_t i = 0; i < code.size(); ++i) {
        ram0.write32(kRamBase + i * 4u, code[i]);
        ram1.write32(kRamBase + i * 4u, code[i]);
        ram2.write32(kRamBase + i * 4u, code[i]);
    }

    Arm64CpuState s0{};
    s0.pc = kRamBase;
    s0.x[1] = 2000;
    Arm64CpuState s1 = s0;
    Arm64CpuState s2 = s0;

    Tier0Interp interp(ram0.as_mem());
    Tier1Jit t1(ram1.as_mem());
    Tier2Jit t2(ram2.as_mem());

    const auto a0 = std::chrono::steady_clock::now();
    (void)interp.run(s0, 10000);
    const auto a1 = std::chrono::steady_clock::now();
    (void)t1.run(s1, 10000);
    const auto a2 = std::chrono::steady_clock::now();
    (void)t2.run_tier2(s2, 10000);
    const auto a3 = std::chrono::steady_clock::now();

    assert_states_equal(s0, s1);
    assert_states_equal(s0, s2);

    const double t0_ms = std::chrono::duration<double, std::milli>(a1 - a0).count();
    const double t1_ms = std::chrono::duration<double, std::milli>(a2 - a1).count();
    const double t2_ms = std::chrono::duration<double, std::milli>(a3 - a2).count();
    std::printf("  [BENCH] Tier0=%.3fms Tier1=%.3fms Tier2=%.3fms\n", t0_ms, t1_ms, t2_ms);
}
