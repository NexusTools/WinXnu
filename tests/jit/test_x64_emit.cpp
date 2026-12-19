// SPDX-License-Identifier: GPL-3.0-or-later
#include "../test_harness.h"

#include "../../src/jit/code_cache.h"
#include "../../src/jit/cpu_state.h"
#include "../../src/jit/x64_emit.h"

#include <array>
#include <cstdint>
#include <cstring>

extern "C" {
std::uint32_t winxnu_jit_enter(winxnu::jit::Arm64CpuState* state, void* host_entry);
void winxnu_jit_exit();
void winxnu_jit_call_c_helper();
}

namespace {

using namespace winxnu::jit;

void emit_exit_block(X64Assembler& a, ExitReason reason) {
    a.mov32_mem_imm(MemOp::base_disp(Reg64::Rbp, static_cast<std::int32_t>(offsetof(Arm64CpuState, exit_reason))),
                    static_cast<std::int32_t>(reason));
    a.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(&winxnu_jit_exit));
    a.jmp(Reg64::Rax);
}

std::uint64_t c_helper_add_mul(std::uint64_t a, std::uint64_t b, std::uint64_t c) {
    return (a + b) * c;
}

} // namespace

WINXNU_TEST(detect_host_cpu_features_basic) {
    const HostCpuFeatures f = detect_host_cpu_features();
    CHECK(f.sse2);
    CHECK(f.cmpxchg16b);
}

WINXNU_TEST(x64_emit_integer_alu_and_exit) {
    X64Assembler a;
    // x[2] = ((x[0] + x[1]) * 3) ^ 0x55
    a.mov(Reg64::Rax, MemOp::base_disp(Reg64::Rbp, 0x000));
    a.add(Reg64::Rax, MemOp::base_disp(Reg64::Rbp, 0x008));
    a.imul(Reg64::Rax, Reg64::Rax, 3);
    a.xor_(Reg64::Rax, 0x55);
    a.mov(MemOp::base_disp(Reg64::Rbp, 0x010), Reg64::Rax);
    emit_exit_block(a, ExitReason::BlockEnd);

    CodeCache cache;
    TranslatedBlock* blk = cache.publish_block(0x10000, 16, a.data(), a.size(),
                                               {{0, 0x10000}, {8, 0x10008}}, 0);
    REQUIRE(blk != nullptr);

    Arm64CpuState state{};
    state.x[0] = 10;
    state.x[1] = 20;
    const std::uint32_t rc = winxnu_jit_enter(&state, blk->host_code);
    CHECK_EQ(rc, static_cast<std::uint32_t>(ExitReason::BlockEnd));
    CHECK_EQ(state.x[2], ((10ull + 20ull) * 3ull) ^ 0x55ull);

    std::uint64_t mapped_pc = 0;
    CHECK(cache.lookup_guest_pc(blk->host_code + 2, mapped_pc));
    CHECK_EQ(mapped_pc, 0x10000ull);
    CHECK(cache.lookup_guest_pc(blk->host_code + 10, mapped_pc));
    CHECK_EQ(mapped_pc, 0x10008ull);
}

WINXNU_TEST(x64_emit_loop_with_labels) {
    X64Assembler a;
    // Sum 1..x[0] into x[1]
    a.mov(Reg64::Rcx, MemOp::base_disp(Reg64::Rbp, 0x000)); // n
    a.xor_(Reg64::Rax, Reg64::Rax);                         // sum = 0
    a.xor_(Reg64::Rdx, Reg64::Rdx);                         // i = 0
    Label loop_head;
    Label loop_done;
    a.bind(loop_head);
    a.cmp(Reg64::Rdx, Reg64::Rcx);
    a.jcc(Cond::GE, loop_done);
    a.inc(Reg64::Rdx);
    a.add(Reg64::Rax, Reg64::Rdx);
    a.jmp(loop_head);
    a.bind(loop_done);
    a.mov(MemOp::base_disp(Reg64::Rbp, 0x008), Reg64::Rax);
    emit_exit_block(a, ExitReason::BlockEnd);

    CodeCache cache;
    TranslatedBlock* blk = cache.publish_block(0x20000, 32, a.data(), a.size());
    REQUIRE(blk != nullptr);

    Arm64CpuState state{};
    state.x[0] = 100;
    const std::uint32_t rc = winxnu_jit_enter(&state, blk->host_code);
    CHECK_EQ(rc, static_cast<std::uint32_t>(ExitReason::BlockEnd));
    CHECK_EQ(state.x[1], 5050ull);
}

WINXNU_TEST(x64_emit_lock_cmpxchg16b) {
    alignas(16) std::uint64_t target[2] = {0x1111222233334444ull, 0x5555666677778888ull};

    X64Assembler a;
    // Expected old value in rdx:rax
    a.mov64_imm(Reg64::Rax, 0x1111222233334444ull);
    a.mov64_imm(Reg64::Rdx, 0x5555666677778888ull);
    // Desired new value in rcx:rbx
    a.mov64_imm(Reg64::Rbx, 0xAAAABBBBCCCCDDDDull);
    a.mov64_imm(Reg64::Rcx, 0x123456789ABCDEF0ull);
    // Address in r8
    a.mov64_imm(Reg64::R8, reinterpret_cast<std::uint64_t>(target));
    a.lock_cmpxchg16b(MemOp::base_disp(Reg64::R8, 0));
    a.xor_(Reg64::R9, Reg64::R9);
    a.setcc(Cond::E, Reg64::R9);
    a.mov(MemOp::base_disp(Reg64::Rbp, 0x000), Reg64::R9);
    emit_exit_block(a, ExitReason::BlockEnd);

    CodeCache cache;
    TranslatedBlock* blk = cache.publish_block(0x30000, 32, a.data(), a.size());
    REQUIRE(blk != nullptr);

    Arm64CpuState state{};
    const std::uint32_t rc = winxnu_jit_enter(&state, blk->host_code);
    CHECK_EQ(rc, static_cast<std::uint32_t>(ExitReason::BlockEnd));
    CHECK_EQ(state.x[0], 1ull);
    CHECK_EQ(target[0], 0xAAAABBBBCCCCDDDDull);
    CHECK_EQ(target[1], 0x123456789ABCDEF0ull);
}

WINXNU_TEST(x64_emit_avx2_fma3_vector_math) {
    const HostCpuFeatures f = detect_host_cpu_features();
    if (!f.avx2 || !f.fma3) {
        return;
    }

    alignas(32) float a_vals[8] = {1.f, 2.f, 3.f, 4.f, 5.f, 6.f, 7.f, 8.f};
    alignas(32) float b_vals[8] = {2.f, 2.f, 2.f, 2.f, 2.f, 2.f, 2.f, 2.f};
    alignas(32) float c_vals[8] = {10.f, 20.f, 30.f, 40.f, 50.f, 60.f, 70.f, 80.f};
    alignas(32) float out[8]{};

    X64Assembler a;
    a.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(a_vals));
    a.mov64_imm(Reg64::Rcx, reinterpret_cast<std::uint64_t>(b_vals));
    a.mov64_imm(Reg64::Rdx, reinterpret_cast<std::uint64_t>(c_vals));
    a.mov64_imm(Reg64::R8,  reinterpret_cast<std::uint64_t>(out));
    a.vmovdqu_load(XmmReg::Xmm0, MemOp::base_disp(Reg64::Rax, 0), true);
    a.vmovdqu_load(XmmReg::Xmm1, MemOp::base_disp(Reg64::Rcx, 0), true);
    a.vmovdqu_load(XmmReg::Xmm2, MemOp::base_disp(Reg64::Rdx, 0), true);
    // ymm0 = ymm0 * ymm1 + ymm2
    a.vfmadd213ps(XmmReg::Xmm0, XmmReg::Xmm1, XmmReg::Xmm2, true);
    a.vmovdqu_store(MemOp::base_disp(Reg64::R8, 0), XmmReg::Xmm0, true);
    a.vzeroupper();
    emit_exit_block(a, ExitReason::BlockEnd);

    CodeCache cache;
    TranslatedBlock* blk = cache.publish_block(0x40000, 32, a.data(), a.size());
    REQUIRE(blk != nullptr);

    Arm64CpuState state{};
    const std::uint32_t rc = winxnu_jit_enter(&state, blk->host_code);
    CHECK_EQ(rc, static_cast<std::uint32_t>(ExitReason::BlockEnd));
    for (int i = 0; i < 8; ++i) {
        CHECK_EQ(out[i], a_vals[i] * b_vals[i] + c_vals[i]);
    }
}

WINXNU_TEST(x64_emit_aesenc_and_pclmulqdq) {
    const HostCpuFeatures f = detect_host_cpu_features();
    if (!f.aes || !f.pclmulqdq) {
        return;
    }

    alignas(16) std::uint8_t aes_out[16]{};
    alignas(16) std::uint64_t pcl_out[2]{};

    X64Assembler a;
    a.pxor(XmmReg::Xmm0, XmmReg::Xmm0);
    a.pxor(XmmReg::Xmm1, XmmReg::Xmm1);
    a.aesenc(XmmReg::Xmm0, XmmReg::Xmm1);
    a.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(aes_out));
    a.movdqu(MemOp::base_disp(Reg64::Rax, 0), XmmReg::Xmm0);

    // PCLMULQDQ: 0x03 * 0x05 = 0x0F in GF(2)[x]
    a.mov64_imm(Reg64::Rcx, 0x03ull);
    a.mov64_imm(Reg64::Rdx, 0x05ull);
    a.movq_to_xmm(XmmReg::Xmm2, Reg64::Rcx);
    a.movq_to_xmm(XmmReg::Xmm3, Reg64::Rdx);
    a.pclmulqdq(XmmReg::Xmm2, XmmReg::Xmm3, 0x00);
    a.mov64_imm(Reg64::R8, reinterpret_cast<std::uint64_t>(pcl_out));
    a.movdqu(MemOp::base_disp(Reg64::R8, 0), XmmReg::Xmm2);
    emit_exit_block(a, ExitReason::BlockEnd);

    CodeCache cache;
    TranslatedBlock* blk = cache.publish_block(0x50000, 32, a.data(), a.size());
    REQUIRE(blk != nullptr);

    Arm64CpuState state{};
    const std::uint32_t rc = winxnu_jit_enter(&state, blk->host_code);
    CHECK_EQ(rc, static_cast<std::uint32_t>(ExitReason::BlockEnd));
    // SubBytes(0) = 0x63 for every byte; ShiftRows/MixColumns/AddRoundKey(0) keeps all 0x63.
    CHECK_EQ(aes_out[0], 0x63u);
    CHECK_EQ(pcl_out[0], 0x0Full);
    CHECK_EQ(pcl_out[1], 0x00ull);
}

WINXNU_TEST(x64_emit_call_c_helper) {
    X64Assembler a;
    a.mov(Reg64::Rcx, MemOp::base_disp(Reg64::Rbp, 0x000));
    a.mov(Reg64::Rdx, MemOp::base_disp(Reg64::Rbp, 0x008));
    a.mov(Reg64::R8,  MemOp::base_disp(Reg64::Rbp, 0x010));
    a.mov64_imm(Reg64::Rax, reinterpret_cast<std::uint64_t>(&c_helper_add_mul));
    a.mov64_imm(Reg64::R9,  reinterpret_cast<std::uint64_t>(&winxnu_jit_call_c_helper));
    a.call(Reg64::R9);
    a.mov(MemOp::base_disp(Reg64::Rbp, 0x018), Reg64::Rax);
    emit_exit_block(a, ExitReason::BlockEnd);

    CodeCache cache;
    TranslatedBlock* blk = cache.publish_block(0x60000, 32, a.data(), a.size());
    REQUIRE(blk != nullptr);

    Arm64CpuState state{};
    state.x[0] = 7;
    state.x[1] = 11;
    state.x[2] = 5;
    const std::uint32_t rc = winxnu_jit_enter(&state, blk->host_code);
    CHECK_EQ(rc, static_cast<std::uint32_t>(ExitReason::BlockEnd));
    CHECK_EQ(state.x[3], (7ull + 11ull) * 5ull);
}

WINXNU_TEST(code_cache_smc_invalidation_and_unlink) {
    CodeCache cache;

    X64Assembler blk_b_asm;
    blk_b_asm.mov64_imm(Reg64::Rax, 42);
    blk_b_asm.mov(MemOp::base_disp(Reg64::Rbp, 0x000), Reg64::Rax);
    emit_exit_block(blk_b_asm, ExitReason::BlockEnd);

    TranslatedBlock* blk_b = cache.publish_block(0x80000, 16, blk_b_asm.data(), blk_b_asm.size());
    REQUIRE(blk_b != nullptr);

    X64Assembler blk_a_asm;
    const std::size_t jmp_disp_off = blk_a_asm.emit_patchable_jmp_rel32();
    emit_exit_block(blk_a_asm, ExitReason::DirectBranch);

    TranslatedBlock* blk_a = cache.publish_block(0x70000, 16, blk_a_asm.data(), blk_a_asm.size());
    REQUIRE(blk_a != nullptr);

    std::uint8_t* patch_site = blk_a->host_code + (jmp_disp_off - 1);
    REQUIRE(cache.link_direct_jump(patch_site, 0x80000));

    // Before invalidation: blk_a jumps directly into blk_b -> x[0]=42, BlockEnd.
    Arm64CpuState state{};
    std::uint32_t rc = winxnu_jit_enter(&state, blk_a->host_code);
    CHECK_EQ(rc, static_cast<std::uint32_t>(ExitReason::BlockEnd));
    CHECK_EQ(state.x[0], 42ull);

    // Invalidate the 16 KiB page containing blk_b (0x80000..0x83FFF).
    const std::uint32_t prev_epoch = cache.epoch();
    const std::size_t inv = cache.invalidate_guest_range(0x80100, 4);
    CHECK_EQ(inv, static_cast<std::size_t>(1));
    CHECK_EQ(cache.epoch(), prev_epoch + 1u);
    CHECK(cache.lookup_block(0x80000) == nullptr);

    // After invalidation: jump site is unlinked to 5-byte NOP, so blk_a falls through to DirectBranch.
    state = Arm64CpuState{};
    rc = winxnu_jit_enter(&state, blk_a->host_code);
    CHECK_EQ(rc, static_cast<std::uint32_t>(ExitReason::DirectBranch));
    CHECK_EQ(state.x[0], 0ull);
}

WINXNU_TEST(code_cache_ibtc_helpers) {
    IbtcEntry* ibtc = CodeCache::allocate_ibtc();
    REQUIRE(ibtc != nullptr);
    CHECK(CodeCache::ibtc_lookup(ibtc, 0x1000) == nullptr);

    int dummy = 0;
    CodeCache::ibtc_insert(ibtc, 0x1000, &dummy);
    CHECK_EQ(CodeCache::ibtc_lookup(ibtc, 0x1000), static_cast<void*>(&dummy));

    CodeCache::clear_ibtc(ibtc);
    CHECK(CodeCache::ibtc_lookup(ibtc, 0x1000) == nullptr);

    CodeCache::free_ibtc(ibtc);
}
