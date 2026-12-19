#pragma once

#include "common/status.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace winxnu::installer {

struct DyldCacheManifest {
    std::string magic;
    std::string uuid;
    std::uint64_t mapping_offset = 0;
    std::uint64_t mapping_count = 0;
    std::uint64_t slide = 0;
    std::uint64_t file_size = 0;
    bool valid = false;
};

// Validates a dyld_shared_cache_arm64e file header and computes its slide-0 manifest.
[[nodiscard]] Result<DyldCacheManifest> validate_dyld_shared_cache(
    const std::filesystem::path& cache_path);

// Writes a deterministic UUID manifest file (key=value) for the validated cache.
[[nodiscard]] Status write_dyld_cache_manifest(
    const std::filesystem::path& manifest_path,
    const DyldCacheManifest& manifest);

// Validates a dyld_shared_cache_arm64e file and emits its manifest file.
[[nodiscard]] Status prepare_dyld_cache(
    const std::filesystem::path& cache_path,
    const std::filesystem::path& manifest_path);

} // namespace winxnu::installer
