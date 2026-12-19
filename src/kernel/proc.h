// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "kernel/darwin.h"
#include "kernel/kernel_ctx.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace winxnu::kernel {

// proc_info(2) call numbers and flavors (XNU bsd/sys/proc_info.h)
inline constexpr int kProcInfoListPids = 1;
inline constexpr int kProcInfoPidInfo = 2;

inline constexpr int kProcListAllPids = 1;
inline constexpr int kProcListPgrpOnly = 2;
inline constexpr int kProcListUidOnly = 4;
inline constexpr int kProcListPpidOnly = 6;

inline constexpr int kProcPidTBsdInfo = 3;
inline constexpr int kProcPidPathInfo = 11;
inline constexpr int kProcPidPathInfoMaxSize = 4096;

// wait4(2) options
inline constexpr int kWnohang = 0x00000001;
inline constexpr int kWuntraced = 0x00000002;

struct ProcBsdInfo {
    std::uint32_t pbi_flags = 0;
    std::uint32_t pbi_status = 0;
    std::uint32_t pbi_xstatus = 0;
    std::uint32_t pbi_pid = 0;
    std::uint32_t pbi_ppid = 0;
    std::uint32_t pbi_uid = 0;
    std::uint32_t pbi_gid = 0;
    std::uint32_t pbi_ruid = 0;
    std::uint32_t pbi_rgid = 0;
    std::uint32_t pbi_svuid = 0;
    std::uint32_t pbi_svgid = 0;
    std::uint32_t rfu_1 = 0;
    char pbi_comm[16]{};
    char pbi_name[32]{};
    std::uint32_t pbi_nfiles = 0;
    std::uint32_t pbi_pgid = 0;
    std::uint32_t pbi_pad = 0;
};

struct ProcRecord {
    std::uint32_t guest_pid = 0;
    std::uint32_t parent_guest_pid = 0;
    std::uint32_t win_pid = 0;
    std::uint32_t uid = 501;
    std::uint32_t gid = 20;
    std::uint32_t pgid = 0;
    void* process_handle = nullptr; // owned if spawned by us
    bool owns_handle = false;
    bool exited = false;
    int exit_code = 0;
    int exit_signal = 0;
    std::string name;
    std::string path;
    std::uint64_t start_time_ns = 0;
};

struct PosixSpawnOptions {
    std::string executable_path;
    std::vector<std::string> args;
    std::string working_dir;
    bool start_suspended = false;
    bool inherit_handles = false;
};

class ProcSubsystem {
public:
    explicit ProcSubsystem(KernelContext* ctx = nullptr);
    ~ProcSubsystem();

    ProcSubsystem(const ProcSubsystem&) = delete;
    ProcSubsystem& operator=(const ProcSubsystem&) = delete;

    void set_context(KernelContext* ctx) noexcept { ctx_ = ctx; }

    // Allocates a monotonically increasing guest PID (uses ShmArena when attached).
    std::uint32_t alloc_pid() noexcept;

    // Registers a process in the local table and (if available) ShmArena::header()->procs.
    SysResult register_process(std::uint32_t guest_pid,
                               std::uint32_t parent_guest_pid,
                               std::uint32_t win_pid,
                               std::string_view name,
                               std::string_view path,
                               void* process_handle = nullptr,
                               bool owns_handle = false);

    // Unregisters a process and frees its SHM slot.
    void unregister_process(std::uint32_t guest_pid);

    // Marks a process as exited with the given code/signal.
    void mark_exited(std::uint32_t guest_pid, int exit_code, int exit_signal = 0);

    // Spawns a child host process via CreateProcessW (pal::spawn_process) and registers it.
    SysResult posix_spawn(const PosixSpawnOptions& opts, std::uint32_t* out_guest_pid = nullptr);

    // Waits for a child process (pid == -1 for any child, pid > 0 for specific child).
    // Returns v0 = reaped guest PID (or 0 if WNOHANG and still running), and writes wait status to out_status.
    SysResult wait4(int pid, int* out_status, int options);

    // Sends a POSIX signal to a registered process.
    SysResult kill(int pid, int sig);

    // Implements Darwin proc_info(callnum, pid, flavor, arg, buffer, buffersize).
    SysResult proc_info(int callnum,
                        int pid,
                        std::uint32_t flavor,
                        std::uint64_t arg,
                        void* buffer,
                        int buffersize);

    // Looks up a native Windows process handle for a guest PID (may return nullptr).
    void* get_process_handle(std::uint32_t guest_pid) const;

    // Lists all active guest PIDs (combines local table and SHM table if attached).
    std::vector<std::uint32_t> list_all_pids() const;

    // Returns true if the given guest PID is currently registered.
    bool exists(std::uint32_t guest_pid) const;

private:
    KernelContext* ctx_ = nullptr;
    mutable std::mutex mutex_;
    std::uint32_t local_next_pid_ = 100;
    std::unordered_map<std::uint32_t, ProcRecord> procs_;

    void poll_child_exit_locked(ProcRecord& rec);
};

} // namespace winxnu::kernel
