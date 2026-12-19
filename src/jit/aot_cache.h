// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "common/status.h"
#include "jit/code_cache.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <vector>

namespace winxnu::jit {

using ImageUuid = std::array<std::uint8_t, 16>;

struct AotBlockRecord {
    std::uint64_t rel_guest_pc = 0;
    std::uint32_t guest_size = 0;
    std::vector<std::uint8_t> code;
    std::vector<PcMapEntry> pc_map;
};

class AotCache {
public:
    static constexpr std::array<std::uint8_t, 8> kMagic = {'W', 'X', 'N', 'A', 'O', 'T', '0', '1'};
    static constexpr std::uint32_t kFormatVersion = 1;
    static constexpr std::size_t kDigestSize = 32; // SHA-256

    static Status save(const std::filesystem::path& cache_dir,
                       const ImageUuid& uuid,
                       std::uint64_t cpu_feature_mask,
                       const std::vector<AotBlockRecord>& blocks);

    static Result<std::vector<AotBlockRecord>> load(const std::filesystem::path& cache_dir,
                                                    const ImageUuid& uuid,
                                                    std::uint64_t expected_cpu_feature_mask);

    static Result<std::size_t> load_into_code_cache(const std::filesystem::path& cache_dir,
                                                    const ImageUuid& uuid,
                                                    std::uint64_t slide_base,
                                                    std::uint64_t expected_cpu_feature_mask,
                                                    CodeCache& cache);

    static std::filesystem::path cache_file_path(const std::filesystem::path& cache_dir,
                                                 const ImageUuid& uuid);
};

} // namespace winxnu::jit
