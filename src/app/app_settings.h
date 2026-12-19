#pragma once

#include "common/config.h"
#include "common/status.h"
#include "installer/root_config.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace winxnu::app {

struct AppSettings {
    std::filesystem::path apfs_dir;
    std::string session_name = "default";
    bool swap_ctrl_cmd = true;
    bool isolate_library = true;
    bool dmg_mount_and_open = true;
    bool native_frame = false;
    GpuBackend gpu_backend = GpuBackend::SoftwareDComp;
    WindowsDrivesConfig windows_drives;
    UsbPassthroughConfig usb_passthrough;
    std::string hardware_model = "Mac18,5";
    std::string hardware_brand = "Apple M6";
};

struct HostDriveInfo {
    char letter = 'C';
    std::wstring volume_label;
    std::wstring fs_name;
    std::uint64_t total_bytes = 0;
    std::uint64_t free_bytes = 0;
    bool visible = true;
    bool read_only = false;
};

[[nodiscard]] Result<std::filesystem::path> default_settings_path();

[[nodiscard]] Result<AppSettings> load_app_settings(const std::filesystem::path& path);

[[nodiscard]] Status save_app_settings(const std::filesystem::path& path, const AppSettings& settings);

[[nodiscard]] std::vector<HostDriveInfo> enumerate_host_drives(const WindowsDrivesConfig& cfg);

[[nodiscard]] bool is_installed(const AppSettings& settings);

[[nodiscard]] Result<std::uint32_t> perform_kernel_reboot(const AppSettings& settings, std::string* out_log = nullptr);

[[nodiscard]] Result<installer::InstallResult> perform_install_or_reinstall(
    const installer::InstallOptions& opts,
    bool clean_reinstall,
    AppSettings& settings_inout,
    const std::filesystem::path& settings_path);

[[nodiscard]] std::string build_diagnostics_report(const AppSettings& settings);

} // namespace winxnu::app
