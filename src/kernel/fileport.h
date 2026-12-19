// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace winxnu::kernel {

class IpcSubsystem;

struct FileportEntry {
    std::uint64_t id = 0;
    void* win_handle = nullptr; // duplicated Win32 HANDLE
    int orig_fd = -1;
};

class FileportRegistry {
public:
    FileportRegistry() = default;
    ~FileportRegistry();

    FileportRegistry(const FileportRegistry&) = delete;
    FileportRegistry& operator=(const FileportRegistry&) = delete;

    // Creates a Mach fileport backed by DuplicateHandle(win_handle).
    std::int32_t makeport(IpcSubsystem& ipc,
                          std::uint32_t task_id,
                          void* win_handle,
                          int orig_fd,
                          std::uint32_t* out_port_name);

    // Extracts a duplicated Win32 HANDLE from a Mach fileport.
    std::int32_t makefd(IpcSubsystem& ipc,
                        std::uint32_t task_id,
                        std::uint32_t port_name,
                        void** out_win_handle,
                        int* out_orig_fd);

    // Releases the underlying duplicated handle for a fileport ID.
    std::int32_t release(std::uint64_t fileport_id);

private:
    std::mutex mu_;
    std::uint64_t next_id_ = 1;
    std::unordered_map<std::uint64_t, FileportEntry> entries_;
};

FileportRegistry& default_fileport_registry();

} // namespace winxnu::kernel
