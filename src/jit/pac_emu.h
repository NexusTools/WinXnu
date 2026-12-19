// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace winxnu::jit {

// Strips ARMv8.3 Pointer Authentication Code bits (48-bit VA space).
// Bit 55 selects user (0 -> zero-extend) vs kernel (1 -> sign-extend).
[[nodiscard]] constexpr std::uint64_t strip_pac_ptr(std::uint64_t ptr) noexcept {
    constexpr std::uint64_t kVaMask48 = 0x0000'FFFF'FFFF'FFFFULL;
    return (ptr & (1ULL << 55)) != 0 ? (ptr | ~kVaMask48) : (ptr & kVaMask48);
}

// Exact SipHash-2-4 over two 64-bit inputs (x, y) with 128-bit key (key_lo, key_hi).
// Used by ARMv8.3 PACGA (top 32 bits placed in bits [63:32], low 32 bits zeroed by caller).
[[nodiscard]] std::uint64_t siphash_2_4_16b(std::uint64_t key_lo,
                                            std::uint64_t key_hi,
                                            std::uint64_t x,
                                            std::uint64_t y) noexcept;

// ARMv8.3 PACGA: returns SipHash-2-4(key, x, y) with lower 32 bits cleared.
[[nodiscard]] std::uint64_t pacga_siphash(std::uint64_t key_lo,
                                          std::uint64_t key_hi,
                                          std::uint64_t x,
                                          std::uint64_t y) noexcept;

// QARMA3-64 tweakable block cipher (used for strict_pac == 1 signing & auth).
[[nodiscard]] std::uint64_t qarma3_64_encrypt(std::uint64_t plaintext,
                                              std::uint64_t tweak,
                                              std::uint64_t key_lo,
                                              std::uint64_t key_hi) noexcept;

// Sign a pointer with PAC. In keys-off mode (strict == false), returns ptr unchanged.
[[nodiscard]] std::uint64_t pac_sign(std::uint64_t ptr,
                                     std::uint64_t modifier,
                                     const std::uint64_t key[2],
                                     bool is_data,
                                     bool strict) noexcept;

// Authenticate a pointer with PAC. In keys-off mode (strict == false), strips PAC bits.
// In strict mode, on mismatch returns the ARMv8.3 poisoned pointer (error code in bits 54:53).
[[nodiscard]] std::uint64_t pac_auth(std::uint64_t ptr,
                                     std::uint64_t modifier,
                                     const std::uint64_t key[2],
                                     bool is_data,
                                     bool strict) noexcept;

} // namespace winxnu::jit
