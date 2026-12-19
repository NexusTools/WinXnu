// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "kernel/darwin.h"
#include "kernel/kernel_ctx.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <unordered_map>

namespace winxnu::kernel {

inline constexpr std::uint32_t kIoSurfaceLockReadOnly = 0x00000001u;
inline constexpr std::uint32_t kIoSurfaceLockAvoidSync = 0x00000002u;

struct IoSurfaceCreateDesc {
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t bytes_per_element = 4;
    std::uint32_t bytes_per_row = 0; // 0 = auto (width * bytes_per_element)
    std::uint32_t pixel_format = 0x42475241u; // 'BGRA'
};

struct IoSurfaceStatePage {
    std::uint32_t id = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t bytes_per_element = 4;
    std::uint32_t bytes_per_row = 0;
    std::uint32_t pixel_format = 0;
    std::uint64_t alloc_size = 0;
    std::atomic<std::uint32_t> seed{1};
    std::atomic<std::uint32_t> use_count{1};
    std::atomic<std::uint32_t> lock_count{0};
    std::atomic<std::uint64_t> dxgi_shared_handle{0};
};

class IoSurfaceSubsystem {
public:
    explicit IoSurfaceSubsystem(KernelContext* ctx = nullptr);
    ~IoSurfaceSubsystem();

    IoSurfaceSubsystem(const IoSurfaceSubsystem&) = delete;
    IoSurfaceSubsystem& operator=(const IoSurfaceSubsystem&) = delete;

    void set_context(KernelContext* ctx) noexcept { ctx_ = ctx; }

    // Creates a new IOSurface with a state page (in ShmArena if available) and a Windows
    // Section pixel backing. Returns the surface ID.
    SysResult create(const IoSurfaceCreateDesc& desc, std::uint32_t* out_id);

    // Retains (increments use_count) or releases (decrements use_count, frees at 0).
    SysResult retain(std::uint32_t id);
    SysResult release(std::uint32_t id);

    // Locks the surface and returns the mapped pixel base pointer and current seed.
    SysResult lock(std::uint32_t id, std::uint32_t options, void** out_base, std::uint32_t* out_seed);

    // Unlocks the surface; bumps seed if not read-only.
    SysResult unlock(std::uint32_t id, std::uint32_t options, std::uint32_t* out_seed);

    // Returns a pointer to the surface's state page (or nullptr if not found).
    IoSurfaceStatePage* get_state(std::uint32_t id) const;

    // Sets/gets the DXGI shared handle slot on the surface state page.
    SysResult set_dxgi_shared_handle(std::uint32_t id, std::uint64_t handle);
    SysResult get_dxgi_shared_handle(std::uint32_t id, std::uint64_t* out_handle) const;

private:
    struct SurfaceRecord {
        std::uint32_t id = 0;
        IoSurfaceStatePage* state = nullptr;
        bool state_from_shm = false;
        void* section_handle = nullptr;
        void* pixel_base = nullptr;
        std::uint64_t alloc_size = 0;
    };

    KernelContext* ctx_ = nullptr;
    mutable std::mutex mutex_;
    std::atomic<std::uint32_t> next_id_{1};
    std::unordered_map<std::uint32_t, SurfaceRecord> surfaces_;

    void destroy_record(SurfaceRecord& rec) noexcept;
};

} // namespace winxnu::kernel
