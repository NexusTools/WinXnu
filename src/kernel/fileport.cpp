// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/fileport.h"

#include "kernel/ipc.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace winxnu::kernel {

FileportRegistry& default_fileport_registry() {
    static FileportRegistry reg;
    return reg;
}

FileportRegistry::~FileportRegistry() {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto& [id, entry] : entries_) {
        (void)id;
        if (entry.win_handle != nullptr && entry.win_handle != INVALID_HANDLE_VALUE) {
            ::CloseHandle(static_cast<HANDLE>(entry.win_handle));
            entry.win_handle = nullptr;
        }
    }
    entries_.clear();
}

std::int32_t FileportRegistry::makeport(IpcSubsystem& ipc,
                                        std::uint32_t task_id,
                                        void* win_handle,
                                        int orig_fd,
                                        std::uint32_t* out_port_name) {
    if (out_port_name == nullptr || win_handle == nullptr || win_handle == INVALID_HANDLE_VALUE) {
        return kKernInvalidArgument;
    }
    HANDLE dup = nullptr;
    const HANDLE self = ::GetCurrentProcess();
    if (!::DuplicateHandle(self,
                           static_cast<HANDLE>(win_handle),
                           self,
                           &dup,
                           0,
                           FALSE,
                           DUPLICATE_SAME_ACCESS)) {
        return kKernFailure;
    }
    std::uint64_t fp_id = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        fp_id = next_id_++;
        FileportEntry entry;
        entry.id = fp_id;
        entry.win_handle = dup;
        entry.orig_fd = orig_fd;
        entries_.emplace(fp_id, entry);
    }
    const std::int32_t rc =
        ipc.allocate_kobject_port(task_id, KernelObjKind::Fileport, fp_id, out_port_name);
    if (rc != kKernSuccess) {
        release(fp_id);
        return rc;
    }
    return kKernSuccess;
}

std::int32_t FileportRegistry::makefd(IpcSubsystem& ipc,
                                      std::uint32_t task_id,
                                      std::uint32_t port_name,
                                      void** out_win_handle,
                                      int* out_orig_fd) {
    if (out_win_handle == nullptr) {
        return kKernInvalidArgument;
    }
    KernelObjKind kind = KernelObjKind::None;
    std::uint64_t fp_id = 0;
    if (!ipc.query_kobject(task_id, port_name, &kind, &fp_id) ||
        kind != KernelObjKind::Fileport) {
        return kKernInvalidRight;
    }
    HANDLE src = nullptr;
    int fd = -1;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = entries_.find(fp_id);
        if (it == entries_.end()) {
            return kKernInvalidCapability;
        }
        src = static_cast<HANDLE>(it->second.win_handle);
        fd = it->second.orig_fd;
    }
    HANDLE dup = nullptr;
    const HANDLE self = ::GetCurrentProcess();
    if (!::DuplicateHandle(self, src, self, &dup, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        return kKernFailure;
    }
    *out_win_handle = dup;
    if (out_orig_fd != nullptr) {
        *out_orig_fd = fd;
    }
    return kKernSuccess;
}

std::int32_t FileportRegistry::release(std::uint64_t fileport_id) {
    HANDLE to_close = nullptr;
    {
        std::lock_guard<std::mutex> lock(mu_);
        auto it = entries_.find(fileport_id);
        if (it == entries_.end()) {
            return kKernInvalidArgument;
        }
        to_close = static_cast<HANDLE>(it->second.win_handle);
        entries_.erase(it);
    }
    if (to_close != nullptr && to_close != INVALID_HANDLE_VALUE) {
        ::CloseHandle(to_close);
    }
    return kKernSuccess;
}

} // namespace winxnu::kernel
