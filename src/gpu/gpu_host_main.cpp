#include "gpu/vulkan_bridge.h"

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <thread>
#include <chrono>

namespace {

std::atomic<bool> g_running{true};

void handle_signal(int /*signal*/) {
    g_running.store(false, std::memory_order_relaxed);
}

void print_probe_report(const winxnu::gpu::VulkanBridge& bridge) {
    if (!bridge.is_vulkan_available()) {
        std::printf("winxnu-gpu-host: Vulkan unavailable (%s)\n", bridge.last_error().c_str());
        return;
    }

    const auto& devices = bridge.devices();
    std::printf("winxnu-gpu-host: detected %zu Vulkan physical device(s):\n", devices.size());
    for (std::size_t i = 0; i < devices.size(); ++i) {
        const auto& dev = devices[i];
        std::printf(
            "  [%zu] %s (vendor=0x%04X device=0x%04X api=%u.%u.%u discrete=%s VK_KHR_external_memory_win32=%s)\n",
            i,
            dev.name,
            dev.vendor_id,
            dev.device_id,
            dev.api_version_major,
            dev.api_version_minor,
            dev.api_version_patch,
            dev.is_discrete ? "yes" : "no",
            dev.supports_external_memory_win32 ? "yes" : "no");
    }

    if (const auto best = bridge.select_best_device(); best.has_value()) {
        std::printf("winxnu-gpu-host: selected device: %s\n", best->name);
    }
}

} // namespace

int main(int argc, char* argv[]) {
    bool probe_only = false;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--probe") == 0) {
            probe_only = true;
        }
    }

    winxnu::gpu::VulkanBridge bridge;
    (void)bridge.probe();
    print_probe_report(bridge);

    if (probe_only) {
        return 0;
    }

    std::signal(SIGINT, handle_signal);
    std::signal(SIGTERM, handle_signal);
    std::printf("winxnu-gpu-host: daemon started\n");
    std::fflush(stdout);

    while (g_running.load(std::memory_order_relaxed)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    std::printf("winxnu-gpu-host: daemon stopped\n");
    return 0;
}
