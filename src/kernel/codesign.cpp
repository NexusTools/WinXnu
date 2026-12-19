// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/codesign.h"
#include "kernel/macho.h"

#include <algorithm>
#include <array>
#include <cstring>

namespace winxnu::kernel {
namespace {

constexpr std::uint32_t kCsFlagAdhoc = 0x00000002u;

std::uint32_t read_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

constexpr std::uint32_t rotr32(std::uint32_t x, unsigned n) noexcept {
    return (x >> n) | (x << (32u - n));
}

// Self-contained FIPS 180-4 SHA-256 (zero external library dependencies).
std::array<std::uint8_t, 32> sha256(const std::uint8_t* data, std::size_t len) noexcept {
    static constexpr std::uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
    };

    std::uint32_t h[8] = {
        0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
        0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
    };

    const auto compress = [&](const std::uint8_t block[64]) noexcept {
        std::uint32_t w[64]{};
        for (int i = 0; i < 16; ++i) {
            w[i] = read_be32(block + i * 4);
        }
        for (int i = 16; i < 64; ++i) {
            const std::uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
            const std::uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        std::uint32_t a = h[0], b = h[1], c = h[2], d = h[3];
        std::uint32_t e = h[4], f = h[5], g = h[6], hh = h[7];
        for (int i = 0; i < 64; ++i) {
            const std::uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            const std::uint32_t ch = (e & f) ^ ((~e) & g);
            const std::uint32_t temp1 = hh + S1 + ch + k[i] + w[i];
            const std::uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            const std::uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            const std::uint32_t temp2 = S0 + maj;
            hh = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    };

    std::size_t offset = 0;
    while (offset + 64 <= len) {
        compress(data + offset);
        offset += 64;
    }

    std::uint8_t tail[128]{};
    const std::size_t rem = len - offset;
    if (rem > 0) {
        std::memcpy(tail, data + offset, rem);
    }
    tail[rem] = 0x80u;
    const std::size_t padded_len = (rem < 56) ? 64 : 128;
    const std::uint64_t bit_len = static_cast<std::uint64_t>(len) * 8ULL;
    for (int i = 0; i < 8; ++i) {
        tail[padded_len - 1 - i] = static_cast<std::uint8_t>(bit_len >> (i * 8));
    }
    compress(tail);
    if (padded_len == 128) {
        compress(tail + 64);
    }

    std::array<std::uint8_t, 32> out{};
    for (int i = 0; i < 8; ++i) {
        out[i * 4 + 0] = static_cast<std::uint8_t>(h[i] >> 24);
        out[i * 4 + 1] = static_cast<std::uint8_t>(h[i] >> 16);
        out[i * 4 + 2] = static_cast<std::uint8_t>(h[i] >> 8);
        out[i * 4 + 3] = static_cast<std::uint8_t>(h[i]);
    }
    return out;
}

std::string read_cstr_bounded(const std::uint8_t* base, std::size_t blob_len, std::uint32_t offset) {
    if (offset == 0 || offset >= blob_len) {
        return {};
    }
    const char* start = reinterpret_cast<const char*>(base + offset);
    const std::size_t max_len = blob_len - offset;
    const void* nul = std::memchr(start, '\0', max_len);
    const std::size_t len = nul ? static_cast<std::size_t>(static_cast<const char*>(nul) - start) : max_len;
    return std::string(start, len);
}

} // namespace

Result<CodeDirectoryInfo> parse_code_signature(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr || size < 12) {
        return Status::Error(ErrorCode::InvalidArgument, "code signature blob too small");
    }

    const std::uint32_t sb_magic = read_be32(data);
    const std::uint32_t sb_len = read_be32(data + 4);
    const std::uint32_t sb_count = read_be32(data + 8);
    if (sb_magic != macho::CSMAGIC_EMBEDDED_SIGNATURE) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid SuperBlob magic");
    }
    if (sb_len > size || static_cast<std::size_t>(sb_count) * 8 + 12 > sb_len) {
        return Status::Error(ErrorCode::InvalidArgument, "truncated SuperBlob header");
    }

    std::uint32_t cd_offset = 0;
    bool found_cd = false;
    for (std::uint32_t i = 0; i < sb_count; ++i) {
        const std::size_t idx_off = 12 + static_cast<std::size_t>(i) * 8;
        const std::uint32_t slot_type = read_be32(data + idx_off);
        const std::uint32_t slot_off = read_be32(data + idx_off + 4);
        if (slot_type == macho::CSSLOT_CODEDIRECTORY) {
            cd_offset = slot_off;
            found_cd = true;
            break;
        }
    }

    if (!found_cd || cd_offset + 44 > sb_len) {
        return Status::Error(ErrorCode::NotFound, "CodeDirectory slot not found in SuperBlob");
    }

    const std::uint8_t* cd = data + cd_offset;
    const std::uint32_t cd_magic = read_be32(cd);
    const std::uint32_t cd_len = read_be32(cd + 4);
    if (cd_magic != macho::CSMAGIC_CODEDIRECTORY || cd_len < 44 || cd_offset + cd_len > sb_len) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid CodeDirectory blob");
    }

    CodeDirectoryInfo info{};
    info.version = read_be32(cd + 8);
    info.flags = read_be32(cd + 12);
    // hashOffset at 16
    const std::uint32_t ident_offset = read_be32(cd + 20);
    info.n_special_slots = read_be32(cd + 24);
    info.n_code_slots = read_be32(cd + 28);
    info.code_limit = read_be32(cd + 32);
    info.hash_size = cd[36];
    info.hash_type = cd[37];
    info.is_adhoc = (info.flags & kCsFlagAdhoc) != 0;
    info.identifier = read_cstr_bounded(cd, cd_len, ident_offset);

    if (info.version >= 0x20200u && cd_len >= 52) {
        const std::uint32_t team_offset = read_be32(cd + 48);
        info.team_id = read_cstr_bounded(cd, cd_len, team_offset);
    }

    const auto digest = sha256(cd, cd_len);
    std::memcpy(info.cdhash.data(), digest.data(), info.cdhash.size());

    return info;
}

} // namespace winxnu::kernel
