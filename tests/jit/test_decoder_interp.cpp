// SPDX-License-Identifier: GPL-3.0-or-later
#include "jit/arm64_decode.h"
#include "jit/interp.h"
#include "jit/pac_emu.h"
#include "test_harness.h"

#include <array>
#include <cstdint>
#include <cstring>

using namespace winxnu::jit;

namespace {

std::uint64_t exec_one(Arm64CpuState& s, std::uint32_t insn, InterpMemory mem = {}) {
    std::uint32_t code[2] = {insn, 0xD4200000U}; // insn; brk #0
    s.pc = reinterpret_cast<std::uint64_t>(&code[0]);
    Tier0Interp interp(mem);
    interp.step(s);
    return s.pc;
}

} // namespace

WINXNU_TEST(DecodeAndFormatCoreOps) {
    // NOP
    auto nop = decode_arm64(0xD503201FU);
    CHECK_EQ(static_cast<int>(nop.op), static_cast<int>(Arm64Op::NOP));
    CHECK_EQ(format_arm64(nop, 0x1000), std::string("nop"));

    // SVC #0x80
    auto svc = decode_arm64(0xD4001001U);
    CHECK_EQ(static_cast<int>(svc.op), static_cast<int>(Arm64Op::SVC));
    CHECK_EQ(svc.imm, 0x80);
    CHECK_EQ(format_arm64(svc, 0x1000), std::string("svc #0x80"));

    // RET
    auto ret = decode_arm64(0xD65F03C0U);
    CHECK_EQ(static_cast<int>(ret.op), static_cast<int>(Arm64Op::RET));
    CHECK_EQ(ret.rn, 30);

    // PACGA x0, x1, x2
    auto pacga = decode_arm64(0x9AC23020U);
    CHECK_EQ(static_cast<int>(pacga.op), static_cast<int>(Arm64Op::PACGA));
    CHECK_EQ(pacga.rd, 0);
    CHECK_EQ(pacga.rn, 1);
    CHECK_EQ(pacga.rm, 2);

    // FJCVTZS w0, d1
    auto fj = decode_arm64(0x1E7E0020U);
    CHECK_EQ(static_cast<int>(fj.op), static_cast<int>(Arm64Op::FJCVTZS));
    CHECK_EQ(fj.rd, 0);
    CHECK_EQ(fj.rn, 1);
}

WINXNU_TEST(AluFlagsCarryAndCsel) {
    Arm64CpuState s{};
    s.x[1] = 10;
    s.x[2] = 10;
    // SUBS x0, x1, x2 -> 0, Z=1, C=1 (no borrow in ARM64)
    exec_one(s, 0xEB020020U);
    CHECK_EQ(s.x[0], 0ULL);
    CHECK((s.nzcv & (1U << 30)) != 0); // Z=1
    CHECK((s.nzcv & (1U << 29)) != 0); // C=1

    // SUBS x0, x1, x2 with x1 < x2 -> C=0 (borrow)
    s.x[1] = 5;
    s.x[2] = 10;
    exec_one(s, 0xEB020020U);
    CHECK((s.nzcv & (1U << 31)) != 0); // N=1
    CHECK((s.nzcv & (1U << 29)) == 0); // C=0

    // CSEL x3, x1, x2, LT (cond=0b1011)
    exec_one(s, 0x9A82B023U);
    CHECK_EQ(s.x[3], 5ULL);

    // ADRP x4, +0x1000 from 0x2345 -> 0x3000
    std::uint32_t code = 0xB0000004U; // adrp x4, #0x1000
    (void)code;
    auto adrp = decode_arm64(0xB0000004U);
    CHECK_EQ(static_cast<int>(adrp.op), static_cast<int>(Arm64Op::ADRP));
    CHECK_EQ(adrp.imm, 0x1000);
}

WINXNU_TEST(PacStripSipHashAndQarma3) {
    // Strip user & kernel pointers
    CHECK_EQ(strip_pac_ptr(0x0012'0001'2345'6789ULL), 0x0000'0001'2345'6789ULL);
    CHECK_EQ(strip_pac_ptr(0x0080'0001'2345'6789ULL), 0xFFFF'0001'2345'6789ULL);

    // SipHash-2-4 PACGA produces upper 32 bits, lower 32 bits zero
    const std::uint64_t ga1 = pacga_siphash(0x0706050403020100ULL, 0x0F0E0D0C0B0A0908ULL, 0x11223344ULL, 0x55667788ULL);
    const std::uint64_t ga2 = pacga_siphash(0x0706050403020100ULL, 0x0F0E0D0C0B0A0908ULL, 0x11223344ULL, 0x55667789ULL);
    CHECK_EQ(ga1 & 0xFFFF'FFFFULL, 0ULL);
    CHECK(ga1 != ga2);

    // QARMA3-64 strict PAC sign/auth round-trip
    const std::uint64_t key[2] = {0x0123456789ABCDEFULL, 0xFEDCBA9876543210ULL};
    const std::uint64_t ptr = 0x0000'0001'0000'4000ULL;
    const std::uint64_t mod = 0x0000'0001'6FD0'0000ULL;

    const std::uint64_t signed_ptr = pac_sign(ptr, mod, key, false, true);
    CHECK(signed_ptr != ptr);
    CHECK_EQ(pac_auth(signed_ptr, mod, key, false, true), ptr);

    // Wrong modifier yields poisoned pointer
    const std::uint64_t bad = pac_auth(signed_ptr, mod ^ 1ULL, key, false, true);
    CHECK(bad != ptr);
    CHECK_EQ(strip_pac_ptr(bad), ptr);
}

WINXNU_TEST(LoadStoreLseAndLlSc) {
    alignas(16) std::uint64_t slot = 42;
    Arm64CpuState s{};
    s.x[1] = reinterpret_cast<std::uint64_t>(&slot);

    // LDXR x0, [x1]
    exec_one(s, 0xC85F7C20U);
    CHECK_EQ(s.x[0], 42ULL);
    CHECK_EQ(s.excl_size, 8ULL);

    // STXR w2, x3, [x1]
    s.x[3] = 100;
    exec_one(s, 0xC8027C23U);
    CHECK_EQ(s.x[2], 0ULL); // success
    CHECK_EQ(slot, 100ULL);

    // LDADD x4, x5, [x1] -> x5 = old(100), slot = 107
    s.x[4] = 7;
    exec_one(s, 0xF8240025U);
    CHECK_EQ(s.x[5], 100ULL);
    CHECK_EQ(slot, 107ULL);
}

WINXNU_TEST(FpFjcvtzsNeonAndCrypto) {
    Arm64CpuState s{};

    // FJCVTZS w0, d1 with -42.0 (exact)
    const double dval = -42.0;
    std::memcpy(s.v[1], &dval, sizeof(dval));
    exec_one(s, 0x1E7E0020U);
    CHECK_EQ(static_cast<std::int32_t>(s.x[0]), -42);
    CHECK((s.nzcv & (1U << 30)) != 0); // Z=1 (exact)

    // FJCVTZS w0, d1 with 3.5 (inexact)
    const double dval2 = 3.5;
    std::memcpy(s.v[1], &dval2, sizeof(dval2));
    exec_one(s, 0x1E7E0020U);
    CHECK_EQ(static_cast<std::int32_t>(s.x[0]), 3);
    CHECK((s.nzcv & (1U << 30)) == 0); // Z=0 (inexact)

    // NEON ADD v0.4s, v1.4s, v2.4s
    const std::array<std::uint32_t, 4> a = {1, 2, 3, 4};
    const std::array<std::uint32_t, 4> b = {10, 20, 30, 40};
    std::memcpy(s.v[1], a.data(), 16);
    std::memcpy(s.v[2], b.data(), 16);
    exec_one(s, 0x4EA28420U);
    std::array<std::uint32_t, 4> out{};
    std::memcpy(out.data(), s.v[0], 16);
    CHECK_EQ(out[0], 11U);
    CHECK_EQ(out[3], 44U);

    // AESMC -> AESIMC round-trip
    std::array<std::uint8_t, 16> orig = {
        0x00, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77,
        0x88, 0x99, 0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0xFF
    };
    std::memcpy(s.v[1], orig.data(), 16);
    exec_one(s, 0x4E286820U); // aesmc v0.16b, v1.16b
    exec_one(s, 0x4E287802U); // aesimc v2.16b, v0.16b
    CHECK_EQ(std::memcmp(s.v[2], orig.data(), 16), 0);

    // SHA256SU0 v0.4s, v1.4s executes cleanly
    std::memset(s.v[0], 1, 16);
    std::memset(s.v[1], 2, 16);
    exec_one(s, 0x5E282820U);
    CHECK_EQ(static_cast<int>(s.exit_reason), static_cast<int>(ExitReason::None));
}
