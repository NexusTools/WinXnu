#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <span>
#include <vector>

#include "common/status.h"

namespace winxnu::shell {

struct IcnsImageEntry {
    std::uint32_t size = 0; // Width == Height in pixels (16, 32, 48, 64, 128, 256, 512, 1024).
    bool is_png = false;
    std::vector<std::uint8_t> data; // PNG bytes when is_png == true; top-down BGRA otherwise.
};

struct IcnsIconSet {
    std::vector<IcnsImageEntry> entries;

    [[nodiscard]] const IcnsImageEntry* find_best(std::uint32_t target_size) const noexcept;
};

[[nodiscard]] Result<IcnsIconSet> parse_icns(std::span<const std::uint8_t> bytes);
[[nodiscard]] Result<IcnsIconSet> parse_icns_file(const std::filesystem::path& icns_path);

[[nodiscard]] Result<std::vector<std::uint8_t>> encode_ico(const IcnsIconSet& icon_set);
[[nodiscard]] Status write_ico_file(const IcnsIconSet& icon_set,
                                    const std::filesystem::path& output_path);

// Caller owns the returned HICON and must destroy it with DestroyIcon().
[[nodiscard]] Result<HICON> create_hicon_from_icns(const IcnsIconSet& icon_set,
                                                   std::uint32_t desired_size = 32);

} // namespace winxnu::shell
