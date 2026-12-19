#include "gpu/vulkan_bridge.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <Windows.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace winxnu::gpu {
namespace {

// Minimal standard Vulkan ABI definitions (no Vulkan SDK header dependency).
using VkResult = std::int32_t;
using VkBool32 = std::uint32_t;
using VkFlags = std::uint32_t;
using VkDeviceSize = std::uint64_t;
using VkStructureType = std::int32_t;
using VkPhysicalDeviceType = std::int32_t;

struct VkInstance_T;
struct VkPhysicalDevice_T;
using VkInstance = VkInstance_T*;
using VkPhysicalDevice = VkPhysicalDevice_T*;

constexpr VkResult kVkSuccess = 0;
constexpr VkResult kVkIncomplete = 5;

constexpr VkStructureType kVkStructureTypeApplicationInfo = 0;
constexpr VkStructureType kVkStructureTypeInstanceCreateInfo = 1;

constexpr VkPhysicalDeviceType kVkPhysicalDeviceTypeDiscreteGpu = 2;

constexpr std::uint32_t kVkMaxPhysicalDeviceNameSize = 256;
constexpr std::uint32_t kVkMaxExtensionNameSize = 256;
constexpr std::uint32_t kVkUuidSize = 16;

constexpr std::uint32_t make_vk_version(std::uint32_t major, std::uint32_t minor, std::uint32_t patch) noexcept {
    return (major << 22U) | (minor << 12U) | patch;
}

constexpr std::uint32_t vk_version_major(std::uint32_t version) noexcept { return version >> 22U; }
constexpr std::uint32_t vk_version_minor(std::uint32_t version) noexcept { return (version >> 12U) & 0x3FFU; }
constexpr std::uint32_t vk_version_patch(std::uint32_t version) noexcept { return version & 0xFFFU; }

struct VkApplicationInfo {
    VkStructureType sType;
    const void* pNext;
    const char* pApplicationName;
    std::uint32_t applicationVersion;
    const char* pEngineName;
    std::uint32_t engineVersion;
    std::uint32_t apiVersion;
};

struct VkInstanceCreateInfo {
    VkStructureType sType;
    const void* pNext;
    VkFlags flags;
    const VkApplicationInfo* pApplicationInfo;
    std::uint32_t enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    std::uint32_t enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
};

struct VkExtensionProperties {
    char extensionName[kVkMaxExtensionNameSize];
    std::uint32_t specVersion;
};

struct VkPhysicalDeviceLimits {
    std::uint8_t opaque[504];
};

struct VkPhysicalDeviceSparseProperties {
    VkBool32 residencyStandard2DBlockShape;
    VkBool32 residencyStandard2DMultisampleBlockShape;
    VkBool32 residencyStandard3DBlockShape;
    VkBool32 residencyAlignedMipSize;
    VkBool32 residencyNonResidentStrict;
};

struct VkPhysicalDeviceProperties {
    std::uint32_t apiVersion;
    std::uint32_t driverVersion;
    std::uint32_t vendorID;
    std::uint32_t deviceID;
    VkPhysicalDeviceType deviceType;
    char deviceName[kVkMaxPhysicalDeviceNameSize];
    std::uint8_t pipelineCacheUUID[kVkUuidSize];
    std::uint32_t alignmentPadBeforeLimits;
    VkPhysicalDeviceLimits limits;
    VkPhysicalDeviceSparseProperties sparseProperties;
    std::uint32_t alignmentPadAfterSparse;
};

static_assert(offsetof(VkPhysicalDeviceProperties, limits) == 296);
static_assert(offsetof(VkPhysicalDeviceProperties, sparseProperties) == 800);
static_assert(sizeof(VkPhysicalDeviceProperties) == 824);

#ifndef VKAPI_PTR
#define VKAPI_PTR __stdcall
#endif

using PFN_vkCreateInstance = VkResult(VKAPI_PTR*)(
    const VkInstanceCreateInfo* pCreateInfo,
    const void* pAllocator,
    VkInstance* pInstance);

using PFN_vkDestroyInstance = void(VKAPI_PTR*)(
    VkInstance instance,
    const void* pAllocator);

using PFN_vkEnumeratePhysicalDevices = VkResult(VKAPI_PTR*)(
    VkInstance instance,
    std::uint32_t* pPhysicalDeviceCount,
    VkPhysicalDevice* pPhysicalDevices);

using PFN_vkGetPhysicalDeviceProperties = void(VKAPI_PTR*)(
    VkPhysicalDevice physicalDevice,
    VkPhysicalDeviceProperties* pProperties);

using PFN_vkEnumerateDeviceExtensionProperties = VkResult(VKAPI_PTR*)(
    VkPhysicalDevice physicalDevice,
    const char* pLayerName,
    std::uint32_t* pPropertyCount,
    VkExtensionProperties* pProperties);

struct ScopedModule {
    HMODULE handle = nullptr;
    explicit ScopedModule(HMODULE h) noexcept : handle(h) {}
    ~ScopedModule() {
        if (handle != nullptr) {
            FreeLibrary(handle);
        }
    }
    ScopedModule(const ScopedModule&) = delete;
    ScopedModule& operator=(const ScopedModule&) = delete;
};

template <typename Fn>
Fn load_proc(HMODULE module, const char* name) noexcept {
    const FARPROC raw = GetProcAddress(module, name);
    return reinterpret_cast<Fn>(raw);
}

bool device_has_extension(
    PFN_vkEnumerateDeviceExtensionProperties enumerate_exts,
    VkPhysicalDevice device,
    const char* target_extension) {
    std::uint32_t ext_count = 0;
    const VkResult count_res = enumerate_exts(device, nullptr, &ext_count, nullptr);
    if (count_res != kVkSuccess || ext_count == 0) {
        return false;
    }

    std::vector<VkExtensionProperties> props(ext_count);
    const VkResult list_res = enumerate_exts(device, nullptr, &ext_count, props.data());
    if (list_res != kVkSuccess && list_res != kVkIncomplete) {
        return false;
    }

    for (std::uint32_t i = 0; i < ext_count; ++i) {
        props[i].extensionName[kVkMaxExtensionNameSize - 1] = '\0';
        if (std::strcmp(props[i].extensionName, target_extension) == 0) {
            return true;
        }
    }
    return false;
}

int score_device(const GpuDeviceInfo& info) noexcept {
    int score = 0;
    if (info.is_discrete) {
        score += 100;
    }
    if (info.supports_external_memory_win32) {
        score += 50;
    }
    return score;
}

} // namespace

bool VulkanBridge::probe() {
    vulkan_available_ = false;
    devices_.clear();
    last_error_.clear();

    ScopedModule vulkan_lib(LoadLibraryW(L"vulkan-1.dll"));
    if (vulkan_lib.handle == nullptr) {
        last_error_ = "vulkan-1.dll not available";
        return false;
    }

    const auto vk_create_instance = load_proc<PFN_vkCreateInstance>(vulkan_lib.handle, "vkCreateInstance");
    const auto vk_destroy_instance = load_proc<PFN_vkDestroyInstance>(vulkan_lib.handle, "vkDestroyInstance");
    const auto vk_enum_devices = load_proc<PFN_vkEnumeratePhysicalDevices>(vulkan_lib.handle, "vkEnumeratePhysicalDevices");
    const auto vk_get_props = load_proc<PFN_vkGetPhysicalDeviceProperties>(vulkan_lib.handle, "vkGetPhysicalDeviceProperties");
    const auto vk_enum_exts = load_proc<PFN_vkEnumerateDeviceExtensionProperties>(vulkan_lib.handle, "vkEnumerateDeviceExtensionProperties");

    if (vk_create_instance == nullptr ||
        vk_destroy_instance == nullptr ||
        vk_enum_devices == nullptr ||
        vk_get_props == nullptr ||
        vk_enum_exts == nullptr) {
        last_error_ = "vulkan-1.dll is missing required entry points";
        return false;
    }

    VkApplicationInfo app_info{};
    app_info.sType = kVkStructureTypeApplicationInfo;
    app_info.pApplicationName = "winxnu-gpu-host";
    app_info.applicationVersion = make_vk_version(1, 0, 0);
    app_info.pEngineName = "winxnu";
    app_info.engineVersion = make_vk_version(1, 0, 0);
    app_info.apiVersion = make_vk_version(1, 1, 0);

    VkInstanceCreateInfo create_info{};
    create_info.sType = kVkStructureTypeInstanceCreateInfo;
    create_info.pApplicationInfo = &app_info;

    VkInstance instance = nullptr;
    const VkResult create_res = vk_create_instance(&create_info, nullptr, &instance);
    if (create_res != kVkSuccess || instance == nullptr) {
        last_error_ = "vkCreateInstance failed with VkResult=" + std::to_string(create_res);
        return false;
    }

    std::uint32_t device_count = 0;
    const VkResult count_res = vk_enum_devices(instance, &device_count, nullptr);
    if (count_res != kVkSuccess) {
        vk_destroy_instance(instance, nullptr);
        last_error_ = "vkEnumeratePhysicalDevices(count) failed with VkResult=" + std::to_string(count_res);
        return false;
    }

    if (device_count > 0) {
        std::vector<VkPhysicalDevice> phys_devices(device_count, nullptr);
        const VkResult list_res = vk_enum_devices(instance, &device_count, phys_devices.data());
        if (list_res == kVkSuccess || list_res == kVkIncomplete) {
            devices_.reserve(device_count);
            for (std::uint32_t i = 0; i < device_count; ++i) {
                VkPhysicalDeviceProperties props{};
                vk_get_props(phys_devices[i], &props);

                GpuDeviceInfo info{};
                props.deviceName[kVkMaxPhysicalDeviceNameSize - 1] = '\0';
                std::strncpy(info.name, props.deviceName, sizeof(info.name) - 1);
                info.name[sizeof(info.name) - 1] = '\0';
                info.vendor_id = props.vendorID;
                info.device_id = props.deviceID;
                info.api_version_major = vk_version_major(props.apiVersion);
                info.api_version_minor = vk_version_minor(props.apiVersion);
                info.api_version_patch = vk_version_patch(props.apiVersion);
                info.is_discrete = (props.deviceType == kVkPhysicalDeviceTypeDiscreteGpu);
                info.supports_external_memory_win32 =
                    device_has_extension(vk_enum_exts, phys_devices[i], "VK_KHR_external_memory_win32");

                devices_.push_back(info);
            }
        }
    }

    vk_destroy_instance(instance, nullptr);
    vulkan_available_ = !devices_.empty();
    if (!vulkan_available_) {
        last_error_ = "No Vulkan physical devices enumerated";
    }
    return vulkan_available_;
}

std::optional<GpuDeviceInfo> VulkanBridge::select_best_device() const {
    if (devices_.empty()) {
        return std::nullopt;
    }

    auto best = std::max_element(
        devices_.begin(),
        devices_.end(),
        [](const GpuDeviceInfo& a, const GpuDeviceInfo& b) {
            return score_device(a) < score_device(b);
        });
    return *best;
}

SurfaceSubmitResult VulkanBridge::submit_surface_frame(const SurfaceFrameDesc& frame) {
    SurfaceSubmitResult result{};
    result.width = frame.width;
    result.height = frame.height;
    result.stride_bytes = frame.stride_bytes;

    const std::uint32_t min_stride = frame.width * 4U;
    if (frame.width == 0 || frame.height == 0 || frame.bgra_pixels == nullptr || frame.stride_bytes < min_stride) {
        result.accepted = false;
        result.status = "invalid BGRA surface frame descriptor";
        return result;
    }

    result.accepted = true;
    result.frame_index = ++frame_counter_;

    const auto best = select_best_device();
    if (vulkan_available_ && best.has_value() && best->supports_external_memory_win32) {
        result.used_fallback = false;
        result.status = std::string("accepted for Vulkan external memory bridge: ") + best->name;
    } else {
        result.used_fallback = true;
        result.status = "accepted via BGRA host software fallback metadata";
    }
    return result;
}

} // namespace winxnu::gpu
