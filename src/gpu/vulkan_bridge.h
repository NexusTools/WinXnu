#pragma once

#include "gpu/gpu_protocol.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace winxnu::gpu {

struct SurfaceSubmitResult {
    bool accepted = false;
    bool used_fallback = false;
    std::uint64_t frame_index = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t stride_bytes = 0;
    std::string status;
};

class VulkanBridge {
public:
    VulkanBridge() = default;
    ~VulkanBridge() = default;

    VulkanBridge(const VulkanBridge&) = delete;
    VulkanBridge& operator=(const VulkanBridge&) = delete;
    VulkanBridge(VulkanBridge&&) noexcept = default;
    VulkanBridge& operator=(VulkanBridge&&) noexcept = default;

    bool probe();

    [[nodiscard]] bool is_vulkan_available() const noexcept { return vulkan_available_; }
    [[nodiscard]] const std::vector<GpuDeviceInfo>& devices() const noexcept { return devices_; }
    [[nodiscard]] std::optional<GpuDeviceInfo> select_best_device() const;
    [[nodiscard]] const std::string& last_error() const noexcept { return last_error_; }

    SurfaceSubmitResult submit_surface_frame(const SurfaceFrameDesc& frame);

private:
    bool vulkan_available_ = false;
    std::vector<GpuDeviceInfo> devices_;
    std::uint64_t frame_counter_ = 0;
    std::string last_error_;
};

} // namespace winxnu::gpu
