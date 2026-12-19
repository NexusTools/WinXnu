// SPDX-License-Identifier: GPL-3.0-or-later
#include "jit/pac_emu.h"

#include <array>
#include <bit>

namespace winxnu::jit {
namespace {

constexpr void sip_round(std::uint64_t& v0,
                         std::uint64_t& v1,
                         std::uint64_t& v2,
                         std::uint64_t& v3) noexcept {
    v0 += v1;
    v1 = std::rotl(v1, 13);
    v1 ^= v0;
    v0 = std::rotl(v0, 32);

    v2 += v3;
    v3 = std::rotl(v3, 16);
    v3 ^= v2;

    v0 += v3;
    v3 = std::rotl(v3, 21);
    v3 ^= v0;

    v2 += v1;
    v1 = std::rotl(v1, 17);
    v1 ^= v2;
    v2 = std::rotl(v2, 32);
}

// QARMA-64 s0 S-box (also used in QARMA3-64).
constexpr std::array<std::uint8_t, 16> kSbox = {
    0, 14, 2, 10, 9, 15, 8, 11, 6, 4, 3, 7, 13, 12, 1, 5
};
constexpr std::array<std::uint8_t, 16> kSboxInv = {
    0, 14, 2, 10, 9, 15, 8, 11, 6, 4, 3, 7, 13, 12, 1, 5
};

// QARMA cell permutation (ShuffleCells) and its inverse.
constexpr std::array<std::uint8_t, 16> kTau = {
    0, 11, 6, 13, 10, 1, 12, 7, 5, 14, 3, 8, 15, 4, 9, 2
};
constexpr std::array<std::uint8_t, 16> kTauInv = {
    0, 5, 15, 10, 13, 8, 2, 7, 11, 14, 4, 1, 6, 3, 9, 12
};

// QARMA tweak cell permutation omega.
constexpr std::array<std::uint8_t, 16> kH = {
    6, 5, 14, 15, 0, 1, 2, 3, 7, 12, 13, 4, 8, 9, 10, 11
};

// Round constants (first 4 non-zero pi digits blocks from QARMA spec).
constexpr std::array<std::uint64_t, 5> kRoundConst = {
    0x0000'0000'0000'0000ULL,
    0x1319'8A2E'0370'7344ULL,
    0xA409'3822'299F'31D0ULL,
    0x082E'FA98'EC4E'6C89ULL,
    0x4528'21E6'38D0'1377ULL,
};
constexpr std::uint64_t kAlpha = 0xC0AC'29B7'C97C'50DDULL;

[[nodiscard]] constexpr std::uint64_t sub_cells(std::uint64_t s,
                                                  const std::array<std::uint8_t, 16>& box) noexcept {
    std::uint64_t out = 0;
    for (int i = 0; i < 16; ++i) {
        const auto nib = static_cast<std::size_t>((s >> (i * 4)) & 0xFU);
        out |= static_cast<std::uint64_t>(box[nib]) << (i * 4);
    }
    return out;
}

[[nodiscard]] constexpr std::uint64_t shuffle_cells(std::uint64_t s,
                                                      const std::array<std::uint8_t, 16>& perm) noexcept {
    std::uint64_t out = 0;
    for (int i = 0; i < 16; ++i) {
        const std::uint64_t cell = (s >> ((15 - perm[static_cast<std::size_t>(i)]) * 4)) & 0xFULL;
        out |= cell << ((15 - i) * 4);
    }
    return out;
}

[[nodiscard]] constexpr std::uint8_t lfsr_cell(std::uint8_t c) noexcept {
    const std::uint8_t msb = static_cast<std::uint8_t>(((c >> 0) ^ (c >> 1)) & 1U);
    return static_cast<std::uint8_t>((c >> 1) | (msb << 3));
}

[[nodiscard]] constexpr std::uint64_t tweak_update(std::uint64_t t) noexcept {
    std::uint64_t p = shuffle_cells(t, kH);
    // Apply LFSR to cells 0, 1, 3, 4, 8, 11, 13.
    constexpr std::array<int, 7> kLfsrCells = {0, 1, 3, 4, 8, 11, 13};
    for (const int idx : kLfsrCells) {
        const int shift = (15 - idx) * 4;
        const auto c = static_cast<std::uint8_t>((p >> shift) & 0xFU);
        p = (p & ~(0xFULL << shift)) | (static_cast<std::uint64_t>(lfsr_cell(c)) << shift);
    }
    return p;
}

[[nodiscard]] constexpr std::uint64_t mix_columns(std::uint64_t s) noexcept {
    // QARMA M_{4,2} matrix: circ(0, 1, 2, 1) on 4-bit cells.
    std::uint64_t out = 0;
    for (int col = 0; col < 4; ++col) {
        std::uint8_t c[4]{};
        for (int row = 0; row < 4; ++row) {
            c[row] = static_cast<std::uint8_t>((s >> ((15 - (row * 4 + col)) * 4)) & 0xFU);
        }
        auto rot4 = [](std::uint8_t v, int r) constexpr noexcept -> std::uint8_t {
            return static_cast<std::uint8_t>(((v << r) | (v >> (4 - r))) & 0xFU);
        };
        const std::uint8_t r0 = static_cast<std::uint8_t>(rot4(c[1], 1) ^ rot4(c[2], 2) ^ rot4(c[3], 1));
        const std::uint8_t r1 = static_cast<std::uint8_t>(rot4(c[0], 1) ^ rot4(c[2], 1) ^ rot4(c[3], 2));
        const std::uint8_t r2 = static_cast<std::uint8_t>(rot4(c[0], 2) ^ rot4(c[1], 1) ^ rot4(c[3], 1));
        const std::uint8_t r3 = static_cast<std::uint8_t>(rot4(c[0], 1) ^ rot4(c[1], 2) ^ rot4(c[2], 1));
        out |= static_cast<std::uint64_t>(r0) << ((15 - (0 * 4 + col)) * 4);
        out |= static_cast<std::uint64_t>(r1) << ((15 - (1 * 4 + col)) * 4);
        out |= static_cast<std::uint64_t>(r2) << ((15 - (2 * 4 + col)) * 4);
        out |= static_cast<std::uint64_t>(r3) << ((15 - (3 * 4 + col)) * 4);
    }
    return out;
}

[[nodiscard]] std::uint64_t compute_pac_tag(std::uint64_t ptr,
                                                        std::uint64_t modifier,
                                                        const std::uint64_t key[2],
                                                        bool is_data) noexcept {
    // Canonical 48-bit VA: sign-extend bit 55 into upper bits before MACing.
    const std::uint64_t canonical = strip_pac_ptr(ptr);
    const std::uint64_t domain_key_lo = key[0] ^ (is_data ? 0xD0A1'D0A1'D0A1'D0A1ULL : 0x1A00'1A00'1A00'1A00ULL);
    return qarma3_64_encrypt(canonical, modifier, domain_key_lo, key[1]);
}

constexpr std::uint64_t kPacMask = 0xFF7F'0000'0000'0000ULL; // bits [63:56] and [54:48]

} // namespace

std::uint64_t siphash_2_4_16b(std::uint64_t key_lo,
                              std::uint64_t key_hi,
                              std::uint64_t x,
                              std::uint64_t y) noexcept {
    std::uint64_t v0 = key_lo ^ 0x736f6d6570736575ULL;
    std::uint64_t v1 = key_hi ^ 0x646f72616e646f6dULL;
    std::uint64_t v2 = key_lo ^ 0x6c7967656e657261ULL;
    std::uint64_t v3 = key_hi ^ 0x7465646279746573ULL;

    // Message word 0: x
    v3 ^= x;
    sip_round(v0, v1, v2, v3);
    sip_round(v0, v1, v2, v3);
    v0 ^= x;

    // Message word 1: y
    v3 ^= y;
    sip_round(v0, v1, v2, v3);
    sip_round(v0, v1, v2, v3);
    v0 ^= y;

    // Final length byte: 16 bytes (0x10) in MSB
    const std::uint64_t b = 16ULL << 56;
    v3 ^= b;
    sip_round(v0, v1, v2, v3);
    sip_round(v0, v1, v2, v3);
    v0 ^= b;

    // Finalization (4 rounds)
    v2 ^= 0xFFULL;
    sip_round(v0, v1, v2, v3);
    sip_round(v0, v1, v2, v3);
    sip_round(v0, v1, v2, v3);
    sip_round(v0, v1, v2, v3);

    return v0 ^ v1 ^ v2 ^ v3;
}

std::uint64_t pacga_siphash(std::uint64_t key_lo,
                            std::uint64_t key_hi,
                            std::uint64_t x,
                            std::uint64_t y) noexcept {
    return siphash_2_4_16b(key_lo, key_hi, x, y) & 0xFFFF'FFFF'0000'0000ULL;
}

std::uint64_t qarma3_64_encrypt(std::uint64_t plaintext,
                                std::uint64_t tweak,
                                std::uint64_t key_lo,
                                std::uint64_t key_hi) noexcept {
    const std::uint64_t w0 = key_lo;
    const std::uint64_t w1 = std::rotr(w0, 1) ^ (w0 >> 63);
    const std::uint64_t k0 = key_hi;
    const std::uint64_t k1 = k0 ^ kAlpha;

    std::uint64_t state = plaintext ^ w0;
    std::uint64_t tk = tweak;

    // 3 forward rounds
    for (std::size_t r = 0; r < 3; ++r) {
        state ^= k0 ^ tk ^ kRoundConst[r];
        if (r != 0) {
            state = shuffle_cells(state, kTau);
            state = mix_columns(state);
        }
        state = sub_cells(state, kSbox);
        tk = tweak_update(tk);
    }

    // Central reflector
    state ^= w1 ^ tk;
    state = shuffle_cells(state, kTau);
    state = mix_columns(state);
    state = shuffle_cells(state, kTauInv);
    state ^= w0 ^ tk;

    // 3 backward rounds
    for (std::size_t r = 3; r > 0; --r) {
        state = sub_cells(state, kSboxInv);
        if (r != 1) {
            state = mix_columns(state);
            state = shuffle_cells(state, kTauInv);
        }
        state ^= k1 ^ tk ^ kRoundConst[r - 1];
    }

    return state ^ w1;
}

std::uint64_t pac_sign(std::uint64_t ptr,
                       std::uint64_t modifier,
                       const std::uint64_t key[2],
                       bool is_data,
                       bool strict) noexcept {
    if (!strict) {
        return ptr;
    }
    const std::uint64_t tag = compute_pac_tag(ptr, modifier, key, is_data);
    const std::uint64_t stripped = strip_pac_ptr(ptr);
    return (stripped & ~kPacMask) | (tag & kPacMask);
}

std::uint64_t pac_auth(std::uint64_t ptr,
                       std::uint64_t modifier,
                       const std::uint64_t key[2],
                       bool is_data,
                       bool strict) noexcept {
    const std::uint64_t stripped = strip_pac_ptr(ptr);
    if (!strict) {
        return stripped;
    }
    const std::uint64_t expected_tag = compute_pac_tag(stripped, modifier, key, is_data);
    if (((ptr ^ expected_tag) & kPacMask) == 0) {
        return stripped;
    }
    // ARMv8.3 poisoned pointer: flip error bits in [54:53] (01 for inst, 10 for data).
    const std::uint64_t err_code = is_data ? (0b10ULL << 53) : (0b01ULL << 53);
    return stripped ^ err_code;
}

} // namespace winxnu::jit
