// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "common/status.h"

#include <cstdint>
#include <string>
#include <string_view>

namespace winxnu::kernel {

struct HardwareIdentity {
    std::string model = "Mac18,5";
    std::string product = "Mac18,5";
    std::string model_number = "A3534";
    std::string board = "J773AP";
    std::string brand_string = "Apple M6";
    std::string machine = "arm64";
    std::string os_version = "27.3";
    std::string os_build = "26C100";
    std::string kern_version = "Darwin Kernel Version 27.3.0: RELEASE_ARM64_T8142";
    bool is_desktop = true;
    std::uint32_t ncpu = 1;
    std::uint64_t memsize = 0;
    std::uint32_t cacheline = 64;
};

// Returns the default M6 Mac mini hardware identity populated with live host
// CPU count (GetSystemInfo) and physical memory size (GlobalMemoryStatusEx).
[[nodiscard]] HardwareIdentity default_hardware_identity();

// Parses key=value overrides from text (ignores blank lines and '#' comments)
// and applies them to `id`.
void apply_identity_overrides(HardwareIdentity& id, std::string_view text);

// Loads key=value overrides from a UTF-8 file path and applies them to `id`.
[[nodiscard]] Status load_identity_file(HardwareIdentity& id, std::string_view path);

} // namespace winxnu::kernel
