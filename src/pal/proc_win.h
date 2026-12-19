#pragma once

#include "common/status.h"
#include "pal/vm_win.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace winxnu::pal {

struct SpawnProcessOptions {
    std::string executable_path;
    std::vector<std::string> args;
    std::string working_dir;
    bool suspended = false;
    bool inherit_handles = false;
};

struct SpawnedProcess {
    void* process_handle = nullptr;
    void* thread_handle = nullptr;
    std::uint32_t pid = 0;
    std::uint32_t tid = 0;

    void close() noexcept;
};

// Spawns a Windows process using CreateProcessW.
[[nodiscard]] Result<SpawnedProcess> spawn_process(const SpawnProcessOptions& opts);

// Duplicates a handle from the current process into target_process.
[[nodiscard]] Result<void*> duplicate_handle_to(void* target_process,
                                                void* source_handle,
                                                std::uint32_t desired_access = 0,
                                                bool same_access = true,
                                                bool inherit = false);

// Duplicates a handle from source_process into the current process.
[[nodiscard]] Result<void*> duplicate_handle_from(void* source_process,
                                                  void* source_handle,
                                                  std::uint32_t desired_access = 0,
                                                  bool same_access = true,
                                                  bool inherit = false);

// Replays the parent's VMA table into a suspended child process:
//   - Anonymous VMAs are allocated via VirtualAllocEx and copied page-by-page.
//   - Section VMAs are mapped via MapViewOfFile3 (if section_handle is valid).
[[nodiscard]] Status fork_snapshot_vmas(void* child_process, const std::vector<VmaEntry>& parent_vmas);

} // namespace winxnu::pal
