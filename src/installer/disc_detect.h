#pragma once

#include "common/status.h"

#include <cstdint>
#include <filesystem>
#include <string>

namespace winxnu::installer {

enum class DiscSourceKind : std::uint8_t {
    Unknown = 0,
    Pkg,      // Apple macOS InstallAssistant.pkg (XAR + pbzx/cpio)
    Dmg,      // UDIF disk image (.dmg)
    Iso,      // ISO 9660 image (.iso)
    Ipsw,     // Apple Silicon firmware restore archive (.ipsw / ZIP)
    AppBundle // Mounted "Install macOS *.app" directory
};

[[nodiscard]] const char* disc_source_kind_name(DiscSourceKind kind) noexcept;

struct DiscInfo {
    DiscSourceKind kind = DiscSourceKind::Unknown;
    std::filesystem::path path;
    std::uint64_t size_bytes = 0;
    std::string label;
    bool has_xar_header = false;
    bool has_koly_trailer = false;
    bool has_iso_pvd = false;
    bool has_zip_signature = false;
};

// Auto-detects an Apple Silicon macOS installer source from a file or directory path.
// Inspects magic signatures (XAR "xar!", UDIF "koly" trailer, ISO 9660 "CD001", ZIP "PK\x03\x04")
// and falls back to extension / bundle directory structure checks.
[[nodiscard]] Result<DiscInfo> detect_disc_source(const std::filesystem::path& path);

} // namespace winxnu::installer
