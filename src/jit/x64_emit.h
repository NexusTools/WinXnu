// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace winxnu::jit {

struct HostCpuFeatures {
    bool sse2 = false;
    bool sse3 = false;
    bool ssse3 = false;
    bool sse4_1 = false;
    bool sse4_2 = false;
    bool popcnt = false;
    bool lzcnt = false;
    bool cmpxchg16b = false;
    bool aes = false;
    bool pclmulqdq = false;
    bool avx = false;
    bool avx2 = false;
    bool fma3 = false;
    bool f16c = false;
    bool bmi1 = false;
    bool bmi2 = false;
    bool sha = false;
    bool movbe = false;
};

HostCpuFeatures detect_host_cpu_features() noexcept;

enum class Reg64 : std::uint8_t {
    Rax = 0,
    Rcx = 1,
    Rdx = 2,
    Rbx = 3,
    Rsp = 4,
    Rbp = 5,
    Rsi = 6,
    Rdi = 7,
    R8  = 8,
    R9  = 9,
    R10 = 10,
    R11 = 11,
    R12 = 12,
    R13 = 13,
    R14 = 14,
    R15 = 15,
    None = 0xFF,
};

enum class XmmReg : std::uint8_t {
    Xmm0  = 0,
    Xmm1  = 1,
    Xmm2  = 2,
    Xmm3  = 3,
    Xmm4  = 4,
    Xmm5  = 5,
    Xmm6  = 6,
    Xmm7  = 7,
    Xmm8  = 8,
    Xmm9  = 9,
    Xmm10 = 10,
    Xmm11 = 11,
    Xmm12 = 12,
    Xmm13 = 13,
    Xmm14 = 14,
    Xmm15 = 15,
};

enum class Cond : std::uint8_t {
    O  = 0x0,
    NO = 0x1,
    B  = 0x2, // C / NAE
    AE = 0x3, // NC / NB
    E  = 0x4, // Z
    NE = 0x5, // NZ
    BE = 0x6, // NA
    A  = 0x7, // NBE
    S  = 0x8,
    NS = 0x9,
    P  = 0xA, // PE
    NP = 0xB, // PO
    L  = 0xC, // NGE
    GE = 0xD, // NL
    LE = 0xE, // NG
    G  = 0xF, // NLE
};

struct MemOp {
    Reg64 base = Reg64::None;
    Reg64 index = Reg64::None;
    std::uint8_t scale = 1; // 1, 2, 4, 8
    std::int32_t disp = 0;
    bool rip_relative = false;

    static constexpr MemOp base_disp(Reg64 b, std::int32_t d = 0) noexcept {
        return MemOp{b, Reg64::None, 1, d, false};
    }
    static constexpr MemOp base_index(Reg64 b, Reg64 idx, std::uint8_t sc = 1, std::int32_t d = 0) noexcept {
        return MemOp{b, idx, sc, d, false};
    }
    static constexpr MemOp rip_disp(std::int32_t d) noexcept {
        return MemOp{Reg64::None, Reg64::None, 1, d, true};
    }
};

struct Label {
    bool bound = false;
    std::size_t bound_offset = 0;
    std::vector<std::size_t> fixups;
};

class X64Assembler {
public:
    X64Assembler() = default;

    void clear() noexcept;
    void reserve(std::size_t bytes);

    const std::uint8_t* data() const noexcept { return buf_.data(); }
    std::uint8_t* data() noexcept { return buf_.data(); }
    std::size_t size() const noexcept { return buf_.size(); }
    const std::vector<std::uint8_t>& buffer() const noexcept { return buf_; }

    void emit8(std::uint8_t v);
    void emit16(std::uint16_t v);
    void emit32(std::uint32_t v);
    void emit64(std::uint64_t v);

    // Label & patching
    void bind(Label& label);
    void patch_rel32(std::size_t disp_offset, std::int32_t value) noexcept;
    std::size_t emit_patchable_jmp_rel32();
    static bool patch_direct_jmp(std::uint8_t* site, const void* target) noexcept;
    static void patch_jmp_to_nop_or_ud2(std::uint8_t* site) noexcept;

    // GPR moves & address calculation
    void mov(Reg64 dst, Reg64 src);
    void mov(Reg64 dst, const MemOp& src);
    void mov(const MemOp& dst, Reg64 src);
    void mov32(Reg64 dst, Reg64 src);
    void mov32(Reg64 dst, const MemOp& src);
    void mov32(const MemOp& dst, Reg64 src);
    void mov16(Reg64 dst, const MemOp& src);
    void mov16(const MemOp& dst, Reg64 src);
    void mov8(Reg64 dst, const MemOp& src);
    void mov8(const MemOp& dst, Reg64 src);
    void mov32_imm(Reg64 dst, std::uint32_t imm);
    void mov64_imm(Reg64 dst, std::uint64_t imm);
    void mov_mem_imm32(const MemOp& dst, std::int32_t imm);
    void mov32_mem_imm(const MemOp& dst, std::int32_t imm);
    void movzx8(Reg64 dst, Reg64 src);
    void movzx8(Reg64 dst, const MemOp& src);
    void movzx16(Reg64 dst, Reg64 src);
    void movzx16(Reg64 dst, const MemOp& src);
    void movsx8(Reg64 dst, const MemOp& src);
    void movsx16(Reg64 dst, const MemOp& src);
    void movsxd(Reg64 dst, Reg64 src);
    void movsxd(Reg64 dst, const MemOp& src);
    void lea(Reg64 dst, const MemOp& src);

    // Stack
    void push(Reg64 reg);
    void pop(Reg64 reg);

    // ALU (64-bit)
    void add(Reg64 dst, Reg64 src);
    void add(Reg64 dst, const MemOp& src);
    void add(const MemOp& dst, Reg64 src);
    void add(Reg64 dst, std::int32_t imm);
    void sub(Reg64 dst, Reg64 src);
    void sub(Reg64 dst, const MemOp& src);
    void sub(const MemOp& dst, Reg64 src);
    void sub(Reg64 dst, std::int32_t imm);
    void and_(Reg64 dst, Reg64 src);
    void and_(Reg64 dst, const MemOp& src);
    void and_(Reg64 dst, std::int32_t imm);
    void or_(Reg64 dst, Reg64 src);
    void or_(Reg64 dst, const MemOp& src);
    void or_(Reg64 dst, std::int32_t imm);
    void xor_(Reg64 dst, Reg64 src);
    void xor_(Reg64 dst, const MemOp& src);
    void xor_(Reg64 dst, std::int32_t imm);
    void cmp(Reg64 lhs, Reg64 rhs);
    void cmp(Reg64 lhs, const MemOp& rhs);
    void cmp(const MemOp& lhs, Reg64 rhs);
    void cmp(Reg64 lhs, std::int32_t imm);
    void cmp(const MemOp& lhs, std::int32_t imm);
    void cmp32(const MemOp& lhs, std::int32_t imm);
    void test(Reg64 lhs, Reg64 rhs);
    void test(Reg64 lhs, std::int32_t imm);
    void neg(Reg64 reg);
    void not_(Reg64 reg);
    void inc(Reg64 reg);
    void dec(Reg64 reg);
    void xchg(Reg64 a, Reg64 b);

    // ALU (32-bit)
    void add32(Reg64 dst, Reg64 src);
    void add32(Reg64 dst, std::int32_t imm);
    void sub32(Reg64 dst, Reg64 src);
    void sub32(Reg64 dst, std::int32_t imm);
    void and32(Reg64 dst, Reg64 src);
    void or32(Reg64 dst, Reg64 src);
    void xor32(Reg64 dst, Reg64 src);
    void cmp32(Reg64 lhs, Reg64 rhs);
    void cmp32(Reg64 lhs, std::int32_t imm);
    void test32(Reg64 lhs, Reg64 rhs);

    // Shifts & rotates
    void shl(Reg64 dst, std::uint8_t imm);
    void shr(Reg64 dst, std::uint8_t imm);
    void sar(Reg64 dst, std::uint8_t imm);
    void rol(Reg64 dst, std::uint8_t imm);
    void ror(Reg64 dst, std::uint8_t imm);
    void shl_cl(Reg64 dst);
    void shr_cl(Reg64 dst);
    void sar_cl(Reg64 dst);
    void rol_cl(Reg64 dst);
    void ror_cl(Reg64 dst);

    // Multiply / Divide
    void mul(Reg64 src);
    void imul(Reg64 src);
    void imul(Reg64 dst, Reg64 src);
    void imul(Reg64 dst, Reg64 src, std::int32_t imm);
    void div(Reg64 src);
    void idiv(Reg64 src);
    void mul32(Reg64 src);
    void imul32(Reg64 src);
    void div32(Reg64 src);
    void idiv32(Reg64 src);
    void cqo();
    void cdq();

    // Conditional
    void cmovcc(Cond cc, Reg64 dst, Reg64 src);
    void setcc(Cond cc, Reg64 dst);

    // Bit manipulation & BMI1 / BMI2
    void bswap(Reg64 reg);
    void bswap32(Reg64 reg);
    void lzcnt(Reg64 dst, Reg64 src);
    void tzcnt(Reg64 dst, Reg64 src);
    void popcnt(Reg64 dst, Reg64 src);
    void andn(Reg64 dst, Reg64 src1, Reg64 src2);
    void bextr(Reg64 dst, Reg64 src, Reg64 ctrl);
    void blsi(Reg64 dst, Reg64 src);
    void blsr(Reg64 dst, Reg64 src);
    void bzhi(Reg64 dst, Reg64 src, Reg64 idx);
    void pext(Reg64 dst, Reg64 src, Reg64 mask);
    void pdep(Reg64 dst, Reg64 src, Reg64 mask);
    void sarx(Reg64 dst, Reg64 src, Reg64 shift);
    void shlx(Reg64 dst, Reg64 src, Reg64 shift);
    void shrx(Reg64 dst, Reg64 src, Reg64 shift);
    void rorx(Reg64 dst, Reg64 src, std::uint8_t imm);

    // Atomics & memory barriers
    void lock_xadd(const MemOp& dst, Reg64 src);
    void lock_xchg(const MemOp& dst, Reg64 src);
    void lock_cmpxchg(const MemOp& dst, Reg64 src);
    void lock_cmpxchg16b(const MemOp& dst);
    void mfence();

    // Flags
    void cmc();
    void clc();
    void stc();
    void lahf();
    void sahf();

    // Control flow
    void jmp(Label& target);
    void jmp(Reg64 target);
    void jmp(const MemOp& target);
    void jmp_rel32(std::int32_t rel);
    void jcc(Cond cc, Label& target);
    void call(Label& target);
    void call(Reg64 target);
    void call(const MemOp& target);
    void ret();
    void nop();
    void ud2();
    void int3();

    // SSE2 / SSSE3 / SSE4.1 / SSE4.2
    void movdqa(XmmReg dst, XmmReg src);
    void movdqa(XmmReg dst, const MemOp& src);
    void movdqa(const MemOp& dst, XmmReg src);
    void movdqu(XmmReg dst, XmmReg src);
    void movdqu(XmmReg dst, const MemOp& src);
    void movdqu(const MemOp& dst, XmmReg src);
    void movaps(XmmReg dst, XmmReg src);
    void movups(XmmReg dst, const MemOp& src);
    void movups(const MemOp& dst, XmmReg src);
    void movd_to_xmm(XmmReg dst, Reg64 src);
    void movd_from_xmm(Reg64 dst, XmmReg src);
    void movq_to_xmm(XmmReg dst, Reg64 src);
    void movq_from_xmm(Reg64 dst, XmmReg src);
    void pxor(XmmReg dst, XmmReg src);
    void por(XmmReg dst, XmmReg src);
    void pand(XmmReg dst, XmmReg src);
    void pandn(XmmReg dst, XmmReg src);
    void paddd(XmmReg dst, XmmReg src);
    void paddq(XmmReg dst, XmmReg src);
    void psubd(XmmReg dst, XmmReg src);
    void psubq(XmmReg dst, XmmReg src);
    void addps(XmmReg dst, XmmReg src);
    void addpd(XmmReg dst, XmmReg src);
    void subps(XmmReg dst, XmmReg src);
    void subpd(XmmReg dst, XmmReg src);
    void mulps(XmmReg dst, XmmReg src);
    void mulpd(XmmReg dst, XmmReg src);
    void divps(XmmReg dst, XmmReg src);
    void divpd(XmmReg dst, XmmReg src);
    void pshufb(XmmReg dst, XmmReg src);
    void palignr(XmmReg dst, XmmReg src, std::uint8_t imm);
    void pblendvb(XmmReg dst, XmmReg src);
    void pinsrd(XmmReg dst, Reg64 src, std::uint8_t imm);
    void pinsrq(XmmReg dst, Reg64 src, std::uint8_t imm);
    void pextrd(Reg64 dst, XmmReg src, std::uint8_t imm);
    void pextrq(Reg64 dst, XmmReg src, std::uint8_t imm);
    void pmulld(XmmReg dst, XmmReg src);
    void pcmpgtd(XmmReg dst, XmmReg src);
    void pcmpeqd(XmmReg dst, XmmReg src);

    // AVX2 / FMA3 / F16C (VEX encoded; l=false -> 128-bit XMM, l=true -> 256-bit YMM)
    void vzeroupper();
    void vmovdqu_load(XmmReg dst, const MemOp& src, bool ymm = true);
    void vmovdqu_store(const MemOp& dst, XmmReg src, bool ymm = true);
    void vpaddd(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm = true);
    void vpaddq(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm = true);
    void vpxor(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm = true);
    void vaddps(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm = true);
    void vaddpd(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm = true);
    void vmulps(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm = true);
    void vfmadd213ps(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm = true);
    void vfmadd213pd(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm = true);
    void vfmadd231ps(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm = true);
    void vfmadd231pd(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm = true);
    void vcvtph2ps(XmmReg dst, XmmReg src, bool ymm = false);
    void vcvtps2ph(XmmReg dst, XmmReg src, std::uint8_t imm, bool ymm = false);

    // AES-NI / PCLMULQDQ / SHA-NI
    void aesenc(XmmReg dst, XmmReg src);
    void aesenclast(XmmReg dst, XmmReg src);
    void aesdec(XmmReg dst, XmmReg src);
    void aesdeclast(XmmReg dst, XmmReg src);
    void aesimc(XmmReg dst, XmmReg src);
    void aeskeygenassist(XmmReg dst, XmmReg src, std::uint8_t imm);
    void pclmulqdq(XmmReg dst, XmmReg src, std::uint8_t imm);
    void sha1rnds4(XmmReg dst, XmmReg src, std::uint8_t imm);
    void sha1nexte(XmmReg dst, XmmReg src);
    void sha1msg1(XmmReg dst, XmmReg src);
    void sha1msg2(XmmReg dst, XmmReg src);
    void sha256rnds2(XmmReg dst, XmmReg src);
    void sha256msg1(XmmReg dst, XmmReg src);
    void sha256msg2(XmmReg dst, XmmReg src);

private:
    std::vector<std::uint8_t> buf_;

    static constexpr std::uint8_t reg_id(Reg64 r) noexcept { return static_cast<std::uint8_t>(r) & 7u; }
    static constexpr std::uint8_t reg_hi(Reg64 r) noexcept { return (static_cast<std::uint8_t>(r) >> 3) & 1u; }
    static constexpr std::uint8_t xmm_id(XmmReg r) noexcept { return static_cast<std::uint8_t>(r) & 7u; }
    static constexpr std::uint8_t xmm_hi(XmmReg r) noexcept { return (static_cast<std::uint8_t>(r) >> 3) & 1u; }

    void emit_rex(bool w, bool r, bool x, bool b);
    void emit_rex_if_needed(bool w, std::uint8_t r_reg, std::uint8_t rm_reg);
    void emit_rex_mem(bool w, std::uint8_t reg_field, const MemOp& mem);
    void emit_modrm_reg(std::uint8_t reg_field, std::uint8_t rm_field);
    void emit_modrm_mem(std::uint8_t reg_field, const MemOp& mem);

    // VEX 3-byte prefix: map (1=0F, 2=0F38, 3=0F3A), w, vvvv, l, pp (0=none,1=66,2=F3,3=F2)
    void emit_vex3(std::uint8_t r_reg, std::uint8_t x_reg, std::uint8_t b_reg,
                   std::uint8_t map, bool w, std::uint8_t vvvv, bool l, std::uint8_t pp);

    void emit_alu_rr(std::uint8_t op, Reg64 dst, Reg64 src, bool w = true);
    void emit_alu_rm(std::uint8_t op, Reg64 dst, const MemOp& src, bool w = true);
    void emit_alu_mr(std::uint8_t op, const MemOp& dst, Reg64 src, bool w = true);
    void emit_alu_ri(std::uint8_t ext, Reg64 dst, std::int32_t imm, bool w = true);
    void emit_shift_imm(std::uint8_t ext, Reg64 dst, std::uint8_t imm);
    void emit_shift_cl(std::uint8_t ext, Reg64 dst);
    void emit_sse_66_0f(std::uint8_t op, XmmReg dst, XmmReg src);
    void emit_sse_66_0f38(std::uint8_t op, XmmReg dst, XmmReg src);
    void emit_sse_0f(std::uint8_t op, XmmReg dst, XmmReg src);
    void emit_sse_0f38(std::uint8_t op, XmmReg dst, XmmReg src);
    void emit_vex_rrr(std::uint8_t map, bool w, bool l, std::uint8_t pp, std::uint8_t op,
                      XmmReg dst, XmmReg src1, XmmReg src2);
};

} // namespace winxnu::jit
