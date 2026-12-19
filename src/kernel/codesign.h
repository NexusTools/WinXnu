// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "common/status.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace winxnu::kernel {

struct CodeDirectoryInfo {
    std::uint32_t version = 0;
    std::uint32_t flags = 0;
    std::uint8_t hash_type = 0;
    std::uint8_t hash_size = 0;
    std::uint32_t n_special_slots = 0;
    std::uint32_t n_code_slots = 0;
    std::uint32_t code_limit = 0;
    std::string identifier;
    std::string team_id;
    std::array<std::uint8_t, 20> cdhash{};
    bool is_adhoc = false;
};

// Parses an embedded Mach-O LC_CODE_SIGNATURE SuperBlob, locates its
// CodeDirectory (CSSLOT_CODEDIRECTORY), and computes the 20-byte CDHash.
[[nodiscard]] Result<CodeDirectoryInfo> parse_code_signature(const std::uint8_t* data,
                                                             std::size_t size);

} // namespace winxnu::kernel
