// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/iosurface.h"

#include "pal/shm_win.h"

#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace winxnu::kernel {

IoSurfaceSubsystem::IoSurfaceSubsystem(KernelContext* ctx) : ctx_(ctx) {}

IoSurfaceSubsystem::~IoSurfaceSubsystem() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& [id, rec] : surfaces_) {
        (void)id;
        destroy_record(rec);
    }
    surfaces_.clear();
}

void IoSurfaceSubsystem::destroy_record(SurfaceRecord& rec) noexcept {
    if (rec.pixel_base != nullptr) {
        ::UnmapViewOfFile(rec.pixel_base);
        rec.pixel_base = nullptr;
    }
    if (rec.section_handle != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(rec.section_handle));
        rec.section_handle = nullptr;
    }
    if (rec.state != nullptr) {
        if (rec.state_from_shm && ctx_ != nullptr && ctx_->shm != nullptr && ctx_->shm->is_open()) {
            ctx_->shm->free(rec.state, sizeof(IoSurfaceStatePage));
        } else if (!rec.state_from_shm) {
            delete rec.state;
        }
        rec.state = nullptr;
    }
}

SysResult IoSurfaceSubsystem::create(const IoSurfaceCreateDesc& desc, std::uint32_t* out_id) {
    if (desc.width == 0 || desc.height == 0 || desc.bytes_per_element == 0) {
        return {0, 0, darwin::EINVAL_};
    }

    const std::uint32_t bpr =
        desc.bytes_per_row != 0 ? desc.bytes_per_row : desc.width * desc.bytes_per_element;
    const std::uint64_t alloc_size = static_cast<std::uint64_t>(bpr) * desc.height;
    if (alloc_size == 0) {
        return {0, 0, darwin::EINVAL_};
    }

    const DWORD size_hi = static_cast<DWORD>(alloc_size >> 32);
    const DWORD size_lo = static_cast<DWORD>(alloc_size & 0xFFFFFFFFu);
    HANDLE section = ::CreateFileMappingW(INVALID_HANDLE_VALUE,
                                          nullptr,
                                          PAGE_READWRITE,
                                          size_hi,
                                          size_lo,
                                          nullptr);
    if (section == nullptr) {
        return {0, 0, darwin::errno_from_win32(::GetLastError())};
    }

    void* pixel_base = ::MapViewOfFile(section, FILE_MAP_ALL_ACCESS, 0, 0, static_cast<SIZE_T>(alloc_size));
    if (pixel_base == nullptr) {
        const DWORD err = ::GetLastError();
        ::CloseHandle(section);
        return {0, 0, darwin::errno_from_win32(err)};
    }

    IoSurfaceStatePage* state = nullptr;
    bool from_shm = false;
    if (ctx_ != nullptr && ctx_->shm != nullptr && ctx_->shm->is_open()) {
        void* raw = ctx_->shm->alloc(sizeof(IoSurfaceStatePage));
        if (raw != nullptr) {
            std::memset(raw, 0, sizeof(IoSurfaceStatePage));
            state = new (raw) IoSurfaceStatePage{};
            from_shm = true;
        }
    }
    if (state == nullptr) {
        state = new IoSurfaceStatePage{};
    }

    const std::uint32_t id = next_id_.fetch_add(1, std::memory_order_relaxed);
    state->id = id;
    state->width = desc.width;
    state->height = desc.height;
    state->bytes_per_element = desc.bytes_per_element;
    state->bytes_per_row = bpr;
    state->pixel_format = desc.pixel_format;
    state->alloc_size = alloc_size;
    state->seed.store(1u, std::memory_order_release);
    state->use_count.store(1u, std::memory_order_release);
    state->lock_count.store(0u, std::memory_order_release);
    state->dxgi_shared_handle.store(0ULL, std::memory_order_release);

    SurfaceRecord rec;
    rec.id = id;
    rec.state = state;
    rec.state_from_shm = from_shm;
    rec.section_handle = section;
    rec.pixel_base = pixel_base;
    rec.alloc_size = alloc_size;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        surfaces_.emplace(id, rec);
    }

    if (out_id != nullptr) {
        *out_id = id;
    }
    return {id, 0, 0};
}

SysResult IoSurfaceSubsystem::retain(std::uint32_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = surfaces_.find(id);
    if (it == surfaces_.end() || it->second.state == nullptr) {
        return {0, 0, darwin::ENOENT_};
    }
    const std::uint32_t count = it->second.state->use_count.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    return {count, 0, 0};
}

SysResult IoSurfaceSubsystem::release(std::uint32_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = surfaces_.find(id);
    if (it == surfaces_.end() || it->second.state == nullptr) {
        return {0, 0, darwin::ENOENT_};
    }
    const std::uint32_t prev = it->second.state->use_count.fetch_sub(1u, std::memory_order_acq_rel);
    if (prev <= 1u) {
        destroy_record(it->second);
        surfaces_.erase(it);
        return {0, 0, 0};
    }
    return {prev - 1u, 0, 0};
}

SysResult IoSurfaceSubsystem::lock(std::uint32_t id,
                                   std::uint32_t options,
                                   void** out_base,
                                   std::uint32_t* out_seed) {
    (void)options;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = surfaces_.find(id);
    if (it == surfaces_.end() || it->second.state == nullptr) {
        return {0, 0, darwin::ENOENT_};
    }
    it->second.state->lock_count.fetch_add(1u, std::memory_order_acq_rel);
    if (out_base != nullptr) {
        *out_base = it->second.pixel_base;
    }
    if (out_seed != nullptr) {
        *out_seed = it->second.state->seed.load(std::memory_order_acquire);
    }
    return {it->second.state->seed.load(std::memory_order_acquire), 0, 0};
}

SysResult IoSurfaceSubsystem::unlock(std::uint32_t id,
                                     std::uint32_t options,
                                     std::uint32_t* out_seed) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = surfaces_.find(id);
    if (it == surfaces_.end() || it->second.state == nullptr) {
        return {0, 0, darwin::ENOENT_};
    }
    const std::uint32_t lc = it->second.state->lock_count.load(std::memory_order_acquire);
    if (lc > 0) {
        it->second.state->lock_count.fetch_sub(1u, std::memory_order_acq_rel);
    }
    std::uint32_t new_seed = it->second.state->seed.load(std::memory_order_acquire);
    if ((options & kIoSurfaceLockReadOnly) == 0) {
        new_seed = it->second.state->seed.fetch_add(1u, std::memory_order_acq_rel) + 1u;
    }
    if (out_seed != nullptr) {
        *out_seed = new_seed;
    }
    return {new_seed, 0, 0};
}

IoSurfaceStatePage* IoSurfaceSubsystem::get_state(std::uint32_t id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = surfaces_.find(id);
    if (it == surfaces_.end()) {
        return nullptr;
    }
    return it->second.state;
}

SysResult IoSurfaceSubsystem::set_dxgi_shared_handle(std::uint32_t id, std::uint64_t handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = surfaces_.find(id);
    if (it == surfaces_.end() || it->second.state == nullptr) {
        return {0, 0, darwin::ENOENT_};
    }
    it->second.state->dxgi_shared_handle.store(handle, std::memory_order_release);
    return {0, 0, 0};
}

SysResult IoSurfaceSubsystem::get_dxgi_shared_handle(std::uint32_t id,
                                                     std::uint64_t* out_handle) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = surfaces_.find(id);
    if (it == surfaces_.end() || it->second.state == nullptr) {
        return {0, 0, darwin::ENOENT_};
    }
    const std::uint64_t h = it->second.state->dxgi_shared_handle.load(std::memory_order_acquire);
    if (out_handle != nullptr) {
        *out_handle = h;
    }
    return {h, 0, 0};
}

} // namespace winxnu::kernel
