// SPDX-License-Identifier: GPL-3.0-or-later
#include "x64_emit.h"

#include <cstring>
#include <intrin.h>

namespace winxnu::jit {

HostCpuFeatures detect_host_cpu_features() noexcept {
    HostCpuFeatures f{};
    int info[4]{};

    __cpuid(info, 0);
    const int max_leaf = info[0];

    if (max_leaf >= 1) {
        __cpuid(info, 1);
        const auto ecx1 = static_cast<std::uint32_t>(info[2]);
        const auto edx1 = static_cast<std::uint32_t>(info[3]);
        f.sse2       = (edx1 & (1u << 26)) != 0;
        f.sse3       = (ecx1 & (1u << 0))  != 0;
        f.pclmulqdq  = (ecx1 & (1u << 1))  != 0;
        f.ssse3      = (ecx1 & (1u << 9))  != 0;
        f.fma3       = (ecx1 & (1u << 12)) != 0;
        f.cmpxchg16b = (ecx1 & (1u << 13)) != 0;
        f.sse4_1     = (ecx1 & (1u << 19)) != 0;
        f.sse4_2     = (ecx1 & (1u << 20)) != 0;
        f.movbe      = (ecx1 & (1u << 22)) != 0;
        f.popcnt     = (ecx1 & (1u << 23)) != 0;
        f.aes        = (ecx1 & (1u << 25)) != 0;
        const bool osxsave = (ecx1 & (1u << 27)) != 0;
        const bool avx_hw  = (ecx1 & (1u << 28)) != 0;
        f.f16c       = (ecx1 & (1u << 29)) != 0;

        bool os_ymm_enabled = false;
        if (osxsave && avx_hw) {
            const std::uint64_t xcr0 = _xgetbv(0);
            os_ymm_enabled = (xcr0 & 0x6u) == 0x6u;
        }
        f.avx = avx_hw && os_ymm_enabled;
        if (!f.avx) {
            f.fma3 = false;
            f.f16c = false;
        }
    }

    if (max_leaf >= 7) {
        __cpuidex(info, 7, 0);
        const auto ebx7 = static_cast<std::uint32_t>(info[1]);
        f.bmi1 = (ebx7 & (1u << 3))  != 0;
        f.avx2 = f.avx && ((ebx7 & (1u << 5)) != 0);
        f.bmi2 = (ebx7 & (1u << 8))  != 0;
        f.sha  = (ebx7 & (1u << 29)) != 0;
    }

    __cpuid(info, static_cast<int>(0x80000000u));
    const auto max_ext = static_cast<std::uint32_t>(info[0]);
    if (max_ext >= 0x80000001u) {
        __cpuid(info, static_cast<int>(0x80000001u));
        const auto ecx_ext = static_cast<std::uint32_t>(info[2]);
        f.lzcnt = (ecx_ext & (1u << 5)) != 0;
    }

    return f;
}

void X64Assembler::clear() noexcept {
    buf_.clear();
}

void X64Assembler::reserve(std::size_t bytes) {
    buf_.reserve(bytes);
}

void X64Assembler::emit8(std::uint8_t v) {
    buf_.push_back(v);
}

void X64Assembler::emit16(std::uint16_t v) {
    const std::size_t pos = buf_.size();
    buf_.resize(pos + 2);
    std::memcpy(buf_.data() + pos, &v, 2);
}

void X64Assembler::emit32(std::uint32_t v) {
    const std::size_t pos = buf_.size();
    buf_.resize(pos + 4);
    std::memcpy(buf_.data() + pos, &v, 4);
}

void X64Assembler::emit64(std::uint64_t v) {
    const std::size_t pos = buf_.size();
    buf_.resize(pos + 8);
    std::memcpy(buf_.data() + pos, &v, 8);
}

void X64Assembler::patch_rel32(std::size_t disp_offset, std::int32_t value) noexcept {
    std::memcpy(buf_.data() + disp_offset, &value, 4);
}

void X64Assembler::bind(Label& label) {
    label.bound = true;
    label.bound_offset = buf_.size();
    for (const std::size_t fixup_off : label.fixups) {
        const auto rel = static_cast<std::int64_t>(label.bound_offset) -
                         static_cast<std::int64_t>(fixup_off + 4);
        patch_rel32(fixup_off, static_cast<std::int32_t>(rel));
    }
    label.fixups.clear();
}

std::size_t X64Assembler::emit_patchable_jmp_rel32() {
    emit8(0xE9);
    const std::size_t disp_off = buf_.size();
    emit32(0);
    return disp_off;
}

bool X64Assembler::patch_direct_jmp(std::uint8_t* site, const void* target) noexcept {
    if (site == nullptr || target == nullptr) {
        return false;
    }
    const auto next_ip = reinterpret_cast<std::uintptr_t>(site) + 5;
    const auto dst = reinterpret_cast<std::uintptr_t>(target);
    const auto diff = static_cast<std::int64_t>(dst) - static_cast<std::int64_t>(next_ip);
    if (diff < INT32_MIN || diff > INT32_MAX) {
        return false;
    }
    const auto rel = static_cast<std::int32_t>(diff);
    site[0] = 0xE9;
    std::memcpy(site + 1, &rel, 4);
    return true;
}

void X64Assembler::patch_jmp_to_nop_or_ud2(std::uint8_t* site) noexcept {
    if (site == nullptr) {
        return;
    }
    // 5-byte NOP: 0F 1F 44 00 00
    static constexpr std::uint8_t kNop5[5] = {0x0F, 0x1F, 0x44, 0x00, 0x00};
    std::memcpy(site, kNop5, sizeof(kNop5));
}

// ============================================================================
// Encoding helpers
// ============================================================================

void X64Assembler::emit_rex(bool w, bool r, bool x, bool b) {
    const auto rex = static_cast<std::uint8_t>(
        0x40u | (w ? 0x08u : 0u) | (r ? 0x04u : 0u) | (x ? 0x02u : 0u) | (b ? 0x01u : 0u));
    emit8(rex);
}

void X64Assembler::emit_rex_if_needed(bool w, std::uint8_t r_reg, std::uint8_t rm_reg) {
    const bool r = (r_reg & 8u) != 0;
    const bool b = (rm_reg & 8u) != 0;
    if (w || r || b) {
        emit_rex(w, r, false, b);
    }
}

void X64Assembler::emit_rex_mem(bool w, std::uint8_t reg_field, const MemOp& mem) {
    const bool r = (reg_field & 8u) != 0;
    const bool x = (mem.index != Reg64::None) && ((static_cast<std::uint8_t>(mem.index) & 8u) != 0);
    const bool b = (!mem.rip_relative && mem.base != Reg64::None) &&
                   ((static_cast<std::uint8_t>(mem.base) & 8u) != 0);
    if (w || r || x || b) {
        emit_rex(w, r, x, b);
    }
}

void X64Assembler::emit_modrm_reg(std::uint8_t reg_field, std::uint8_t rm_field) {
    emit8(static_cast<std::uint8_t>(0xC0u | ((reg_field & 7u) << 3) | (rm_field & 7u)));
}

void X64Assembler::emit_modrm_mem(std::uint8_t reg_field, const MemOp& mem) {
    const std::uint8_t r = static_cast<std::uint8_t>((reg_field & 7u) << 3);

    if (mem.rip_relative) {
        emit8(static_cast<std::uint8_t>(r | 0x05u));
        emit32(static_cast<std::uint32_t>(mem.disp));
        return;
    }

    const bool has_index = (mem.index != Reg64::None);
    const std::uint8_t base_id = reg_id(mem.base);
    const bool needs_sib = has_index || (base_id == 4u);

    std::uint8_t mod = 0;
    if (mem.disp == 0 && base_id != 5u) {
        mod = 0x00u;
    } else if (mem.disp >= -128 && mem.disp <= 127) {
        mod = 0x40u;
    } else {
        mod = 0x80u;
    }

    if (!needs_sib) {
        emit8(static_cast<std::uint8_t>(mod | r | base_id));
    } else {
        emit8(static_cast<std::uint8_t>(mod | r | 0x04u));
        std::uint8_t ss = 0;
        switch (mem.scale) {
            case 2: ss = 1; break;
            case 4: ss = 2; break;
            case 8: ss = 3; break;
            default: ss = 0; break;
        }
        const std::uint8_t idx_id = has_index ? reg_id(mem.index) : 4u;
        emit8(static_cast<std::uint8_t>((ss << 6) | (idx_id << 3) | base_id));
    }

    if (mod == 0x40u) {
        emit8(static_cast<std::uint8_t>(static_cast<std::int8_t>(mem.disp)));
    } else if (mod == 0x80u) {
        emit32(static_cast<std::uint32_t>(mem.disp));
    }
}

void X64Assembler::emit_vex3(std::uint8_t r_reg, std::uint8_t x_reg, std::uint8_t b_reg,
                             std::uint8_t map, bool w, std::uint8_t vvvv, bool l, std::uint8_t pp) {
    emit8(0xC4u);
    const std::uint8_t rx = static_cast<std::uint8_t>(
        (((r_reg & 8u) == 0) ? 0x80u : 0u) |
        (((x_reg & 8u) == 0) ? 0x40u : 0u) |
        (((b_reg & 8u) == 0) ? 0x20u : 0u) |
        (map & 0x1Fu));
    const std::uint8_t wvlp = static_cast<std::uint8_t>(
        (w ? 0x80u : 0u) |
        (((~vvvv) & 0x0Fu) << 3) |
        (l ? 0x04u : 0u) |
        (pp & 0x03u));
    emit8(rx);
    emit8(wvlp);
}

// ============================================================================
// GPR Moves & LEA
// ============================================================================

void X64Assembler::mov(Reg64 dst, Reg64 src) {
    emit_rex_if_needed(true, static_cast<std::uint8_t>(src), static_cast<std::uint8_t>(dst));
    emit8(0x89u);
    emit_modrm_reg(reg_id(src), reg_id(dst));
}

void X64Assembler::mov(Reg64 dst, const MemOp& src) {
    emit_rex_mem(true, static_cast<std::uint8_t>(dst), src);
    emit8(0x8Bu);
    emit_modrm_mem(reg_id(dst), src);
}

void X64Assembler::mov(const MemOp& dst, Reg64 src) {
    emit_rex_mem(true, static_cast<std::uint8_t>(src), dst);
    emit8(0x89u);
    emit_modrm_mem(reg_id(src), dst);
}

void X64Assembler::mov32(Reg64 dst, Reg64 src) {
    emit_rex_if_needed(false, static_cast<std::uint8_t>(src), static_cast<std::uint8_t>(dst));
    emit8(0x89u);
    emit_modrm_reg(reg_id(src), reg_id(dst));
}

void X64Assembler::mov32(Reg64 dst, const MemOp& src) {
    emit_rex_mem(false, static_cast<std::uint8_t>(dst), src);
    emit8(0x8Bu);
    emit_modrm_mem(reg_id(dst), src);
}

void X64Assembler::mov32(const MemOp& dst, Reg64 src) {
    emit_rex_mem(false, static_cast<std::uint8_t>(src), dst);
    emit8(0x89u);
    emit_modrm_mem(reg_id(src), dst);
}

void X64Assembler::mov16(Reg64 dst, const MemOp& src) {
    emit8(0x66u);
    emit_rex_mem(false, static_cast<std::uint8_t>(dst), src);
    emit8(0x8Bu);
    emit_modrm_mem(reg_id(dst), src);
}

void X64Assembler::mov16(const MemOp& dst, Reg64 src) {
    emit8(0x66u);
    emit_rex_mem(false, static_cast<std::uint8_t>(src), dst);
    emit8(0x89u);
    emit_modrm_mem(reg_id(src), dst);
}

void X64Assembler::mov8(Reg64 dst, const MemOp& src) {
    emit_rex_mem(false, static_cast<std::uint8_t>(dst), src);
    if (static_cast<std::uint8_t>(dst) >= 4u && static_cast<std::uint8_t>(dst) <= 7u) {
        // Ensure REX byte for spl/bpl/sil/dil
        if (buf_.empty() || (buf_.back() & 0xF0u) != 0x40u) {
            emit8(0x40u);
        }
    }
    emit8(0x8Au);
    emit_modrm_mem(reg_id(dst), src);
}

void X64Assembler::mov8(const MemOp& dst, Reg64 src) {
    const auto s = static_cast<std::uint8_t>(src);
    const bool r = (s & 8u) != 0;
    const bool x = (dst.index != Reg64::None) && ((static_cast<std::uint8_t>(dst.index) & 8u) != 0);
    const bool b = (!dst.rip_relative && dst.base != Reg64::None) &&
                   ((static_cast<std::uint8_t>(dst.base) & 8u) != 0);
    if (r || x || b || (s >= 4u && s <= 7u)) {
        emit_rex(false, r, x, b);
    }
    emit8(0x88u);
    emit_modrm_mem(reg_id(src), dst);
}

void X64Assembler::mov32_imm(Reg64 dst, std::uint32_t imm) {
    if (reg_hi(dst) != 0) {
        emit_rex(false, false, false, true);
    }
    emit8(static_cast<std::uint8_t>(0xB8u + reg_id(dst)));
    emit32(imm);
}

void X64Assembler::mov64_imm(Reg64 dst, std::uint64_t imm) {
    if (imm <= 0xFFFFFFFFull) {
        mov32_imm(dst, static_cast<std::uint32_t>(imm));
        return;
    }
    emit_rex(true, false, false, reg_hi(dst) != 0);
    emit8(static_cast<std::uint8_t>(0xB8u + reg_id(dst)));
    emit64(imm);
}

void X64Assembler::mov_mem_imm32(const MemOp& dst, std::int32_t imm) {
    emit_rex_mem(true, 0, dst);
    emit8(0xC7u);
    emit_modrm_mem(0, dst);
    emit32(static_cast<std::uint32_t>(imm));
}

void X64Assembler::mov32_mem_imm(const MemOp& dst, std::int32_t imm) {
    emit_rex_mem(false, 0, dst);
    emit8(0xC7u);
    emit_modrm_mem(0, dst);
    emit32(static_cast<std::uint32_t>(imm));
}

void X64Assembler::movzx8(Reg64 dst, Reg64 src) {
    emit_rex(false, reg_hi(dst) != 0, false, reg_hi(src) != 0);
    emit8(0x0Fu);
    emit8(0xB6u);
    emit_modrm_reg(reg_id(dst), reg_id(src));
}

void X64Assembler::movzx8(Reg64 dst, const MemOp& src) {
    emit_rex_mem(false, static_cast<std::uint8_t>(dst), src);
    emit8(0x0Fu);
    emit8(0xB6u);
    emit_modrm_mem(reg_id(dst), src);
}

void X64Assembler::movzx16(Reg64 dst, Reg64 src) {
    emit_rex_if_needed(false, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu);
    emit8(0xB7u);
    emit_modrm_reg(reg_id(dst), reg_id(src));
}

void X64Assembler::movzx16(Reg64 dst, const MemOp& src) {
    emit_rex_mem(false, static_cast<std::uint8_t>(dst), src);
    emit8(0x0Fu);
    emit8(0xB7u);
    emit_modrm_mem(reg_id(dst), src);
}

void X64Assembler::movsx8(Reg64 dst, const MemOp& src) {
    emit_rex_mem(true, static_cast<std::uint8_t>(dst), src);
    emit8(0x0Fu);
    emit8(0xBEu);
    emit_modrm_mem(reg_id(dst), src);
}

void X64Assembler::movsx16(Reg64 dst, const MemOp& src) {
    emit_rex_mem(true, static_cast<std::uint8_t>(dst), src);
    emit8(0x0Fu);
    emit8(0xBFu);
    emit_modrm_mem(reg_id(dst), src);
}

void X64Assembler::movsxd(Reg64 dst, Reg64 src) {
    emit_rex_if_needed(true, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x63u);
    emit_modrm_reg(reg_id(dst), reg_id(src));
}

void X64Assembler::movsxd(Reg64 dst, const MemOp& src) {
    emit_rex_mem(true, static_cast<std::uint8_t>(dst), src);
    emit8(0x63u);
    emit_modrm_mem(reg_id(dst), src);
}

void X64Assembler::lea(Reg64 dst, const MemOp& src) {
    emit_rex_mem(true, static_cast<std::uint8_t>(dst), src);
    emit8(0x8Du);
    emit_modrm_mem(reg_id(dst), src);
}

// ============================================================================
// Stack
// ============================================================================

void X64Assembler::push(Reg64 reg) {
    if (reg_hi(reg) != 0) {
        emit_rex(false, false, false, true);
    }
    emit8(static_cast<std::uint8_t>(0x50u + reg_id(reg)));
}

void X64Assembler::pop(Reg64 reg) {
    if (reg_hi(reg) != 0) {
        emit_rex(false, false, false, true);
    }
    emit8(static_cast<std::uint8_t>(0x58u + reg_id(reg)));
}

// ============================================================================
// ALU
// ============================================================================

void X64Assembler::emit_alu_rr(std::uint8_t op, Reg64 dst, Reg64 src, bool w) {
    emit_rex_if_needed(w, static_cast<std::uint8_t>(src), static_cast<std::uint8_t>(dst));
    emit8(op);
    emit_modrm_reg(reg_id(src), reg_id(dst));
}

void X64Assembler::emit_alu_rm(std::uint8_t op, Reg64 dst, const MemOp& src, bool w) {
    emit_rex_mem(w, static_cast<std::uint8_t>(dst), src);
    emit8(op);
    emit_modrm_mem(reg_id(dst), src);
}

void X64Assembler::emit_alu_mr(std::uint8_t op, const MemOp& dst, Reg64 src, bool w) {
    emit_rex_mem(w, static_cast<std::uint8_t>(src), dst);
    emit8(op);
    emit_modrm_mem(reg_id(src), dst);
}

void X64Assembler::emit_alu_ri(std::uint8_t ext, Reg64 dst, std::int32_t imm, bool w) {
    emit_rex_if_needed(w, 0, static_cast<std::uint8_t>(dst));
    if (imm >= -128 && imm <= 127) {
        emit8(0x83u);
        emit_modrm_reg(ext, reg_id(dst));
        emit8(static_cast<std::uint8_t>(static_cast<std::int8_t>(imm)));
    } else {
        emit8(0x81u);
        emit_modrm_reg(ext, reg_id(dst));
        emit32(static_cast<std::uint32_t>(imm));
    }
}

void X64Assembler::add(Reg64 dst, Reg64 src) { emit_alu_rr(0x01u, dst, src); }
void X64Assembler::add(Reg64 dst, const MemOp& src) { emit_alu_rm(0x03u, dst, src); }
void X64Assembler::add(const MemOp& dst, Reg64 src) { emit_alu_mr(0x01u, dst, src); }
void X64Assembler::add(Reg64 dst, std::int32_t imm) { emit_alu_ri(0, dst, imm); }

void X64Assembler::sub(Reg64 dst, Reg64 src) { emit_alu_rr(0x29u, dst, src); }
void X64Assembler::sub(Reg64 dst, const MemOp& src) { emit_alu_rm(0x2Bu, dst, src); }
void X64Assembler::sub(const MemOp& dst, Reg64 src) { emit_alu_mr(0x29u, dst, src); }
void X64Assembler::sub(Reg64 dst, std::int32_t imm) { emit_alu_ri(5, dst, imm); }

void X64Assembler::and_(Reg64 dst, Reg64 src) { emit_alu_rr(0x21u, dst, src); }
void X64Assembler::and_(Reg64 dst, const MemOp& src) { emit_alu_rm(0x23u, dst, src); }
void X64Assembler::and_(Reg64 dst, std::int32_t imm) { emit_alu_ri(4, dst, imm); }

void X64Assembler::or_(Reg64 dst, Reg64 src) { emit_alu_rr(0x09u, dst, src); }
void X64Assembler::or_(Reg64 dst, const MemOp& src) { emit_alu_rm(0x0Bu, dst, src); }
void X64Assembler::or_(Reg64 dst, std::int32_t imm) { emit_alu_ri(1, dst, imm); }

void X64Assembler::xor_(Reg64 dst, Reg64 src) { emit_alu_rr(0x31u, dst, src); }
void X64Assembler::xor_(Reg64 dst, const MemOp& src) { emit_alu_rm(0x33u, dst, src); }
void X64Assembler::xor_(Reg64 dst, std::int32_t imm) { emit_alu_ri(6, dst, imm); }

void X64Assembler::cmp(Reg64 lhs, Reg64 rhs) { emit_alu_rr(0x39u, lhs, rhs); }
void X64Assembler::cmp(Reg64 lhs, const MemOp& rhs) { emit_alu_rm(0x3Bu, lhs, rhs); }
void X64Assembler::cmp(const MemOp& lhs, Reg64 rhs) { emit_alu_mr(0x39u, lhs, rhs); }
void X64Assembler::cmp(Reg64 lhs, std::int32_t imm) { emit_alu_ri(7, lhs, imm); }

void X64Assembler::cmp(const MemOp& lhs, std::int32_t imm) {
    emit_rex_mem(true, 0, lhs);
    if (imm >= -128 && imm <= 127) {
        emit8(0x83u);
        emit_modrm_mem(7, lhs);
        emit8(static_cast<std::uint8_t>(static_cast<std::int8_t>(imm)));
    } else {
        emit8(0x81u);
        emit_modrm_mem(7, lhs);
        emit32(static_cast<std::uint32_t>(imm));
    }
}

void X64Assembler::cmp32(const MemOp& lhs, std::int32_t imm) {
    emit_rex_mem(false, 0, lhs);
    if (imm >= -128 && imm <= 127) {
        emit8(0x83u);
        emit_modrm_mem(7, lhs);
        emit8(static_cast<std::uint8_t>(static_cast<std::int8_t>(imm)));
    } else {
        emit8(0x81u);
        emit_modrm_mem(7, lhs);
        emit32(static_cast<std::uint32_t>(imm));
    }
}

void X64Assembler::test(Reg64 lhs, Reg64 rhs) { emit_alu_rr(0x85u, lhs, rhs); }

void X64Assembler::test(Reg64 lhs, std::int32_t imm) {
    emit_rex_if_needed(true, 0, static_cast<std::uint8_t>(lhs));
    emit8(0xF7u);
    emit_modrm_reg(0, reg_id(lhs));
    emit32(static_cast<std::uint32_t>(imm));
}

void X64Assembler::neg(Reg64 reg) {
    emit_rex_if_needed(true, 0, static_cast<std::uint8_t>(reg));
    emit8(0xF7u);
    emit_modrm_reg(3, reg_id(reg));
}

void X64Assembler::not_(Reg64 reg) {
    emit_rex_if_needed(true, 0, static_cast<std::uint8_t>(reg));
    emit8(0xF7u);
    emit_modrm_reg(2, reg_id(reg));
}

void X64Assembler::inc(Reg64 reg) {
    emit_rex_if_needed(true, 0, static_cast<std::uint8_t>(reg));
    emit8(0xFFu);
    emit_modrm_reg(0, reg_id(reg));
}

void X64Assembler::dec(Reg64 reg) {
    emit_rex_if_needed(true, 0, static_cast<std::uint8_t>(reg));
    emit8(0xFFu);
    emit_modrm_reg(1, reg_id(reg));
}

void X64Assembler::xchg(Reg64 a, Reg64 b) {
    emit_rex_if_needed(true, static_cast<std::uint8_t>(a), static_cast<std::uint8_t>(b));
    emit8(0x87u);
    emit_modrm_reg(reg_id(a), reg_id(b));
}

// 32-bit ALU
void X64Assembler::add32(Reg64 dst, Reg64 src) { emit_alu_rr(0x01u, dst, src, false); }
void X64Assembler::add32(Reg64 dst, std::int32_t imm) { emit_alu_ri(0, dst, imm, false); }
void X64Assembler::sub32(Reg64 dst, Reg64 src) { emit_alu_rr(0x29u, dst, src, false); }
void X64Assembler::sub32(Reg64 dst, std::int32_t imm) { emit_alu_ri(5, dst, imm, false); }
void X64Assembler::and32(Reg64 dst, Reg64 src) { emit_alu_rr(0x21u, dst, src, false); }
void X64Assembler::or32(Reg64 dst, Reg64 src)  { emit_alu_rr(0x09u, dst, src, false); }
void X64Assembler::xor32(Reg64 dst, Reg64 src) { emit_alu_rr(0x31u, dst, src, false); }
void X64Assembler::cmp32(Reg64 lhs, Reg64 rhs) { emit_alu_rr(0x39u, lhs, rhs, false); }
void X64Assembler::cmp32(Reg64 lhs, std::int32_t imm) { emit_alu_ri(7, lhs, imm, false); }
void X64Assembler::test32(Reg64 lhs, Reg64 rhs) { emit_alu_rr(0x85u, lhs, rhs, false); }

// ============================================================================
// Shifts & Rotates
// ============================================================================

void X64Assembler::emit_shift_imm(std::uint8_t ext, Reg64 dst, std::uint8_t imm) {
    emit_rex_if_needed(true, 0, static_cast<std::uint8_t>(dst));
    if (imm == 1) {
        emit8(0xD1u);
        emit_modrm_reg(ext, reg_id(dst));
    } else {
        emit8(0xC1u);
        emit_modrm_reg(ext, reg_id(dst));
        emit8(imm);
    }
}

void X64Assembler::emit_shift_cl(std::uint8_t ext, Reg64 dst) {
    emit_rex_if_needed(true, 0, static_cast<std::uint8_t>(dst));
    emit8(0xD3u);
    emit_modrm_reg(ext, reg_id(dst));
}

void X64Assembler::shl(Reg64 dst, std::uint8_t imm) { emit_shift_imm(4, dst, imm); }
void X64Assembler::shr(Reg64 dst, std::uint8_t imm) { emit_shift_imm(5, dst, imm); }
void X64Assembler::sar(Reg64 dst, std::uint8_t imm) { emit_shift_imm(7, dst, imm); }
void X64Assembler::rol(Reg64 dst, std::uint8_t imm) { emit_shift_imm(0, dst, imm); }
void X64Assembler::ror(Reg64 dst, std::uint8_t imm) { emit_shift_imm(1, dst, imm); }
void X64Assembler::shl_cl(Reg64 dst) { emit_shift_cl(4, dst); }
void X64Assembler::shr_cl(Reg64 dst) { emit_shift_cl(5, dst); }
void X64Assembler::sar_cl(Reg64 dst) { emit_shift_cl(7, dst); }
void X64Assembler::rol_cl(Reg64 dst) { emit_shift_cl(0, dst); }
void X64Assembler::ror_cl(Reg64 dst) { emit_shift_cl(1, dst); }

// ============================================================================
// Multiply / Divide
// ============================================================================

void X64Assembler::mul(Reg64 src)    { emit_rex(true, false, false, reg_hi(src) != 0); emit8(0xF7u); emit_modrm_reg(4, reg_id(src)); }
void X64Assembler::imul(Reg64 src)   { emit_rex(true, false, false, reg_hi(src) != 0); emit8(0xF7u); emit_modrm_reg(5, reg_id(src)); }
void X64Assembler::div(Reg64 src)    { emit_rex(true, false, false, reg_hi(src) != 0); emit8(0xF7u); emit_modrm_reg(6, reg_id(src)); }
void X64Assembler::idiv(Reg64 src)   { emit_rex(true, false, false, reg_hi(src) != 0); emit8(0xF7u); emit_modrm_reg(7, reg_id(src)); }
void X64Assembler::mul32(Reg64 src)  { emit_rex_if_needed(false, 0, static_cast<std::uint8_t>(src)); emit8(0xF7u); emit_modrm_reg(4, reg_id(src)); }
void X64Assembler::imul32(Reg64 src) { emit_rex_if_needed(false, 0, static_cast<std::uint8_t>(src)); emit8(0xF7u); emit_modrm_reg(5, reg_id(src)); }
void X64Assembler::div32(Reg64 src)  { emit_rex_if_needed(false, 0, static_cast<std::uint8_t>(src)); emit8(0xF7u); emit_modrm_reg(6, reg_id(src)); }
void X64Assembler::idiv32(Reg64 src) { emit_rex_if_needed(false, 0, static_cast<std::uint8_t>(src)); emit8(0xF7u); emit_modrm_reg(7, reg_id(src)); }
void X64Assembler::cqo() { emit8(0x48u); emit8(0x99u); }
void X64Assembler::cdq() { emit8(0x99u); }

void X64Assembler::imul(Reg64 dst, Reg64 src) {
    emit_rex_if_needed(true, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu);
    emit8(0xAFu);
    emit_modrm_reg(reg_id(dst), reg_id(src));
}

void X64Assembler::imul(Reg64 dst, Reg64 src, std::int32_t imm) {
    emit_rex_if_needed(true, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    if (imm >= -128 && imm <= 127) {
        emit8(0x6Bu);
        emit_modrm_reg(reg_id(dst), reg_id(src));
        emit8(static_cast<std::uint8_t>(static_cast<std::int8_t>(imm)));
    } else {
        emit8(0x69u);
        emit_modrm_reg(reg_id(dst), reg_id(src));
        emit32(static_cast<std::uint32_t>(imm));
    }
}

// ============================================================================
// Conditional
// ============================================================================

void X64Assembler::cmovcc(Cond cc, Reg64 dst, Reg64 src) {
    emit_rex_if_needed(true, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu);
    emit8(static_cast<std::uint8_t>(0x40u + static_cast<std::uint8_t>(cc)));
    emit_modrm_reg(reg_id(dst), reg_id(src));
}

void X64Assembler::setcc(Cond cc, Reg64 dst) {
    const auto d = static_cast<std::uint8_t>(dst);
    if (d >= 4u) {
        emit_rex(false, false, false, reg_hi(dst) != 0);
    }
    emit8(0x0Fu);
    emit8(static_cast<std::uint8_t>(0x90u + static_cast<std::uint8_t>(cc)));
    emit_modrm_reg(0, reg_id(dst));
}

// ============================================================================
// Bit Manipulation & BMI1 / BMI2
// ============================================================================

void X64Assembler::bswap(Reg64 reg) {
    emit_rex(true, false, false, reg_hi(reg) != 0);
    emit8(0x0Fu);
    emit8(static_cast<std::uint8_t>(0xC8u + reg_id(reg)));
}

void X64Assembler::bswap32(Reg64 reg) {
    if (reg_hi(reg) != 0) {
        emit_rex(false, false, false, true);
    }
    emit8(0x0Fu);
    emit8(static_cast<std::uint8_t>(0xC8u + reg_id(reg)));
}

void X64Assembler::lzcnt(Reg64 dst, Reg64 src) {
    emit8(0xF3u);
    emit_rex_if_needed(true, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu);
    emit8(0xBDu);
    emit_modrm_reg(reg_id(dst), reg_id(src));
}

void X64Assembler::tzcnt(Reg64 dst, Reg64 src) {
    emit8(0xF3u);
    emit_rex_if_needed(true, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu);
    emit8(0xBCu);
    emit_modrm_reg(reg_id(dst), reg_id(src));
}

void X64Assembler::popcnt(Reg64 dst, Reg64 src) {
    emit8(0xF3u);
    emit_rex_if_needed(true, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu);
    emit8(0xB8u);
    emit_modrm_reg(reg_id(dst), reg_id(src));
}

void X64Assembler::andn(Reg64 dst, Reg64 src1, Reg64 src2) {
    emit_vex3(static_cast<std::uint8_t>(dst), 0, static_cast<std::uint8_t>(src2),
              2, true, static_cast<std::uint8_t>(src1), false, 0);
    emit8(0xF2u);
    emit_modrm_reg(reg_id(dst), reg_id(src2));
}

void X64Assembler::bextr(Reg64 dst, Reg64 src, Reg64 ctrl) {
    emit_vex3(static_cast<std::uint8_t>(dst), 0, static_cast<std::uint8_t>(src),
              2, true, static_cast<std::uint8_t>(ctrl), false, 0);
    emit8(0xF7u);
    emit_modrm_reg(reg_id(dst), reg_id(src));
}

void X64Assembler::blsi(Reg64 dst, Reg64 src) {
    emit_vex3(0, 0, static_cast<std::uint8_t>(src),
              2, true, static_cast<std::uint8_t>(dst), false, 0);
    emit8(0xF3u);
    emit_modrm_reg(3, reg_id(src));
}

void X64Assembler::blsr(Reg64 dst, Reg64 src) {
    emit_vex3(0, 0, static_cast<std::uint8_t>(src),
              2, true, static_cast<std::uint8_t>(dst), false, 0);
    emit8(0xF3u);
    emit_modrm_reg(1, reg_id(src));
}

void X64Assembler::bzhi(Reg64 dst, Reg64 src, Reg64 idx) {
    emit_vex3(static_cast<std::uint8_t>(dst), 0, static_cast<std::uint8_t>(src),
              2, true, static_cast<std::uint8_t>(idx), false, 0);
    emit8(0xF5u);
    emit_modrm_reg(reg_id(dst), reg_id(src));
}

void X64Assembler::pext(Reg64 dst, Reg64 src, Reg64 mask) {
    emit_vex3(static_cast<std::uint8_t>(dst), 0, static_cast<std::uint8_t>(mask),
              2, true, static_cast<std::uint8_t>(src), false, 2); // F3
    emit8(0xF5u);
    emit_modrm_reg(reg_id(dst), reg_id(mask));
}

void X64Assembler::pdep(Reg64 dst, Reg64 src, Reg64 mask) {
    emit_vex3(static_cast<std::uint8_t>(dst), 0, static_cast<std::uint8_t>(mask),
              2, true, static_cast<std::uint8_t>(src), false, 3); // F2
    emit8(0xF5u);
    emit_modrm_reg(reg_id(dst), reg_id(mask));
}

void X64Assembler::sarx(Reg64 dst, Reg64 src, Reg64 shift) {
    emit_vex3(static_cast<std::uint8_t>(dst), 0, static_cast<std::uint8_t>(src),
              2, true, static_cast<std::uint8_t>(shift), false, 2); // F3
    emit8(0xF7u);
    emit_modrm_reg(reg_id(dst), reg_id(src));
}

void X64Assembler::shlx(Reg64 dst, Reg64 src, Reg64 shift) {
    emit_vex3(static_cast<std::uint8_t>(dst), 0, static_cast<std::uint8_t>(src),
              2, true, static_cast<std::uint8_t>(shift), false, 1); // 66
    emit8(0xF7u);
    emit_modrm_reg(reg_id(dst), reg_id(src));
}

void X64Assembler::shrx(Reg64 dst, Reg64 src, Reg64 shift) {
    emit_vex3(static_cast<std::uint8_t>(dst), 0, static_cast<std::uint8_t>(src),
              2, true, static_cast<std::uint8_t>(shift), false, 3); // F2
    emit8(0xF7u);
    emit_modrm_reg(reg_id(dst), reg_id(src));
}

void X64Assembler::rorx(Reg64 dst, Reg64 src, std::uint8_t imm) {
    emit_vex3(static_cast<std::uint8_t>(dst), 0, static_cast<std::uint8_t>(src),
              3, true, 0, false, 3); // 0F3A, F2
    emit8(0xF0u);
    emit_modrm_reg(reg_id(dst), reg_id(src));
    emit8(imm);
}

// ============================================================================
// Atomics & Barriers
// ============================================================================

void X64Assembler::lock_xadd(const MemOp& dst, Reg64 src) {
    emit8(0xF0u);
    emit_rex_mem(true, static_cast<std::uint8_t>(src), dst);
    emit8(0x0Fu);
    emit8(0xC1u);
    emit_modrm_mem(reg_id(src), dst);
}

void X64Assembler::lock_xchg(const MemOp& dst, Reg64 src) {
    emit8(0xF0u);
    emit_rex_mem(true, static_cast<std::uint8_t>(src), dst);
    emit8(0x87u);
    emit_modrm_mem(reg_id(src), dst);
}

void X64Assembler::lock_cmpxchg(const MemOp& dst, Reg64 src) {
    emit8(0xF0u);
    emit_rex_mem(true, static_cast<std::uint8_t>(src), dst);
    emit8(0x0Fu);
    emit8(0xB1u);
    emit_modrm_mem(reg_id(src), dst);
}

void X64Assembler::lock_cmpxchg16b(const MemOp& dst) {
    emit8(0xF0u);
    emit_rex_mem(true, 1, dst);
    emit8(0x0Fu);
    emit8(0xC7u);
    emit_modrm_mem(1, dst);
}

void X64Assembler::mfence() {
    emit8(0x0Fu);
    emit8(0xAEu);
    emit8(0xF0u);
}

// ============================================================================
// Flags
// ============================================================================

void X64Assembler::cmc()  { emit8(0xF5u); }
void X64Assembler::clc()  { emit8(0xF8u); }
void X64Assembler::stc()  { emit8(0xF9u); }
void X64Assembler::lahf() { emit8(0x9Fu); }
void X64Assembler::sahf() { emit8(0x9Eu); }

// ============================================================================
// Control Flow
// ============================================================================

void X64Assembler::jmp(Label& target) {
    emit8(0xE9u);
    if (target.bound) {
        const auto rel = static_cast<std::int64_t>(target.bound_offset) -
                         static_cast<std::int64_t>(buf_.size() + 4);
        emit32(static_cast<std::uint32_t>(static_cast<std::int32_t>(rel)));
    } else {
        target.fixups.push_back(buf_.size());
        emit32(0);
    }
}

void X64Assembler::jmp(Reg64 target) {
    if (reg_hi(target) != 0) {
        emit_rex(false, false, false, true);
    }
    emit8(0xFFu);
    emit_modrm_reg(4, reg_id(target));
}

void X64Assembler::jmp(const MemOp& target) {
    emit_rex_mem(false, 4, target);
    emit8(0xFFu);
    emit_modrm_mem(4, target);
}

void X64Assembler::jmp_rel32(std::int32_t rel) {
    emit8(0xE9u);
    emit32(static_cast<std::uint32_t>(rel));
}

void X64Assembler::jcc(Cond cc, Label& target) {
    emit8(0x0Fu);
    emit8(static_cast<std::uint8_t>(0x80u + static_cast<std::uint8_t>(cc)));
    if (target.bound) {
        const auto rel = static_cast<std::int64_t>(target.bound_offset) -
                         static_cast<std::int64_t>(buf_.size() + 4);
        emit32(static_cast<std::uint32_t>(static_cast<std::int32_t>(rel)));
    } else {
        target.fixups.push_back(buf_.size());
        emit32(0);
    }
}

void X64Assembler::call(Label& target) {
    emit8(0xE8u);
    if (target.bound) {
        const auto rel = static_cast<std::int64_t>(target.bound_offset) -
                         static_cast<std::int64_t>(buf_.size() + 4);
        emit32(static_cast<std::uint32_t>(static_cast<std::int32_t>(rel)));
    } else {
        target.fixups.push_back(buf_.size());
        emit32(0);
    }
}

void X64Assembler::call(Reg64 target) {
    if (reg_hi(target) != 0) {
        emit_rex(false, false, false, true);
    }
    emit8(0xFFu);
    emit_modrm_reg(2, reg_id(target));
}

void X64Assembler::call(const MemOp& target) {
    emit_rex_mem(false, 2, target);
    emit8(0xFFu);
    emit_modrm_mem(2, target);
}

void X64Assembler::ret()  { emit8(0xC3u); }
void X64Assembler::nop()  { emit8(0x90u); }
void X64Assembler::ud2()  { emit8(0x0Fu); emit8(0x0Bu); }
void X64Assembler::int3() { emit8(0xCCu); }

// ============================================================================
// SSE2 / SSSE3 / SSE4.1 / SSE4.2
// ============================================================================

void X64Assembler::emit_sse_66_0f(std::uint8_t op, XmmReg dst, XmmReg src) {
    emit8(0x66u);
    emit_rex_if_needed(false, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu);
    emit8(op);
    emit_modrm_reg(xmm_id(dst), xmm_id(src));
}

void X64Assembler::emit_sse_66_0f38(std::uint8_t op, XmmReg dst, XmmReg src) {
    emit8(0x66u);
    emit_rex_if_needed(false, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu);
    emit8(0x38u);
    emit8(op);
    emit_modrm_reg(xmm_id(dst), xmm_id(src));
}

void X64Assembler::emit_sse_0f(std::uint8_t op, XmmReg dst, XmmReg src) {
    emit_rex_if_needed(false, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu);
    emit8(op);
    emit_modrm_reg(xmm_id(dst), xmm_id(src));
}

void X64Assembler::emit_sse_0f38(std::uint8_t op, XmmReg dst, XmmReg src) {
    emit_rex_if_needed(false, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu);
    emit8(0x38u);
    emit8(op);
    emit_modrm_reg(xmm_id(dst), xmm_id(src));
}

void X64Assembler::movdqa(XmmReg dst, XmmReg src) { emit_sse_66_0f(0x6Fu, dst, src); }
void X64Assembler::movdqa(XmmReg dst, const MemOp& src) {
    emit8(0x66u);
    emit_rex_mem(false, static_cast<std::uint8_t>(dst), src);
    emit8(0x0Fu);
    emit8(0x6Fu);
    emit_modrm_mem(xmm_id(dst), src);
}
void X64Assembler::movdqa(const MemOp& dst, XmmReg src) {
    emit8(0x66u);
    emit_rex_mem(false, static_cast<std::uint8_t>(src), dst);
    emit8(0x0Fu);
    emit8(0x7Fu);
    emit_modrm_mem(xmm_id(src), dst);
}

void X64Assembler::movdqu(XmmReg dst, XmmReg src) {
    emit8(0xF3u);
    emit_rex_if_needed(false, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu);
    emit8(0x6Fu);
    emit_modrm_reg(xmm_id(dst), xmm_id(src));
}
void X64Assembler::movdqu(XmmReg dst, const MemOp& src) {
    emit8(0xF3u);
    emit_rex_mem(false, static_cast<std::uint8_t>(dst), src);
    emit8(0x0Fu);
    emit8(0x6Fu);
    emit_modrm_mem(xmm_id(dst), src);
}
void X64Assembler::movdqu(const MemOp& dst, XmmReg src) {
    emit8(0xF3u);
    emit_rex_mem(false, static_cast<std::uint8_t>(src), dst);
    emit8(0x0Fu);
    emit8(0x7Fu);
    emit_modrm_mem(xmm_id(src), dst);
}

void X64Assembler::movaps(XmmReg dst, XmmReg src) { emit_sse_0f(0x28u, dst, src); }
void X64Assembler::movups(XmmReg dst, const MemOp& src) {
    emit_rex_mem(false, static_cast<std::uint8_t>(dst), src);
    emit8(0x0Fu);
    emit8(0x10u);
    emit_modrm_mem(xmm_id(dst), src);
}
void X64Assembler::movups(const MemOp& dst, XmmReg src) {
    emit_rex_mem(false, static_cast<std::uint8_t>(src), dst);
    emit8(0x0Fu);
    emit8(0x11u);
    emit_modrm_mem(xmm_id(src), dst);
}

void X64Assembler::movd_to_xmm(XmmReg dst, Reg64 src) {
    emit8(0x66u);
    emit_rex_if_needed(false, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu);
    emit8(0x6Eu);
    emit_modrm_reg(xmm_id(dst), reg_id(src));
}
void X64Assembler::movd_from_xmm(Reg64 dst, XmmReg src) {
    emit8(0x66u);
    emit_rex_if_needed(false, static_cast<std::uint8_t>(src), static_cast<std::uint8_t>(dst));
    emit8(0x0Fu);
    emit8(0x7Eu);
    emit_modrm_reg(xmm_id(src), reg_id(dst));
}
void X64Assembler::movq_to_xmm(XmmReg dst, Reg64 src) {
    emit8(0x66u);
    emit_rex(true, xmm_hi(dst) != 0, false, reg_hi(src) != 0);
    emit8(0x0Fu);
    emit8(0x6Eu);
    emit_modrm_reg(xmm_id(dst), reg_id(src));
}
void X64Assembler::movq_from_xmm(Reg64 dst, XmmReg src) {
    emit8(0x66u);
    emit_rex(true, xmm_hi(src) != 0, false, reg_hi(dst) != 0);
    emit8(0x0Fu);
    emit8(0x7Eu);
    emit_modrm_reg(xmm_id(src), reg_id(dst));
}

void X64Assembler::pxor(XmmReg dst, XmmReg src)   { emit_sse_66_0f(0xEFu, dst, src); }
void X64Assembler::por(XmmReg dst, XmmReg src)    { emit_sse_66_0f(0xEBu, dst, src); }
void X64Assembler::pand(XmmReg dst, XmmReg src)   { emit_sse_66_0f(0xDBu, dst, src); }
void X64Assembler::pandn(XmmReg dst, XmmReg src)  { emit_sse_66_0f(0xDFu, dst, src); }
void X64Assembler::paddd(XmmReg dst, XmmReg src)  { emit_sse_66_0f(0xFEu, dst, src); }
void X64Assembler::paddq(XmmReg dst, XmmReg src)  { emit_sse_66_0f(0xD4u, dst, src); }
void X64Assembler::psubd(XmmReg dst, XmmReg src)  { emit_sse_66_0f(0xFAu, dst, src); }
void X64Assembler::psubq(XmmReg dst, XmmReg src)  { emit_sse_66_0f(0xFBu, dst, src); }
void X64Assembler::addps(XmmReg dst, XmmReg src)  { emit_sse_0f(0x58u, dst, src); }
void X64Assembler::addpd(XmmReg dst, XmmReg src)  { emit_sse_66_0f(0x58u, dst, src); }
void X64Assembler::subps(XmmReg dst, XmmReg src)  { emit_sse_0f(0x5Cu, dst, src); }
void X64Assembler::subpd(XmmReg dst, XmmReg src)  { emit_sse_66_0f(0x5Cu, dst, src); }
void X64Assembler::mulps(XmmReg dst, XmmReg src)  { emit_sse_0f(0x59u, dst, src); }
void X64Assembler::mulpd(XmmReg dst, XmmReg src)  { emit_sse_66_0f(0x59u, dst, src); }
void X64Assembler::divps(XmmReg dst, XmmReg src)  { emit_sse_0f(0x5Eu, dst, src); }
void X64Assembler::divpd(XmmReg dst, XmmReg src)  { emit_sse_66_0f(0x5Eu, dst, src); }
void X64Assembler::pshufb(XmmReg dst, XmmReg src) { emit_sse_66_0f38(0x00u, dst, src); }
void X64Assembler::pblendvb(XmmReg dst, XmmReg src) { emit_sse_66_0f38(0x10u, dst, src); }
void X64Assembler::pmulld(XmmReg dst, XmmReg src) { emit_sse_66_0f38(0x40u, dst, src); }
void X64Assembler::pcmpgtd(XmmReg dst, XmmReg src){ emit_sse_66_0f(0x66u, dst, src); }
void X64Assembler::pcmpeqd(XmmReg dst, XmmReg src){ emit_sse_66_0f(0x76u, dst, src); }

void X64Assembler::palignr(XmmReg dst, XmmReg src, std::uint8_t imm) {
    emit8(0x66u);
    emit_rex_if_needed(false, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu); emit8(0x3Au); emit8(0x0Fu);
    emit_modrm_reg(xmm_id(dst), xmm_id(src));
    emit8(imm);
}

void X64Assembler::pinsrd(XmmReg dst, Reg64 src, std::uint8_t imm) {
    emit8(0x66u);
    emit_rex_if_needed(false, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu); emit8(0x3Au); emit8(0x22u);
    emit_modrm_reg(xmm_id(dst), reg_id(src));
    emit8(imm);
}

void X64Assembler::pinsrq(XmmReg dst, Reg64 src, std::uint8_t imm) {
    emit8(0x66u);
    emit_rex(true, xmm_hi(dst) != 0, false, reg_hi(src) != 0);
    emit8(0x0Fu); emit8(0x3Au); emit8(0x22u);
    emit_modrm_reg(xmm_id(dst), reg_id(src));
    emit8(imm);
}

void X64Assembler::pextrd(Reg64 dst, XmmReg src, std::uint8_t imm) {
    emit8(0x66u);
    emit_rex_if_needed(false, static_cast<std::uint8_t>(src), static_cast<std::uint8_t>(dst));
    emit8(0x0Fu); emit8(0x3Au); emit8(0x16u);
    emit_modrm_reg(xmm_id(src), reg_id(dst));
    emit8(imm);
}

void X64Assembler::pextrq(Reg64 dst, XmmReg src, std::uint8_t imm) {
    emit8(0x66u);
    emit_rex(true, xmm_hi(src) != 0, false, reg_hi(dst) != 0);
    emit8(0x0Fu); emit8(0x3Au); emit8(0x16u);
    emit_modrm_reg(xmm_id(src), reg_id(dst));
    emit8(imm);
}

// ============================================================================
// AVX2 / FMA3 / F16C
// ============================================================================

void X64Assembler::emit_vex_rrr(std::uint8_t map, bool w, bool l, std::uint8_t pp, std::uint8_t op,
                                XmmReg dst, XmmReg src1, XmmReg src2) {
    emit_vex3(static_cast<std::uint8_t>(dst), 0, static_cast<std::uint8_t>(src2),
              map, w, static_cast<std::uint8_t>(src1), l, pp);
    emit8(op);
    emit_modrm_reg(xmm_id(dst), xmm_id(src2));
}

void X64Assembler::vzeroupper() {
    emit8(0xC5u);
    emit8(0xF8u);
    emit8(0x77u);
}

void X64Assembler::vmovdqu_load(XmmReg dst, const MemOp& src, bool ymm) {
    const std::uint8_t x = (src.index != Reg64::None) ? static_cast<std::uint8_t>(src.index) : 0;
    const std::uint8_t b = (!src.rip_relative && src.base != Reg64::None) ? static_cast<std::uint8_t>(src.base) : 0;
    emit_vex3(static_cast<std::uint8_t>(dst), x, b, 1, false, 0, ymm, 2); // 0F, F3
    emit8(0x6Fu);
    emit_modrm_mem(xmm_id(dst), src);
}

void X64Assembler::vmovdqu_store(const MemOp& dst, XmmReg src, bool ymm) {
    const std::uint8_t x = (dst.index != Reg64::None) ? static_cast<std::uint8_t>(dst.index) : 0;
    const std::uint8_t b = (!dst.rip_relative && dst.base != Reg64::None) ? static_cast<std::uint8_t>(dst.base) : 0;
    emit_vex3(static_cast<std::uint8_t>(src), x, b, 1, false, 0, ymm, 2); // 0F, F3
    emit8(0x7Fu);
    emit_modrm_mem(xmm_id(src), dst);
}

void X64Assembler::vpaddd(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm) {
    emit_vex_rrr(1, false, ymm, 1, 0xFEu, dst, src1, src2);
}
void X64Assembler::vpaddq(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm) {
    emit_vex_rrr(1, false, ymm, 1, 0xD4u, dst, src1, src2);
}
void X64Assembler::vpxor(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm) {
    emit_vex_rrr(1, false, ymm, 1, 0xEFu, dst, src1, src2);
}
void X64Assembler::vaddps(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm) {
    emit_vex_rrr(1, false, ymm, 0, 0x58u, dst, src1, src2);
}
void X64Assembler::vaddpd(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm) {
    emit_vex_rrr(1, false, ymm, 1, 0x58u, dst, src1, src2);
}
void X64Assembler::vmulps(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm) {
    emit_vex_rrr(1, false, ymm, 0, 0x59u, dst, src1, src2);
}
void X64Assembler::vfmadd213ps(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm) {
    emit_vex_rrr(2, false, ymm, 1, 0xA8u, dst, src1, src2);
}
void X64Assembler::vfmadd213pd(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm) {
    emit_vex_rrr(2, true, ymm, 1, 0xA8u, dst, src1, src2);
}
void X64Assembler::vfmadd231ps(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm) {
    emit_vex_rrr(2, false, ymm, 1, 0xB8u, dst, src1, src2);
}
void X64Assembler::vfmadd231pd(XmmReg dst, XmmReg src1, XmmReg src2, bool ymm) {
    emit_vex_rrr(2, true, ymm, 1, 0xB8u, dst, src1, src2);
}
void X64Assembler::vcvtph2ps(XmmReg dst, XmmReg src, bool ymm) {
    emit_vex3(static_cast<std::uint8_t>(dst), 0, static_cast<std::uint8_t>(src), 2, false, 0, ymm, 1);
    emit8(0x13u);
    emit_modrm_reg(xmm_id(dst), xmm_id(src));
}
void X64Assembler::vcvtps2ph(XmmReg dst, XmmReg src, std::uint8_t imm, bool ymm) {
    emit_vex3(static_cast<std::uint8_t>(src), 0, static_cast<std::uint8_t>(dst), 3, false, 0, ymm, 1);
    emit8(0x1Du);
    emit_modrm_reg(xmm_id(src), xmm_id(dst));
    emit8(imm);
}

// ============================================================================
// AES-NI / PCLMULQDQ / SHA-NI
// ============================================================================

void X64Assembler::aesenc(XmmReg dst, XmmReg src)     { emit_sse_66_0f38(0xDCu, dst, src); }
void X64Assembler::aesenclast(XmmReg dst, XmmReg src) { emit_sse_66_0f38(0xDDu, dst, src); }
void X64Assembler::aesdec(XmmReg dst, XmmReg src)     { emit_sse_66_0f38(0xDEu, dst, src); }
void X64Assembler::aesdeclast(XmmReg dst, XmmReg src) { emit_sse_66_0f38(0xDFu, dst, src); }
void X64Assembler::aesimc(XmmReg dst, XmmReg src)     { emit_sse_66_0f38(0xDBu, dst, src); }

void X64Assembler::aeskeygenassist(XmmReg dst, XmmReg src, std::uint8_t imm) {
    emit8(0x66u);
    emit_rex_if_needed(false, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu); emit8(0x3Au); emit8(0xDFu);
    emit_modrm_reg(xmm_id(dst), xmm_id(src));
    emit8(imm);
}

void X64Assembler::pclmulqdq(XmmReg dst, XmmReg src, std::uint8_t imm) {
    emit8(0x66u);
    emit_rex_if_needed(false, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu); emit8(0x3Au); emit8(0x44u);
    emit_modrm_reg(xmm_id(dst), xmm_id(src));
    emit8(imm);
}

void X64Assembler::sha1rnds4(XmmReg dst, XmmReg src, std::uint8_t imm) {
    emit_rex_if_needed(false, static_cast<std::uint8_t>(dst), static_cast<std::uint8_t>(src));
    emit8(0x0Fu); emit8(0x3Au); emit8(0xCCu);
    emit_modrm_reg(xmm_id(dst), xmm_id(src));
    emit8(imm);
}

void X64Assembler::sha1nexte(XmmReg dst, XmmReg src)   { emit_sse_0f38(0xC8u, dst, src); }
void X64Assembler::sha1msg1(XmmReg dst, XmmReg src)    { emit_sse_0f38(0xC9u, dst, src); }
void X64Assembler::sha1msg2(XmmReg dst, XmmReg src)    { emit_sse_0f38(0xCAu, dst, src); }
void X64Assembler::sha256rnds2(XmmReg dst, XmmReg src) { emit_sse_0f38(0xCBu, dst, src); }
void X64Assembler::sha256msg1(XmmReg dst, XmmReg src)  { emit_sse_0f38(0xCCu, dst, src); }
void X64Assembler::sha256msg2(XmmReg dst, XmmReg src)  { emit_sse_0f38(0xCDu, dst, src); }

} // namespace winxnu::jit
