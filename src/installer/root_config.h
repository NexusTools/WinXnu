#pragma once

#include "common/config.h"
#include "common/status.h"
#include "fs_images/apfs_rw.h"
#include "installer/disc_detect.h"
#include "installer/registry_prep.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace winxnu::installer {

struct InstallOptions {
    std::filesystem::path disc_path;
    std::filesystem::path apfs_dir; // Target directory; creates <apfs_dir>\winxnu-root.apfs
    std::filesystem::path winxnu_exe_path = "winxnu.exe";
    std::filesystem::path winxnu_app_exe_path; // Empty => winxnu_exe_path.parent_path() / "winxnu-app.exe"
    WindowsDrivesConfig windows_drives;
    std::optional<std::filesystem::path> start_menu_dir_override;
    std::wstring dmg_classes_root_subkey = L"Software\\Classes";
    bool register_dmg_handler = false;
    bool sync_start_menu = true;
    std::string username; // Empty => query Windows %USERNAME%
    HardwareIdentity identity = default_m6_mac_mini_identity();
    std::function<void(int percent, const std::string& stage)> on_progress;
};

struct InstallResult {
    std::filesystem::path apfs_container_path;
    std::filesystem::path state_dir;
    DiscInfo disc_info;
    std::string username;
    std::uint32_t uid = 501;
    std::size_t entries_unpacked = 0;
    bool start_menu_synced = false;
    bool dmg_registered = false;
};

// Queries the current Windows username (falls back to "user" if unavailable).
[[nodiscard]] std::string current_windows_username();

// Populates the sparse APFS container with System/Data/Update volumes, identity/registry,
// UID 501 user directory, .AppleSetupDone, pruned launchd.plist overrides, optional
// HKCU .dmg registration, and Start Menu shortcut sync.
[[nodiscard]] Result<InstallResult> install_from_disc(const InstallOptions& options);

// Helper: syncs the WinXnu Start Menu folder with Finder.app and built-in macOS apps.
[[nodiscard]] Status sync_default_start_menu_shortcuts(
    const std::filesystem::path& winxnu_exe_path,
    const std::optional<std::filesystem::path>& start_menu_dir_override = std::nullopt,
    const std::filesystem::path& winxnu_app_exe_path = {});

} // namespace winxnu::installer
