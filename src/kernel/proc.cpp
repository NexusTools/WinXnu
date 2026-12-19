// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/proc.h"

#include "kernel/signals.h"
#include "pal/proc_win.h"
#include "pal/shm_win.h"

#include <algorithm>
#include <chrono>
#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace winxnu::kernel {

namespace {

std::uint64_t now_ns() noexcept {
    const auto tp = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(tp).count());
}

void copy_cstr(char* dst, std::size_t cap, std::string_view src) noexcept {
    if (dst == nullptr || cap == 0) {
        return;
    }
    const std::size_t n = std::min(cap - 1, src.size());
    if (n > 0) {
        std::memcpy(dst, src.data(), n);
    }
    dst[n] = '\0';
}

int make_wait_status(int exit_code, int exit_signal) noexcept {
    if (exit_signal != 0) {
        return exit_signal & 0x7F;
    }
    return (exit_code & 0xFF) << 8;
}

} // namespace

ProcSubsystem::ProcSubsystem(KernelContext* ctx) : ctx_(ctx) {}

ProcSubsystem::~ProcSubsystem() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& [pid, rec] : procs_) {
        (void)pid;
        if (rec.owns_handle && rec.process_handle != nullptr) {
            ::CloseHandle(static_cast<HANDLE>(rec.process_handle));
            rec.process_handle = nullptr;
        }
    }
    procs_.clear();
}

std::uint32_t ProcSubsystem::alloc_pid() noexcept {
    if (ctx_ != nullptr && ctx_->shm != nullptr && ctx_->shm->is_open()) {
        pal::ShmHeader* hdr = ctx_->shm->header();
        if (hdr != nullptr) {
            const std::uint32_t pid = hdr->next_guest_pid.fetch_add(1, std::memory_order_relaxed);
            if (pid != 0) {
                return pid;
            }
            return hdr->next_guest_pid.fetch_add(1, std::memory_order_relaxed);
        }
    }
    std::lock_guard<std::mutex> lock(mutex_);
    return local_next_pid_++;
}

SysResult ProcSubsystem::register_process(std::uint32_t guest_pid,
                                          std::uint32_t parent_guest_pid,
                                          std::uint32_t win_pid,
                                          std::string_view name,
                                          std::string_view path,
                                          void* process_handle,
                                          bool owns_handle) {
    if (guest_pid == 0) {
        return {0, 0, darwin::EINVAL_};
    }

    ProcRecord rec;
    rec.guest_pid = guest_pid;
    rec.parent_guest_pid = parent_guest_pid;
    rec.win_pid = win_pid;
    rec.uid = ctx_ != nullptr ? ctx_->uid : 501u;
    rec.gid = ctx_ != nullptr ? ctx_->gid : 20u;
    rec.pgid = guest_pid;
    rec.process_handle = process_handle;
    rec.owns_handle = owns_handle;
    rec.name.assign(name);
    rec.path.assign(path);
    rec.start_time_ns = now_ns();

    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = procs_.find(guest_pid);
        if (it != procs_.end() && it->second.owns_handle && it->second.process_handle != nullptr) {
            ::CloseHandle(static_cast<HANDLE>(it->second.process_handle));
        }
        procs_[guest_pid] = std::move(rec);
    }

    if (ctx_ != nullptr && ctx_->shm != nullptr && ctx_->shm->is_open()) {
        pal::ShmHeader* hdr = ctx_->shm->header();
        if (hdr != nullptr) {
            for (std::size_t i = 0; i < pal::kShmMaxProcs; ++i) {
                auto& slot = hdr->procs[i];
                std::uint32_t expected = 0;
                if (slot.state.compare_exchange_strong(expected, 1u, std::memory_order_acq_rel)) {
                    slot.win_pid = win_pid;
                    slot.guest_pid = guest_pid;
                    slot.parent_guest_pid = parent_guest_pid;
                    slot.flags = 0;
                    slot.reserved = 0;
                    slot.start_time_ns = now_ns();
                    copy_cstr(slot.name, sizeof(slot.name), name);
                    break;
                }
            }
        }
    }

    return {guest_pid, 0, 0};
}

void ProcSubsystem::unregister_process(std::uint32_t guest_pid) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = procs_.find(guest_pid);
        if (it != procs_.end()) {
            if (it->second.owns_handle && it->second.process_handle != nullptr) {
                ::CloseHandle(static_cast<HANDLE>(it->second.process_handle));
            }
            procs_.erase(it);
        }
    }

    if (ctx_ != nullptr && ctx_->shm != nullptr && ctx_->shm->is_open()) {
        pal::ShmHeader* hdr = ctx_->shm->header();
        if (hdr != nullptr) {
            for (std::size_t i = 0; i < pal::kShmMaxProcs; ++i) {
                auto& slot = hdr->procs[i];
                if (slot.state.load(std::memory_order_acquire) == 1u &&
                    slot.guest_pid == guest_pid) {
                    slot.guest_pid = 0;
                    slot.win_pid = 0;
                    slot.state.store(0u, std::memory_order_release);
                    break;
                }
            }
        }
    }
}

void ProcSubsystem::mark_exited(std::uint32_t guest_pid, int exit_code, int exit_signal) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = procs_.find(guest_pid);
    if (it != procs_.end()) {
        it->second.exited = true;
        it->second.exit_code = exit_code;
        it->second.exit_signal = exit_signal;
    }
}

void ProcSubsystem::poll_child_exit_locked(ProcRecord& rec) {
    if (rec.exited || rec.process_handle == nullptr) {
        return;
    }
    DWORD code = 0;
    if (::GetExitCodeProcess(static_cast<HANDLE>(rec.process_handle), &code)) {
        if (code != STILL_ACTIVE) {
            rec.exited = true;
            rec.exit_code = static_cast<int>(code);
        }
    }
}

SysResult ProcSubsystem::posix_spawn(const PosixSpawnOptions& opts, std::uint32_t* out_guest_pid) {
    if (opts.executable_path.empty()) {
        return {0, 0, darwin::EINVAL_};
    }

    pal::SpawnProcessOptions win_opts;
    win_opts.executable_path = opts.executable_path;
    win_opts.args = opts.args;
    win_opts.working_dir = opts.working_dir;
    win_opts.suspended = opts.start_suspended;
    win_opts.inherit_handles = opts.inherit_handles;

    auto res = pal::spawn_process(win_opts);
    if (!res) {
        return {0, 0, darwin::errno_from_win32(res.status().os_error)};
    }

    pal::SpawnedProcess spawned = std::move(res.value());
    if (spawned.thread_handle != nullptr) {
        ::CloseHandle(static_cast<HANDLE>(spawned.thread_handle));
        spawned.thread_handle = nullptr;
    }

    const std::uint32_t gpid = alloc_pid();
    const std::uint32_t ppid = ctx_ != nullptr ? ctx_->guest_pid : 0u;

    std::string_view base_name = opts.executable_path;
    const std::size_t slash = base_name.find_last_of("/\\");
    if (slash != std::string_view::npos) {
        base_name = base_name.substr(slash + 1);
    }

    const SysResult reg = register_process(gpid,
                                           ppid,
                                           spawned.pid,
                                           base_name,
                                           opts.executable_path,
                                           spawned.process_handle,
                                           /*owns_handle=*/true);
    if (reg.err != 0) {
        if (spawned.process_handle != nullptr) {
            ::CloseHandle(static_cast<HANDLE>(spawned.process_handle));
        }
        return reg;
    }

    if (out_guest_pid != nullptr) {
        *out_guest_pid = gpid;
    }
    return {gpid, 0, 0};
}

SysResult ProcSubsystem::wait4(int pid, int* out_status, int options) {
    const bool nohang = (options & kWnohang) != 0;

    for (;;) {
        HANDLE wait_handle = nullptr;
        std::uint32_t target_pid = 0;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            bool found_any = false;

            for (auto it = procs_.begin(); it != procs_.end(); ++it) {
                ProcRecord& rec = it->second;
                if (pid > 0 && static_cast<int>(rec.guest_pid) != pid) {
                    continue;
                }
                if (pid == 0 && ctx_ != nullptr && rec.pgid != ctx_->guest_pid) {
                    continue;
                }
                found_any = true;
                poll_child_exit_locked(rec);
                if (rec.exited) {
                    const std::uint32_t reaped = rec.guest_pid;
                    if (out_status != nullptr) {
                        *out_status = make_wait_status(rec.exit_code, rec.exit_signal);
                    }
                    if (rec.owns_handle && rec.process_handle != nullptr) {
                        ::CloseHandle(static_cast<HANDLE>(rec.process_handle));
                    }
                    procs_.erase(it);
                    return {reaped, 0, 0};
                }
                if (wait_handle == nullptr && rec.process_handle != nullptr) {
                    wait_handle = static_cast<HANDLE>(rec.process_handle);
                    target_pid = rec.guest_pid;
                }
            }

            if (!found_any) {
                return {0, 0, darwin::ECHILD_};
            }
            if (nohang) {
                if (out_status != nullptr) {
                    *out_status = 0;
                }
                return {0, 0, 0};
            }
        }

        if (wait_handle != nullptr) {
            ::WaitForSingleObject(wait_handle, 100);
            (void)target_pid;
        } else {
            ::Sleep(5);
        }
    }
}

SysResult ProcSubsystem::kill(int pid, int sig) {
    if (sig < 0 || sig > 31) {
        return {0, 0, darwin::EINVAL_};
    }

    const std::uint32_t self_pid = ctx_ != nullptr ? ctx_->guest_pid : 0u;
    if (pid == 0 || (self_pid != 0 && static_cast<std::uint32_t>(pid) == self_pid)) {
        if (sig == 0) {
            return {0, 0, 0};
        }
        if (ctx_ != nullptr && ctx_->signals != nullptr) {
            return ctx_->signals->raise_signal(sig);
        }
        return {0, 0, 0};
    }

    if (pid < 0) {
        return {0, 0, darwin::ESRCH_};
    }

    HANDLE hproc = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = procs_.find(static_cast<std::uint32_t>(pid));
        if (it == procs_.end()) {
            return {0, 0, darwin::ESRCH_};
        }
        if (sig == 0) {
            return {0, 0, 0};
        }
        if (sig == darwin::SIGKILL_ || sig == darwin::SIGTERM_) {
            hproc = static_cast<HANDLE>(it->second.process_handle);
            it->second.exit_signal = sig;
        }
    }

    if (hproc != nullptr) {
        if (!::TerminateProcess(hproc, static_cast<UINT>(128 + sig))) {
            return {0, 0, darwin::errno_from_win32(::GetLastError())};
        }
    }

    return {0, 0, 0};
}

SysResult ProcSubsystem::proc_info(int callnum,
                                   int pid,
                                   std::uint32_t flavor,
                                   std::uint64_t arg,
                                   void* buffer,
                                   int buffersize) {
    (void)arg;
    if (callnum == kProcInfoListPids) {
        if (buffer == nullptr || buffersize < static_cast<int>(sizeof(std::uint32_t))) {
            return {0, 0, darwin::EINVAL_};
        }
        const auto pids = list_all_pids();
        const std::size_t max_count = static_cast<std::size_t>(buffersize) / sizeof(std::uint32_t);
        const std::size_t count = std::min(pids.size(), max_count);
        if (count > 0) {
            std::memcpy(buffer, pids.data(), count * sizeof(std::uint32_t));
        }
        return {static_cast<std::uint64_t>(count * sizeof(std::uint32_t)), 0, 0};
    }

    if (callnum == kProcInfoPidInfo) {
        const std::uint32_t target = pid > 0
                                         ? static_cast<std::uint32_t>(pid)
                                         : (ctx_ != nullptr ? ctx_->guest_pid : 0u);
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = procs_.find(target);
        if (it == procs_.end()) {
            return {0, 0, darwin::ESRCH_};
        }
        const ProcRecord& rec = it->second;

        if (flavor == kProcPidTBsdInfo) {
            if (buffer == nullptr || buffersize < static_cast<int>(sizeof(ProcBsdInfo))) {
                return {0, 0, darwin::EINVAL_};
            }
            ProcBsdInfo info{};
            info.pbi_status = rec.exited ? 5u : 2u; // SZOMB / SRUN
            info.pbi_pid = rec.guest_pid;
            info.pbi_ppid = rec.parent_guest_pid;
            info.pbi_uid = rec.uid;
            info.pbi_gid = rec.gid;
            info.pbi_ruid = rec.uid;
            info.pbi_rgid = rec.gid;
            info.pbi_svuid = rec.uid;
            info.pbi_svgid = rec.gid;
            info.pbi_pgid = rec.pgid;
            copy_cstr(info.pbi_comm, sizeof(info.pbi_comm), rec.name);
            copy_cstr(info.pbi_name, sizeof(info.pbi_name), rec.name);
            std::memcpy(buffer, &info, sizeof(info));
            return {sizeof(info), 0, 0};
        }

        if (flavor == kProcPidPathInfo) {
            if (buffer == nullptr || buffersize <= 0) {
                return {0, 0, darwin::EINVAL_};
            }
            copy_cstr(static_cast<char*>(buffer), static_cast<std::size_t>(buffersize), rec.path);
            const std::size_t written = std::min(rec.path.size() + 1,
                                                 static_cast<std::size_t>(buffersize));
            return {static_cast<std::uint64_t>(written), 0, 0};
        }

        return {0, 0, darwin::ENOTSUP_};
    }

    return {0, 0, darwin::ENOTSUP_};
}

void* ProcSubsystem::get_process_handle(std::uint32_t guest_pid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = procs_.find(guest_pid);
    if (it == procs_.end()) {
        return nullptr;
    }
    return it->second.process_handle;
}

std::vector<std::uint32_t> ProcSubsystem::list_all_pids() const {
    std::vector<std::uint32_t> result;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        result.reserve(procs_.size());
        for (const auto& [pid, rec] : procs_) {
            (void)rec;
            result.push_back(pid);
        }
    }

    if (ctx_ != nullptr && ctx_->shm != nullptr && ctx_->shm->is_open()) {
        const pal::ShmHeader* hdr = ctx_->shm->header();
        if (hdr != nullptr) {
            for (std::size_t i = 0; i < pal::kShmMaxProcs; ++i) {
                const auto& slot = hdr->procs[i];
                if (slot.state.load(std::memory_order_acquire) == 1u && slot.guest_pid != 0) {
                    if (std::find(result.begin(), result.end(), slot.guest_pid) == result.end()) {
                        result.push_back(slot.guest_pid);
                    }
                }
            }
        }
    }

    std::sort(result.begin(), result.end());
    return result;
}

bool ProcSubsystem::exists(std::uint32_t guest_pid) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return procs_.find(guest_pid) != procs_.end();
}

} // namespace winxnu::kernel
