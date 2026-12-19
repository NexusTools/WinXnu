// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>
#include <string_view>

namespace winxnu::pal {
class UnifiedVfs;
} // namespace winxnu::pal

namespace winxnu::fs {
class ApfsRwContainer;
} // namespace winxnu::fs

namespace winxnu::kernel {

class DmgVfs;

enum class VfsRouteKind : std::uint8_t {
    Apfs = 0,         // Single-file sparse RW APFS root (ApfsRwContainer)
    HostOverlay = 1,  // UnifiedVfs overlay (Desktop/Documents/Downloads/Pictures/Music/Movies//Volumes/C)
    Dmg = 2,          // Mac-apps-only mounted DMG/ISO (/Volumes/<DmgName>)
    SyntheticDev = 3, // Synthetic /dev/* (/dev/null, /dev/zero, /dev/urandom, /dev/diskN, ...)
    WindowsRoot = 4,  // Virtual /Windows directory listing visible Windows drives
    VolumesRoot = 5,  // Virtual /Volumes directory listing mounted DMGs + visible drives
    Hidden = 6,       // Hidden Windows drive (must return ENOENT_, never fall through to APFS)
};

struct VfsRoute {
    VfsRouteKind kind = VfsRouteKind::Apfs;
    std::string darwin_path;   // Normalized absolute Darwin path
    std::string win_path;      // Host UTF-8 Windows path (for HostOverlay)
    std::string apfs_volume;   // "Data" or "System" (for Apfs)
    std::string apfs_path;     // Volume-relative path (for Apfs)
    std::string dmg_volume;    // Mounted DMG volume name (for Dmg)
    std::string dmg_rel_path;  // Volume-relative path inside DMG (for Dmg)
    std::string dev_name;      // Device path e.g. "/dev/null" or "/dev/disk2" (for SyntheticDev)
    bool read_only = false;    // Read-only mount enforcement (EROFS_ on mutating syscalls)
    char drive_letter = '\0';  // Host drive letter (e.g. 'C') when mapped to a Windows drive
};

class VfsRouter {
public:
    VfsRouter(pal::UnifiedVfs* vfs = nullptr,
              DmgVfs* dmg_vfs = nullptr,
              fs::ApfsRwContainer* apfs = nullptr);

    void set_unified_vfs(pal::UnifiedVfs* vfs) noexcept { vfs_ = vfs; }
    void set_dmg_vfs(DmgVfs* dmg_vfs) noexcept { dmg_vfs_ = dmg_vfs; }
    void set_apfs(fs::ApfsRwContainer* apfs) noexcept { apfs_ = apfs; }

    [[nodiscard]] pal::UnifiedVfs* unified_vfs() const noexcept { return vfs_; }
    [[nodiscard]] DmgVfs* dmg_vfs() const noexcept { return dmg_vfs_; }
    [[nodiscard]] fs::ApfsRwContainer* apfs() const noexcept { return apfs_; }

    // Normalizes a Darwin path against cwd (collapses //, ., ..).
    [[nodiscard]] static std::string normalize_path(std::string_view path,
                                                    std::string_view cwd = "/");

    // Routes an absolute or cwd-relative Darwin path to its owning backend.
    [[nodiscard]] VfsRoute route(std::string_view path, std::string_view cwd = "/") const;

private:
    static bool is_under_prefix(std::string_view path, std::string_view prefix) noexcept;
    static bool is_library_path(std::string_view path, std::string_view win_user) noexcept;
    static bool is_overlay_user_path(std::string_view path, std::string_view win_user) noexcept;

    pal::UnifiedVfs* vfs_ = nullptr;
    DmgVfs* dmg_vfs_ = nullptr;
    fs::ApfsRwContainer* apfs_ = nullptr;
};

} // namespace winxnu::kernel
