#pragma once

#include "common/config.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace winxnu::kernel {
class IoKitSubsystem;
} // namespace winxnu::kernel

namespace winxnu::usb {

struct HostUsbDeviceInfo {
    std::uint16_t vendor_id = 0;
    std::uint16_t product_id = 0;
    std::string vid_pid;
    std::string instance_id;
    std::string device_path;
    std::string description;
    std::string manufacturer;
    std::string service;
    std::string device_class;
    bool is_hid = false;
    bool winusb_ready = false;
    bool passthrough_enabled = false;
};

[[nodiscard]] std::string format_vid_pid(std::uint16_t vid, std::uint16_t pid);
[[nodiscard]] bool parse_vid_pid(std::string_view text, std::uint16_t& out_vid, std::uint16_t& out_pid);

class UsbPassthroughManager {
public:
    static std::vector<HostUsbDeviceInfo> enumerate_host_devices(const UsbPassthroughConfig& cfg);
    static std::size_t sync_to_iokit(kernel::IoKitSubsystem& iokit, const UsbPassthroughConfig& cfg);
};

} // namespace winxnu::usb
