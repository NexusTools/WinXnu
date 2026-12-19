#include "usb/usb_passthrough.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <initguid.h>
#include <setupapi.h>
#include <usbiodef.h>

#include "kernel/iokit.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <unordered_map>

namespace winxnu::usb {

namespace {

std::string wide_to_utf8(const std::wstring& w) {
    if (w.empty()) {
        return {};
    }
    const int needed = ::WideCharToMultiByte(
        CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    ::WideCharToMultiByte(
        CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string to_lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

bool contains_ci(std::string_view haystack, std::string_view needle) noexcept {
    if (needle.empty() || haystack.size() < needle.size()) {
        return false;
    }
    for (std::size_t i = 0; i + needle.size() <= haystack.size(); ++i) {
        bool match = true;
        for (std::size_t j = 0; j < needle.size(); ++j) {
            if (std::tolower(static_cast<unsigned char>(haystack[i + j])) !=
                std::tolower(static_cast<unsigned char>(needle[j]))) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

bool equals_ci(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool parse_hex4(std::string_view sv, std::uint16_t& out) noexcept {
    if (sv.size() != 4) {
        return false;
    }
    std::uint32_t v = 0;
    for (char ch : sv) {
        v <<= 4;
        if (ch >= '0' && ch <= '9') {
            v |= static_cast<std::uint32_t>(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            v |= static_cast<std::uint32_t>(10 + ch - 'a');
        } else if (ch >= 'A' && ch <= 'F') {
            v |= static_cast<std::uint32_t>(10 + ch - 'A');
        } else {
            return false;
        }
    }
    out = static_cast<std::uint16_t>(v);
    return true;
}

bool extract_vid_pid_from_instance_id(std::string_view id, std::uint16_t& vid, std::uint16_t& pid) noexcept {
    const std::string lower = to_lower_copy(std::string(id));
    const std::size_t vp = lower.find("vid_");
    const std::size_t pp = lower.find("pid_");
    if (vp == std::string::npos || pp == std::string::npos) {
        return false;
    }
    if (vp + 8 > lower.size() || pp + 8 > lower.size()) {
        return false;
    }
    return parse_hex4(std::string_view(lower).substr(vp + 4, 4), vid) &&
           parse_hex4(std::string_view(lower).substr(pp + 4, 4), pid);
}

std::string query_reg_prop(HDEVINFO set, SP_DEVINFO_DATA* dev, DWORD prop) {
    DWORD type = 0;
    DWORD needed = 0;
    ::SetupDiGetDeviceRegistryPropertyW(set, dev, prop, &type, nullptr, 0, &needed);
    if (needed == 0) {
        return {};
    }
    std::wstring buf(needed / sizeof(wchar_t) + 1, L'\0');
    if (!::SetupDiGetDeviceRegistryPropertyW(
            set, dev, prop, &type,
            reinterpret_cast<PBYTE>(buf.data()),
            static_cast<DWORD>(buf.size() * sizeof(wchar_t)), &needed)) {
        return {};
    }
    const auto nul = buf.find(L'\0');
    if (nul != std::wstring::npos) {
        buf.resize(nul);
    }
    return wide_to_utf8(buf);
}

std::unordered_map<std::string, std::string> enumerate_usb_device_paths() {
    std::unordered_map<std::string, std::string> paths;
    HDEVINFO set = ::SetupDiGetClassDevsW(
        &GUID_DEVINTERFACE_USB_DEVICE, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (set == INVALID_HANDLE_VALUE) {
        return paths;
    }

    SP_DEVICE_INTERFACE_DATA ifdata{};
    ifdata.cbSize = sizeof(ifdata);
    for (DWORD idx = 0; ::SetupDiEnumDeviceInterfaces(set, nullptr, &GUID_DEVINTERFACE_USB_DEVICE, idx, &ifdata); ++idx) {
        DWORD required = 0;
        ::SetupDiGetDeviceInterfaceDetailW(set, &ifdata, nullptr, 0, &required, nullptr);
        if (required == 0) {
            continue;
        }
        std::vector<std::uint8_t> detail_buf(required, 0);
        auto* detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(detail_buf.data());
        detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);

        SP_DEVINFO_DATA devinfo{};
        devinfo.cbSize = sizeof(devinfo);
        if (!::SetupDiGetDeviceInterfaceDetailW(set, &ifdata, detail, required, nullptr, &devinfo)) {
            continue;
        }

        wchar_t id_buf[512]{};
        if (::SetupDiGetDeviceInstanceIdW(set, &devinfo, id_buf, 512, nullptr)) {
            const std::string key = to_lower_copy(wide_to_utf8(id_buf));
            paths[key] = wide_to_utf8(detail->DevicePath);
        }
    }

    ::SetupDiDestroyDeviceInfoList(set);
    return paths;
}

} // namespace

std::string format_vid_pid(std::uint16_t vid, std::uint16_t pid) {
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "%04X:%04X",
                  static_cast<unsigned>(vid), static_cast<unsigned>(pid));
    return std::string(buf);
}

bool parse_vid_pid(std::string_view text, std::uint16_t& out_vid, std::uint16_t& out_pid) {
    const std::size_t colon = text.find(':');
    if (colon == std::string_view::npos) {
        return false;
    }
    const std::string_view a = text.substr(0, colon);
    const std::string_view b = text.substr(colon + 1);
    return parse_hex4(a, out_vid) && parse_hex4(b, out_pid);
}

std::vector<HostUsbDeviceInfo> UsbPassthroughManager::enumerate_host_devices(
    const UsbPassthroughConfig& cfg) {
    std::vector<HostUsbDeviceInfo> result;
    const auto iface_paths = enumerate_usb_device_paths();

    HDEVINFO set = ::SetupDiGetClassDevsW(
        nullptr, L"USB", nullptr, DIGCF_PRESENT | DIGCF_ALLCLASSES);
    if (set == INVALID_HANDLE_VALUE) {
        return result;
    }

    SP_DEVINFO_DATA dev{};
    dev.cbSize = sizeof(dev);
    for (DWORD idx = 0; ::SetupDiEnumDeviceInfo(set, idx, &dev); ++idx) {
        wchar_t id_buf[512]{};
        if (!::SetupDiGetDeviceInstanceIdW(set, &dev, id_buf, 512, nullptr)) {
            continue;
        }
        std::string instance_id = wide_to_utf8(id_buf);
        if (contains_ci(instance_id, "ROOT_HUB")) {
            continue;
        }

        std::uint16_t vid = 0;
        std::uint16_t pid = 0;
        if (!extract_vid_pid_from_instance_id(instance_id, vid, pid)) {
            continue;
        }

        HostUsbDeviceInfo info;
        info.vendor_id = vid;
        info.product_id = pid;
        info.vid_pid = format_vid_pid(vid, pid);
        info.instance_id = instance_id;

        auto it = iface_paths.find(to_lower_copy(instance_id));
        if (it != iface_paths.end()) {
            info.device_path = it->second;
        }

        info.description = query_reg_prop(set, &dev, SPDRP_FRIENDLYNAME);
        if (info.description.empty()) {
            info.description = query_reg_prop(set, &dev, SPDRP_DEVICEDESC);
        }
        info.manufacturer = query_reg_prop(set, &dev, SPDRP_MFG);
        info.service = query_reg_prop(set, &dev, SPDRP_SERVICE);
        info.device_class = query_reg_prop(set, &dev, SPDRP_CLASS);
        info.is_hid = contains_ci(info.device_class, "HID") || contains_ci(info.service, "HID");
        info.winusb_ready = equals_ci(info.service, "WinUSB") && !info.device_path.empty();
        info.passthrough_enabled = cfg.is_device_passthrough_enabled(vid, pid, instance_id);

        result.push_back(std::move(info));
    }

    ::SetupDiDestroyDeviceInfoList(set);
    return result;
}

std::size_t UsbPassthroughManager::sync_to_iokit(
    kernel::IoKitSubsystem& iokit, const UsbPassthroughConfig& cfg) {
    if (!cfg.enabled) {
        return 0;
    }

    const auto devices = enumerate_host_devices(cfg);
    std::uint32_t xhci_id = iokit.find_matching("AppleUSBXHCI");
    if (xhci_id == 0) {
        const std::uint32_t root_id = iokit.find_matching("IOPlatformExpertDevice");
        xhci_id = iokit.add_entry("AppleUSBXHCI", "AppleUSBXHCI", root_id);
        iokit.set_property(xhci_id, "IOClass", std::string("AppleUSBXHCI"));
        iokit.set_property(xhci_id, "WinXNUHostController", true);
    }

    iokit.register_method_handler("IOUSBHostDevice",
        [](std::uint32_t selector,
           const std::uint64_t* /*scalar_in*/,
           std::uint32_t /*scalar_in_count*/,
           const void* /*struct_in*/,
           std::size_t /*struct_in_size*/,
           std::uint64_t* scalar_out,
           std::uint32_t* scalar_out_count,
           void* /*struct_out*/,
           std::size_t* /*struct_out_size*/) -> kernel::SysResult {
            if (selector == 0) {
                if (scalar_out != nullptr && scalar_out_count != nullptr && *scalar_out_count >= 3) {
                    scalar_out[0] = 0;
                    scalar_out[1] = 0;
                    scalar_out[2] = 0;
                    *scalar_out_count = 3;
                }
                return {0, 0, 0};
            }
            if (selector == 1) {
                HMODULE mod = ::LoadLibraryW(L"winusb.dll");
                if (mod == nullptr) {
                    return {0, 0, darwin::ENODEV_};
                }
                ::FreeLibrary(mod);
                return {0, 0, 0};
            }
            return {0, 0, darwin::ENOTSUP_};
        });

    std::size_t count = 0;
    for (const auto& dev : devices) {
        if (!dev.passthrough_enabled) {
            continue;
        }
        if (dev.is_hid && !cfg.allow_hid) {
            continue;
        }
        const std::uint32_t entry_id = iokit.add_entry(
            "IOUSBHostDevice",
            dev.description.empty() ? dev.vid_pid : dev.description,
            xhci_id);
        iokit.set_property(entry_id, "idVendor", static_cast<std::uint64_t>(dev.vendor_id));
        iokit.set_property(entry_id, "idProduct", static_cast<std::uint64_t>(dev.product_id));
        iokit.set_property(entry_id, "USB Product Name", dev.description);
        iokit.set_property(entry_id, "USB Vendor Name", dev.manufacturer);
        iokit.set_property(entry_id, "WinXNUInstanceID", dev.instance_id);
        iokit.set_property(entry_id, "WinXNUDevicePath", dev.device_path);
        iokit.set_property(entry_id, "WinXNUWinUSBReady", dev.winusb_ready);
        ++count;
    }
    return count;
}

} // namespace winxnu::usb
