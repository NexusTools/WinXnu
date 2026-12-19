// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>

namespace winxnu::pal {
class ShmArena;
class VmSpace;
class UnifiedVfs;
class EventLoop;
class BrokerClient;
} // namespace winxnu::pal

namespace winxnu::fs {
class ApfsRwContainer;
} // namespace winxnu::fs

namespace winxnu::jit {
class Tier1Jit;
class CodeCache;
struct Arm64CpuState;
} // namespace winxnu::jit

namespace winxnu::kernel {

class IpcSubsystem;
class MigSubsystem;
class BsdSubsystem;
class VfsRouter;
class DmgVfs;
class ProcSubsystem;
class ThreadSubsystem;
class KeventSubsystem;
class SignalSubsystem;
class IoKitSubsystem;
class IoSurfaceSubsystem;
class LoaderSubsystem;

struct SysResult {
    std::uint64_t v0 = 0;
    std::uint64_t v1 = 0;
    int err = 0;
};

enum class RebootAction : std::uint32_t {
    None = 0,
    Reboot = 1,
    Halt = 2,
    RebootWithUpdate = 3,
};

using RebootCallback = std::function<void(RebootAction action, std::string_view message)>;

struct KernelContext {
    // PAL / FS / JIT
    pal::ShmArena* shm = nullptr;
    pal::VmSpace* vm = nullptr;
    pal::UnifiedVfs* vfs = nullptr;
    fs::ApfsRwContainer* apfs = nullptr;
    pal::EventLoop* event_loop = nullptr;
    pal::BrokerClient* broker = nullptr;
    jit::Tier1Jit* jit = nullptr;
    jit::CodeCache* code_cache = nullptr;

    // Kernel subsystems
    IpcSubsystem* ipc = nullptr;
    MigSubsystem* mig = nullptr;
    BsdSubsystem* bsd = nullptr;
    VfsRouter* vfs_router = nullptr;
    DmgVfs* dmg_vfs = nullptr;
    ProcSubsystem* procs = nullptr;
    ThreadSubsystem* threads = nullptr;
    KeventSubsystem* kevents = nullptr;
    SignalSubsystem* signals = nullptr;
    IoKitSubsystem* iokit = nullptr;
    IoSurfaceSubsystem* iosurface = nullptr;
    LoaderSubsystem* loader = nullptr;

    // Process identity
    std::uint32_t guest_pid = 1;
    std::uint32_t guest_ppid = 0;
    std::uint32_t uid = 501;
    std::uint32_t gid = 20;
    std::uint32_t umask_val = 0022;
    std::string cwd = "/";
    std::string exe_path;
    std::string bundle_id;

    // Lifecycle
    bool exit_requested = false;
    int exit_status = 0;
    RebootCallback on_reboot;
};

} // namespace winxnu::kernel
