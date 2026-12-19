#include "test_harness.h"

#include "audio/wasapi_host.h"
#include "gpu/vulkan_bridge.h"
#include "kernel/dns_bridge.h"
#include "kernel/iokit.h"
#include "kernel/net_bridge.h"
#include "usb/usb_passthrough.h"

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

WINXNU_TEST(phase5_vulkan_probe) {
    winxnu::gpu::VulkanBridge bridge;
    (void)bridge.probe();
    CHECK(bridge.is_vulkan_available() || !bridge.last_error().empty());
}

WINXNU_TEST(phase5_wasapi_enumerate_and_ring_buffer) {
    const auto devices = winxnu::audio::WasapiAudioHost::enumerate_render_devices();
    // Enumeration should succeed without crashing even on headless CI hosts.
    for (const auto& dev : devices) {
        CHECK(!dev.id.empty());
    }

    winxnu::audio::WasapiAudioHost host(8);
    const std::vector<float> input = {
        0.1f, -0.1f,
        0.2f, -0.2f,
        0.3f, -0.3f,
        0.4f, -0.4f,
    };
    CHECK_EQ(host.write_frames(input.data(), 4), static_cast<size_t>(4));
    CHECK_EQ(host.available_frames(), static_cast<size_t>(4));
    CHECK_EQ(host.free_frames(), static_cast<size_t>(4));

    std::vector<float> out(8, 0.0f);
    CHECK_EQ(host.read_frames(out.data(), 4), static_cast<size_t>(4));
    CHECK_EQ(host.available_frames(), static_cast<size_t>(0));
    CHECK_EQ(out[0], 0.1f);
    CHECK_EQ(out[7], -0.4f);
}

WINXNU_TEST(phase5_dns_resolve_localhost) {
    const auto addrs = winxnu::kernel::DnsBridge::resolve_host("localhost");
    REQUIRE(!addrs.empty());
    const bool has_loopback = std::any_of(
        addrs.begin(), addrs.end(),
        [](const std::string& a) { return a == "127.0.0.1" || a == "::1"; });
    CHECK(has_loopback);
}

WINXNU_TEST(phase5_assets_present_when_in_repo_root) {
    namespace fs = std::filesystem;
    if (!fs::exists("CMakeLists.txt") || !fs::is_directory("assets")) {
        // Running from a build directory where repo-root assets are not in cwd.
        return;
    }
    CHECK(fs::exists("assets/icon.ico"));
    CHECK(fs::exists("assets/msi_dialog.bmp"));
    CHECK(fs::exists("assets/msi_banner.bmp"));
    CHECK(fs::exists("logo.svg"));
}

WINXNU_TEST(phase5_wasapi_live_shared_mode_render) {
    const auto devices = winxnu::audio::WasapiAudioHost::enumerate_render_devices();
    if (devices.empty()) {
        return;
    }
    const auto res = winxnu::audio::WasapiAudioHost::render_shared_mode_frames(30, 440.0f, 0.0f);
    CHECK(res.ok);
    CHECK(res.sample_rate > 0);
    CHECK(res.channels > 0);
}

WINXNU_TEST(phase5_networking_adapters_and_bsd_loopback) {
    const auto adapters = winxnu::kernel::NetBridge::enumerate_adapters();
    CHECK(!adapters.empty());
    const auto status = winxnu::kernel::NetBridge::query_status();
    CHECK(status.dns_ok);
    std::string err;
    CHECK(winxnu::kernel::NetBridge::test_bsd_tcp_loopback(&err));

    winxnu::kernel::IoKitSubsystem iokit;
    winxnu::kernel::NetBridge::register_in_iokit(iokit);
    const bool has_net =
        iokit.find_matching("IOEthernetInterface") != 0 ||
        iokit.find_matching("IO80211Interface") != 0;
    CHECK(has_net);
}

WINXNU_TEST(phase5_usb_enumeration_config_and_iokit) {
    winxnu::UsbPassthroughConfig cfg;
    cfg.allow_hid = true;
    cfg.set_device_passthrough(0x1234, 0x5678, true, "USB\\VID_1234&PID_5678\\TEST", "Test Device");

    const std::string serialized = winxnu::serialize_usb_config(cfg);
    winxnu::UsbPassthroughConfig parsed;
    CHECK(winxnu::parse_usb_config(serialized, parsed).ok());
    CHECK(parsed.allow_hid);
    CHECK(parsed.is_device_passthrough_enabled(0x1234, 0x5678, "USB\\VID_1234&PID_5678\\TEST"));

    const auto devs = winxnu::usb::UsbPassthroughManager::enumerate_host_devices(parsed);
    for (const auto& d : devs) {
        CHECK(!d.vid_pid.empty());
    }

    winxnu::kernel::IoKitSubsystem iokit;
    (void)winxnu::usb::UsbPassthroughManager::sync_to_iokit(iokit, parsed);
    CHECK(iokit.find_matching("AppleUSBXHCI") != 0);
}
