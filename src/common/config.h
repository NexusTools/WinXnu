#pragma once

#include "common/status.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace winxnu {

enum class GpuBackend : std::uint8_t {
    SoftwareDComp = 0,
    Vulkan        = 1,
};

struct DriveRule {
    char letter = 'C';
    bool visible = true;
    bool read_only = false;
};

struct WindowsDrivesConfig {
    std::string mount_root = "/Windows";
    bool expose_in_volumes = true;
    bool default_visible = true;
    bool default_read_only = false;
    std::vector<DriveRule> rules;

    [[nodiscard]] bool is_drive_visible(char letter) const noexcept;
    [[nodiscard]] bool is_drive_read_only(char letter) const noexcept;
    void set_drive_policy(char letter, bool visible, bool read_only);
    void set_drive_visibility(char letter, bool visible);
    void set_drive_read_only(char letter, bool read_only);
};

struct UsbDeviceRule {
    std::uint16_t vendor_id = 0;
    std::uint16_t product_id = 0;
    std::string instance_id;
    std::string label;
    bool passthrough = false;
    bool auto_attach = true;
};

struct UsbPassthroughConfig {
    bool enabled = true;
    bool allow_hid = false;
    std::vector<UsbDeviceRule> rules;

    [[nodiscard]] bool is_device_passthrough_enabled(
        std::uint16_t vid, std::uint16_t pid, std::string_view instance_id = {}) const noexcept;
    void set_device_passthrough(
        std::uint16_t vid, std::uint16_t pid, bool passthrough,
        std::string_view instance_id = {}, std::string_view label = {}, bool auto_attach = true);
    void remove_device_rule(
        std::uint16_t vid, std::uint16_t pid, std::string_view instance_id = {});
};

struct SessionConfig {
    std::string root_path;
    std::string session_name = "default";
    bool isolate_library = true;
    bool dmg_mount_and_open = true;
    bool native_frame = false;
    bool swap_ctrl_cmd = true;
    GpuBackend gpu_backend = GpuBackend::SoftwareDComp;
    WindowsDrivesConfig windows_drives;
    UsbPassthroughConfig usb_passthrough;
};

[[nodiscard]] Status parse_drives_config(std::string_view text, WindowsDrivesConfig& out);
[[nodiscard]] std::string serialize_drives_config(const WindowsDrivesConfig& cfg);
[[nodiscard]] Status load_drives_config_file(const std::string& path, WindowsDrivesConfig& out);
[[nodiscard]] Status save_drives_config_file(const std::string& path, const WindowsDrivesConfig& cfg);

[[nodiscard]] Status parse_usb_config(std::string_view text, UsbPassthroughConfig& out);
[[nodiscard]] std::string serialize_usb_config(const UsbPassthroughConfig& cfg);
[[nodiscard]] Status load_usb_config_file(const std::string& path, UsbPassthroughConfig& out);
[[nodiscard]] Status save_usb_config_file(const std::string& path, const UsbPassthroughConfig& cfg);

[[nodiscard]] Status validate_config(const SessionConfig& cfg);

[[nodiscard]] Result<SessionConfig> parse_session_args(int argc, const char* const* argv);

} // namespace winxnu
