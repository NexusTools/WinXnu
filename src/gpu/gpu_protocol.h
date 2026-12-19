#pragma once

#include <cstdint>

namespace winxnu::gpu {

struct GpuDeviceInfo {
    char name[256]{};
    std::uint32_t vendor_id = 0;
    std::uint32_t device_id = 0;
    std::uint32_t api_version_major = 0;
    std::uint32_t api_version_minor = 0;
    std::uint32_t api_version_patch = 0;
    bool supports_external_memory_win32 = false;
    bool is_discrete = false;
};

struct SurfaceFrameDesc {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t stride_bytes = 0;
    const std::uint8_t* bgra_pixels = nullptr;
};

} // namespace winxnu::gpu
