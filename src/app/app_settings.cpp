#include "app/app_settings.h"

#include "audio/wasapi_host.h"
#include "installer/updater.h"
#include "kernel/net_bridge.h"
#include "shell_ext/dmg_assoc.h"
#include "usb/usb_passthrough.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>

namespace winxnu::app {

namespace {

std::string trim_copy(std::string s) {
    auto is_ws = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && is_ws(static_cast<unsigned char>(s.front()))) {
        s.erase(s.begin());
    }
    while (!s.empty() && is_ws(static_cast<unsigned char>(s.back()))) {
        s.pop_back();
    }
    return s;
}

bool parse_bool(const std::string& val, bool fallback) noexcept {
    if (val == "1" || val == "true" || val == "yes" || val == "on") {
        return true;
    }
    if (val == "0" || val == "false" || val == "no" || val == "off") {
        return false;
    }
    return fallback;
}

std::string format_gib(std::uint64_t bytes) {
    const double gib = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
    std::ostringstream oss;
    oss.precision(1);
    oss << std::fixed << gib << " GiB";
    return oss.str();
}

std::string wide_to_utf8(const std::wstring& ws) {
    if (ws.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::filesystem::path drives_conf_path(const std::filesystem::path& apfs_dir) {
    return apfs_dir / "state" / "drives.conf";
}

std::filesystem::path usb_conf_path(const std::filesystem::path& apfs_dir) {
    return apfs_dir / "state" / "usb.conf";
}

} // namespace

Result<std::filesystem::path> default_settings_path() {
    PWSTR raw_path = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &raw_path);
    if (FAILED(hr) || raw_path == nullptr) {
        return Status::Error(ErrorCode::OsError, "SHGetKnownFolderPath(FOLDERID_LocalAppData) failed", static_cast<std::uint32_t>(hr));
    }
    std::filesystem::path p(raw_path);
    CoTaskMemFree(raw_path);
    return p / "WinXNU" / "settings.conf";
}

Result<AppSettings> load_app_settings(const std::filesystem::path& path) {
    AppSettings settings;
    std::ifstream in(path);
    if (!in.is_open()) {
        return settings;
    }

    std::string line;
    while (std::getline(in, line)) {
        line = trim_copy(std::move(line));
        if (line.empty() || line[0] == '#') {
            continue;
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) {
            continue;
        }
        const std::string key = trim_copy(line.substr(0, eq));
        const std::string val = trim_copy(line.substr(eq + 1));

        if (key == "apfs_dir") {
            settings.apfs_dir = std::filesystem::path(val);
        } else if (key == "session_name") {
            settings.session_name = val.empty() ? "default" : val;
        } else if (key == "swap_ctrl_cmd") {
            settings.swap_ctrl_cmd = parse_bool(val, settings.swap_ctrl_cmd);
        } else if (key == "isolate_library") {
            settings.isolate_library = parse_bool(val, settings.isolate_library);
        } else if (key == "dmg_mount_and_open") {
            settings.dmg_mount_and_open = parse_bool(val, settings.dmg_mount_and_open);
        } else if (key == "native_frame") {
            settings.native_frame = parse_bool(val, settings.native_frame);
        } else if (key == "gpu_backend") {
            if (val == "vulkan" || val == "1") {
                settings.gpu_backend = GpuBackend::Vulkan;
            } else {
                settings.gpu_backend = GpuBackend::SoftwareDComp;
            }
        } else if (key == "hardware_model" && !val.empty()) {
            settings.hardware_model = val;
        } else if (key == "hardware_brand" && !val.empty()) {
            settings.hardware_brand = val;
        } else if (key == "usb_allow_hid") {
            settings.usb_passthrough.allow_hid = parse_bool(val, settings.usb_passthrough.allow_hid);
        } else if (key == "usb_rule" && !val.empty()) {
            // Format: VID:PID|0/1|instance_id|label
            std::vector<std::string> parts;
            std::size_t start = 0;
            while (start <= val.size()) {
                const std::size_t bar = val.find('|', start);
                if (bar == std::string::npos) {
                    parts.push_back(val.substr(start));
                    break;
                }
                parts.push_back(val.substr(start, bar - start));
                start = bar + 1;
            }
            if (!parts.empty() && !parts[0].empty()) {
                std::uint16_t vid = 0;
                std::uint16_t pid = 0;
                if (usb::parse_vid_pid(parts[0], vid, pid)) {
                    const bool enabled = (parts.size() >= 2) ? parse_bool(parts[1], false) : false;
                    const std::string instance_id = (parts.size() >= 3) ? parts[2] : std::string{};
                    const std::string label = (parts.size() >= 4) ? parts[3] : std::string{};
                    settings.usb_passthrough.set_device_passthrough(vid, pid, enabled, instance_id, label);
                }
            }
        }
    }

    if (!settings.apfs_dir.empty()) {
        const auto dconf = drives_conf_path(settings.apfs_dir);
        std::error_code ec;
        if (std::filesystem::exists(dconf, ec)) {
            WindowsDrivesConfig loaded_cfg;
            const auto loaded = load_drives_config_file(dconf.string(), loaded_cfg);
            if (loaded.ok()) {
                settings.windows_drives = std::move(loaded_cfg);
            }
        }
        const auto uconf = usb_conf_path(settings.apfs_dir);
        if (std::filesystem::exists(uconf, ec)) {
            UsbPassthroughConfig loaded_usb;
            const auto loaded = load_usb_config_file(uconf.string(), loaded_usb);
            if (loaded.ok()) {
                settings.usb_passthrough = std::move(loaded_usb);
            }
        }
    }

    return settings;
}

Status save_app_settings(const std::filesystem::path& path, const AppSettings& settings) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {
            return Status::Error(ErrorCode::IoError, "Failed to create settings directory: " + ec.message());
        }
    }

    std::ofstream out(path, std::ios::trunc);
    if (!out.is_open()) {
        return Status::Error(ErrorCode::IoError, "Failed to open settings file for writing: " + path.string());
    }

    out << "# WinXNU Manager Settings\n";
    out << "apfs_dir=" << settings.apfs_dir.string() << "\n";
    out << "session_name=" << settings.session_name << "\n";
    out << "swap_ctrl_cmd=" << (settings.swap_ctrl_cmd ? "1" : "0") << "\n";
    out << "isolate_library=" << (settings.isolate_library ? "1" : "0") << "\n";
    out << "dmg_mount_and_open=" << (settings.dmg_mount_and_open ? "1" : "0") << "\n";
    out << "native_frame=" << (settings.native_frame ? "1" : "0") << "\n";
    out << "gpu_backend=" << (settings.gpu_backend == GpuBackend::Vulkan ? "vulkan" : "software_dcomp") << "\n";
    out << "hardware_model=" << settings.hardware_model << "\n";
    out << "hardware_brand=" << settings.hardware_brand << "\n";
    out << "usb_allow_hid=" << (settings.usb_passthrough.allow_hid ? "1" : "0") << "\n";
    for (const auto& rule : settings.usb_passthrough.rules) {
        out << "usb_rule=" << usb::format_vid_pid(rule.vendor_id, rule.product_id) << "|"
            << (rule.passthrough ? "1" : "0") << "|"
            << rule.instance_id << "|"
            << rule.label << "\n";
    }
    out.flush();
    if (!out.good()) {
        return Status::Error(ErrorCode::IoError, "Failed writing settings file: " + path.string());
    }

    if (!settings.apfs_dir.empty()) {
        const auto state_dir = settings.apfs_dir / "state";
        std::filesystem::create_directories(state_dir, ec);
        if (ec) {
            return Status::Error(ErrorCode::IoError, "Failed to create APFS state directory: " + ec.message());
        }
        const Status st = save_drives_config_file(drives_conf_path(settings.apfs_dir).string(), settings.windows_drives);
        if (!st.ok()) {
            return st;
        }
        const Status ust = save_usb_config_file(usb_conf_path(settings.apfs_dir).string(), settings.usb_passthrough);
        if (!ust.ok()) {
            return ust;
        }
    }

    return Status::Ok();
}

std::vector<HostDriveInfo> enumerate_host_drives(const WindowsDrivesConfig& cfg) {
    std::vector<HostDriveInfo> drives;
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if ((mask & (1u << i)) == 0) {
            continue;
        }
        const char letter = static_cast<char>('A' + i);
        wchar_t root[4] = {static_cast<wchar_t>(L'A' + i), L':', L'\\', L'\0'};

        wchar_t label[MAX_PATH] = {};
        wchar_t fs_name[MAX_PATH] = {};
        GetVolumeInformationW(root, label, MAX_PATH, nullptr, nullptr, nullptr, fs_name, MAX_PATH);

        ULARGE_INTEGER free_avail{};
        ULARGE_INTEGER total_bytes{};
        ULARGE_INTEGER total_free{};
        GetDiskFreeSpaceExW(root, &free_avail, &total_bytes, &total_free);

        HostDriveInfo info;
        info.letter = letter;
        info.volume_label = label;
        info.fs_name = fs_name;
        info.total_bytes = total_bytes.QuadPart;
        info.free_bytes = total_free.QuadPart;
        info.visible = cfg.is_drive_visible(letter);
        info.read_only = cfg.is_drive_read_only(letter);
        drives.push_back(std::move(info));
    }
    return drives;
}

bool is_installed(const AppSettings& settings) {
    if (settings.apfs_dir.empty()) {
        return false;
    }
    std::error_code ec;
    return std::filesystem::exists(settings.apfs_dir / "winxnu-root.apfs", ec);
}

Result<std::uint32_t> perform_kernel_reboot(const AppSettings& settings, std::string* out_log) {
    installer::SimulatedRebootStateMachine machine;
    std::ostringstream log;
    log << "Session: " << settings.session_name << "\n";
    log << "Initiating kernel reboot sequence...\n";

    const Status begin_st = machine.begin_reboot(kernel::RebootAction::Reboot, "WinXNU Manager requested reboot");
    log << "  -> " << installer::reboot_state_name(machine.state()) << "\n";
    if (!begin_st.ok()) {
        if (out_log != nullptr) {
            *out_log = log.str();
        }
        return begin_st;
    }
    const Status done_st = machine.complete_reboot();
    log << "  -> " << installer::reboot_state_name(machine.state()) << "\n";
    if (!done_st.ok()) {
        if (out_log != nullptr) {
            *out_log = log.str();
        }
        return done_st;
    }
    const std::uint32_t steps = 2;

    log << "Kernel reboot sequence completed (" << steps << " transitions).\n";
    if (out_log != nullptr) {
        *out_log = log.str();
    }
    return steps;
}

Result<installer::InstallResult> perform_install_or_reinstall(
    const installer::InstallOptions& opts,
    bool clean_reinstall,
    AppSettings& settings_inout,
    const std::filesystem::path& settings_path) {
    if (clean_reinstall && !opts.apfs_dir.empty()) {
        std::error_code ec;
        const auto root_apfs = opts.apfs_dir / "winxnu-root.apfs";
        if (std::filesystem::exists(root_apfs, ec)) {
            std::filesystem::remove(root_apfs, ec);
            if (ec) {
                return Status::Error(ErrorCode::IoError, "Failed to remove existing winxnu-root.apfs: " + ec.message());
            }
        }
    }

    auto res = installer::install_from_disc(opts);
    if (!res.ok()) {
        return res.status();
    }

    settings_inout.apfs_dir = opts.apfs_dir;
    settings_inout.windows_drives = opts.windows_drives;
    const Status save_st = save_app_settings(settings_path, settings_inout);
    if (!save_st.ok()) {
        return save_st;
    }

    return res;
}

std::string build_diagnostics_report(const AppSettings& settings) {
    std::ostringstream oss;
    oss << "=== WinXNU Diagnostics Report ===\r\n";
    oss << "Hardware Model : " << settings.hardware_model << " (" << settings.hardware_brand << ")\r\n";
    oss << "Session Name   : " << settings.session_name << "\r\n";
    oss << "APFS Directory : " << (settings.apfs_dir.empty() ? "(not set)" : settings.apfs_dir.string()) << "\r\n";
    oss << "Installed      : " << (is_installed(settings) ? "Yes (winxnu-root.apfs found)" : "No") << "\r\n";
    oss << "GPU Backend    : " << (settings.gpu_backend == GpuBackend::Vulkan ? "Vulkan" : "Software + DirectComposition") << "\r\n";
    oss << "Swap Ctrl/Cmd  : " << (settings.swap_ctrl_cmd ? "Enabled" : "Disabled") << "\r\n";
    oss << "Isolate Library: " << (settings.isolate_library ? "Enabled" : "Disabled") << "\r\n";
    oss << "DMG Mount&Open : " << (settings.dmg_mount_and_open ? "Enabled" : "Disabled") << "\r\n";
    oss << "Native Frame   : " << (settings.native_frame ? "Enabled" : "Disabled") << "\r\n";
    const auto dmg_reg = shell::is_dmg_handler_registered();
    oss << ".dmg Registered: " << ((dmg_reg.ok() && dmg_reg.value()) ? "Yes" : "No") << "\r\n";
    oss << "Drive MountRoot: " << settings.windows_drives.mount_root << "\r\n";
    oss << "Expose /Volumes: " << (settings.windows_drives.expose_in_volumes ? "Yes" : "No") << "\r\n";
    oss << "\r\nHost Drives:\r\n";

    const auto drives = enumerate_host_drives(settings.windows_drives);
    for (const auto& d : drives) {
        oss << "  " << d.letter << ":\\  ["
            << (d.volume_label.empty() ? "Local Disk" : wide_to_utf8(d.volume_label)) << "]  "
            << (d.fs_name.empty() ? "Unknown" : wide_to_utf8(d.fs_name)) << "  "
            << format_gib(d.free_bytes) << " free / " << format_gib(d.total_bytes) << " total  "
            << (d.visible ? "Visible" : "Hidden") << "  "
            << (d.read_only ? "Read-Only" : "Read-Write") << "\r\n";
    }

    oss << "\r\nNetworking:\r\n";
    const auto net = kernel::NetBridge::query_status();
    if (net.has_active_adapter) {
        oss << "  Primary: " << net.primary_darwin_name << "  " << net.primary_type;
        if (!net.wifi_ssid.empty()) {
            oss << " (" << net.wifi_ssid << ", " << net.wifi_signal_quality << "%)";
        }
        oss << "  IP=" << net.primary_ip << "  DNS=" << (net.dns_ok ? "OK" : "Unavailable") << "\r\n";
    } else {
        oss << "  No active network adapter detected.\r\n";
    }

    oss << "\r\nAudio:\r\n";
    const auto audio_devs = audio::WasapiAudioHost::enumerate_render_devices();
    oss << "  Render Endpoints: " << audio_devs.size() << "\r\n";
    for (const auto& ad : audio_devs) {
        oss << "  - " << ad.name << (ad.is_default ? " [Default]" : "") << "\r\n";
    }

    oss << "\r\nUSB Host Devices:\r\n";
    oss << "  Allow HID Passthrough: " << (settings.usb_passthrough.allow_hid ? "Yes" : "No") << "\r\n";
    const auto usb_devs = usb::UsbPassthroughManager::enumerate_host_devices(settings.usb_passthrough);
    for (const auto& u : usb_devs) {
        oss << "  " << u.vid_pid << "  " << (u.description.empty() ? "(Unknown Device)" : u.description)
            << "  [" << (u.passthrough_enabled ? "Enabled" : "Off") << "]\r\n";
    }

    return oss.str();
}

} // namespace winxnu::app
