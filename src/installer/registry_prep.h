#pragma once

#include "common/status.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace winxnu::installer {

struct HardwareIdentity {
    std::string model = "Mac18,5";
    std::string model_number = "A3534";
    std::string product_name = "Mac mini (Apple M6)";
    std::string soc = "Apple M6";
    std::string form_factor = "desktop";
    std::string syscfg_header = "syscfg-v2-data";
    std::string board_id = "J873sAP";
    std::string os_version = "27.3";
    std::string os_build = "26D50";
    std::string serial_number = "WXNUM6MINI01";
    std::uint32_t cpu_core_count = 12;
    std::uint64_t memory_bytes = 16ull * 1024ull * 1024ull * 1024ull;
};

// Returns the default M6 Mac mini (Mac18,5 / A3534) identity used by WinXNU.
[[nodiscard]] HardwareIdentity default_m6_mac_mini_identity();

// Formats the identity as a key=value text document.
[[nodiscard]] std::string format_identity_kv(const HardwareIdentity& id);

// Encodes a binary registry.bin blob containing the syscfg-v2-data header
// followed by structured TLV identity entries.
[[nodiscard]] std::vector<std::uint8_t> build_registry_blob(const HardwareIdentity& id);

// Writes both <out_dir>/registry.bin and <out_dir>/identity.kv.
[[nodiscard]] Status write_registry_and_identity(const std::filesystem::path& out_dir,
                                                 const HardwareIdentity& id);

} // namespace winxnu::installer
