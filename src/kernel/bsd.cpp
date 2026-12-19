// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/bsd.h"

#include "pal/vm_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <winsock2.h>

#include <cstring>

namespace winxnu::kernel {

namespace {

constexpr int kRbHalt = 0x08;
constexpr int kRbQuick = 0x04;
constexpr std::uint64_t kUnixEpochDelta100ns = 116444736000000000ULL;

std::uint32_t darwin_prot_to_vm(int prot) noexcept {
    std::uint32_t out = pal::kVmProtNone;
    if (prot & darwin::PROT_READ_) {
        out |= pal::kVmProtRead;
    }
    if (prot & darwin::PROT_WRITE_) {
        out |= pal::kVmProtWrite;
    }
    if (prot & darwin::PROT_EXEC_) {
        out |= pal::kVmProtExec;
    }
    return out;
}

} // namespace

BsdSubsystem::BsdSubsystem() {
    // Pre-populate stdin (0), stdout (1), stderr (2).
    for (int fd = 0; fd <= 2; ++fd) {
        auto f = std::make_shared<OpenFile>();
        f->kind = FdKind::SyntheticDev;
        f->dev_name = "/dev/console";
        f->darwin_path = "/dev/console";
        f->open_flags = (fd == 0) ? darwin::O_RDONLY_ : darwin::O_WRONLY_;
        fds_[fd] = std::move(f);
    }

    // Default Darwin rlimits.
    rlimits_[0] = {UINT64_MAX, UINT64_MAX}; // RLIMIT_CPU
    rlimits_[1] = {UINT64_MAX, UINT64_MAX}; // RLIMIT_FSIZE
    rlimits_[2] = {UINT64_MAX, UINT64_MAX}; // RLIMIT_DATA
    rlimits_[3] = {8ULL * 1024 * 1024, 64ULL * 1024 * 1024}; // RLIMIT_STACK
    rlimits_[4] = {0, UINT64_MAX};          // RLIMIT_CORE
    rlimits_[5] = {UINT64_MAX, UINT64_MAX}; // RLIMIT_AS
    rlimits_[8] = {10240, UINT64_MAX};      // RLIMIT_NOFILE
}

BsdSubsystem::~BsdSubsystem() {
    std::vector<int> all_fds;
    {
        std::lock_guard<std::mutex> lock(fd_mutex_);
        all_fds.reserve(fds_.size());
        for (const auto& [fd, _] : fds_) {
            all_fds.push_back(fd);
        }
    }
    for (int fd : all_fds) {
        close_fd(fd);
    }
}

int BsdSubsystem::alloc_fd(std::shared_ptr<OpenFile> file, int min_fd) {
    std::lock_guard<std::mutex> lock(fd_mutex_);
    int candidate = (min_fd > 0) ? min_fd : next_fd_;
    while (fds_.find(candidate) != fds_.end()) {
        ++candidate;
    }
    fds_[candidate] = std::move(file);
    if (candidate >= next_fd_) {
        next_fd_ = candidate + 1;
    }
    return candidate;
}

std::shared_ptr<OpenFile> BsdSubsystem::get_fd(int fd) const {
    std::lock_guard<std::mutex> lock(fd_mutex_);
    auto it = fds_.find(fd);
    if (it == fds_.end()) {
        return nullptr;
    }
    return it->second;
}

bool BsdSubsystem::close_fd(int fd) {
    std::shared_ptr<OpenFile> f;
    {
        std::lock_guard<std::mutex> lock(fd_mutex_);
        auto it = fds_.find(fd);
        if (it == fds_.end()) {
            return false;
        }
        f = std::move(it->second);
        fds_.erase(it);
        if (fd >= 3 && fd < next_fd_) {
            next_fd_ = fd;
        }
    }

    if (!f) {
        return true;
    }
    if (f.use_count() == 1) {
        if (f->kind == FdKind::HostFile && f->win_handle != nullptr) {
            ::CloseHandle(static_cast<HANDLE>(f->win_handle));
            f->win_handle = nullptr;
        } else if (f->kind == FdKind::Socket && f->wsa_socket != static_cast<std::uintptr_t>(INVALID_SOCKET)) {
            ::closesocket(static_cast<SOCKET>(f->wsa_socket));
            f->wsa_socket = static_cast<std::uintptr_t>(INVALID_SOCKET);
        } else if (f->kind == FdKind::PipeRead && f->pipe) {
            std::lock_guard<std::mutex> plock(f->pipe->mutex);
            f->pipe->read_closed = true;
        } else if (f->kind == FdKind::PipeWrite && f->pipe) {
            std::lock_guard<std::mutex> plock(f->pipe->mutex);
            f->pipe->write_closed = true;
        }
    }
    return true;
}

int BsdSubsystem::dup_fd(int old_fd, int min_fd, bool cloexec) {
    auto f = get_fd(old_fd);
    if (!f) {
        return -1;
    }
    int new_fd = alloc_fd(std::move(f), min_fd);
    if (cloexec) {
        auto nf = get_fd(new_fd);
        if (nf) {
            nf->fd_flags |= darwin::FD_CLOEXEC_;
        }
    }
    return new_fd;
}

int BsdSubsystem::dup2_fd(int old_fd, int new_fd) {
    if (old_fd < 0 || new_fd < 0) {
        return -1;
    }
    auto f = get_fd(old_fd);
    if (!f) {
        return -1;
    }
    if (old_fd == new_fd) {
        return new_fd;
    }
    close_fd(new_fd);
    std::lock_guard<std::mutex> lock(fd_mutex_);
    fds_[new_fd] = std::move(f);
    return new_fd;
}

SysResult BsdSubsystem::dispatch_syscall(KernelContext& ctx,
                                         std::uint32_t syscall_num,
                                         const std::uint64_t args[6]) {
    auto ptr = [args](std::size_t i) -> void* {
        return reinterpret_cast<void*>(static_cast<std::uintptr_t>(args[i]));
    };
    auto cstr = [args](std::size_t i) -> const char* {
        return reinterpret_cast<const char*>(static_cast<std::uintptr_t>(args[i]));
    };

    switch (syscall_num) {
    case 1:   return sys_exit(ctx, static_cast<int>(args[0]));
    case 3:   return sys_read(ctx, static_cast<int>(args[0]), ptr(1), static_cast<std::size_t>(args[2]));
    case 4:   return sys_write(ctx, static_cast<int>(args[0]), ptr(1), static_cast<std::size_t>(args[2]));
    case 5:   return sys_open(ctx, cstr(0), static_cast<int>(args[1]), static_cast<std::uint32_t>(args[2]));
    case 6:   return sys_close(static_cast<int>(args[0]));
    case 9:   return sys_link(ctx, cstr(0), cstr(1));
    case 10:  return sys_unlink(ctx, cstr(0));
    case 12:  return sys_chdir(ctx, cstr(0));
    case 15:  return sys_chmod(ctx, cstr(0), static_cast<std::uint32_t>(args[1]));
    case 16:  return sys_chown(ctx, cstr(0), static_cast<std::uint32_t>(args[1]), static_cast<std::uint32_t>(args[2]));
    case 20:  return sys_getpid(ctx);
    case 24:  return sys_getuid(ctx);
    case 25:  return sys_geteuid(ctx);
    case 29:  return sys_recvfrom(static_cast<int>(args[0]), ptr(1), static_cast<std::size_t>(args[2]),
                                  static_cast<int>(args[3]), ptr(4), static_cast<std::uint32_t*>(ptr(5)));
    case 30:  return sys_accept(static_cast<int>(args[0]), ptr(1), static_cast<std::uint32_t*>(ptr(2)));
    case 31:  return sys_getpeername(static_cast<int>(args[0]), ptr(1), static_cast<std::uint32_t*>(ptr(2)));
    case 32:  return sys_getsockname(static_cast<int>(args[0]), ptr(1), static_cast<std::uint32_t*>(ptr(2)));
    case 33:  return sys_access(ctx, cstr(0), static_cast<int>(args[1]));
    case 39:  return sys_getppid(ctx);
    case 41:  return sys_dup(static_cast<int>(args[0]));
    case 42:  return sys_pipe(static_cast<int*>(ptr(0)));
    case 43:  return sys_getegid(ctx);
    case 47:  return sys_getgid(ctx);
    case 55:  return sys_reboot(ctx, static_cast<int>(args[0]), cstr(1));
    case 57:  return sys_symlink(ctx, cstr(0), cstr(1));
    case 58:  return sys_readlink(ctx, cstr(0), static_cast<char*>(ptr(1)), static_cast<std::size_t>(args[2]));
    case 60:  return sys_umask(ctx, static_cast<std::uint32_t>(args[0]));
    case 73:  return sys_munmap(ctx, static_cast<std::uintptr_t>(args[0]), static_cast<std::size_t>(args[1]));
    case 74:  return sys_mprotect(ctx, static_cast<std::uintptr_t>(args[0]), static_cast<std::size_t>(args[1]), static_cast<int>(args[2]));
    case 75:  return sys_madvise(static_cast<std::uintptr_t>(args[0]), static_cast<std::size_t>(args[1]), static_cast<int>(args[2]));
    case 90:  return sys_dup2(static_cast<int>(args[0]), static_cast<int>(args[1]));
    case 92:  return sys_fcntl(static_cast<int>(args[0]), static_cast<int>(args[1]), args[2]);
    case 95:  return sys_fsync(ctx, static_cast<int>(args[0]));
    case 97:  return sys_socket(static_cast<int>(args[0]), static_cast<int>(args[1]), static_cast<int>(args[2]));
    case 98:  return sys_connect(ctx, static_cast<int>(args[0]), ptr(1), static_cast<std::uint32_t>(args[2]));
    case 104: return sys_bind(ctx, static_cast<int>(args[0]), ptr(1), static_cast<std::uint32_t>(args[2]));
    case 105: return sys_setsockopt(static_cast<int>(args[0]), static_cast<int>(args[1]), static_cast<int>(args[2]),
                                    ptr(3), static_cast<std::uint32_t>(args[4]));
    case 106: return sys_listen(static_cast<int>(args[0]), static_cast<int>(args[1]));
    case 116: return sys_gettimeofday(static_cast<darwin::DarwinTimeval*>(ptr(0)), ptr(1));
    case 118: return sys_getsockopt(static_cast<int>(args[0]), static_cast<int>(args[1]), static_cast<int>(args[2]),
                                    ptr(3), static_cast<std::uint32_t*>(ptr(4)));
    case 128: return sys_rename(ctx, cstr(0), cstr(1));
    case 131: return sys_flock(static_cast<int>(args[0]), static_cast<int>(args[1]));
    case 133: return sys_sendto(static_cast<int>(args[0]), ptr(1), static_cast<std::size_t>(args[2]),
                                static_cast<int>(args[3]), ptr(4), static_cast<std::uint32_t>(args[5]));
    case 134: return sys_shutdown(static_cast<int>(args[0]), static_cast<int>(args[1]));
    case 135: return sys_socketpair(static_cast<int>(args[0]), static_cast<int>(args[1]),
                                    static_cast<int>(args[2]), static_cast<int*>(ptr(3)));
    case 136: return sys_mkdir(ctx, cstr(0), static_cast<std::uint32_t>(args[1]));
    case 137: return sys_rmdir(ctx, cstr(0));
    case 153: return sys_pread(ctx, static_cast<int>(args[0]), ptr(1),
                               static_cast<std::size_t>(args[2]), static_cast<std::int64_t>(args[3]));
    case 154: return sys_pwrite(ctx, static_cast<int>(args[0]), ptr(1),
                                static_cast<std::size_t>(args[2]), static_cast<std::int64_t>(args[3]));
    case 194: return sys_getrlimit(static_cast<int>(args[0]), static_cast<darwin::DarwinRlimit*>(ptr(1)));
    case 195: return sys_setrlimit(static_cast<int>(args[0]), static_cast<const darwin::DarwinRlimit*>(ptr(1)));
    case 197: return sys_mmap(ctx, static_cast<std::uintptr_t>(args[0]), static_cast<std::size_t>(args[1]),
                              static_cast<int>(args[2]), static_cast<int>(args[3]),
                              static_cast<int>(args[4]), static_cast<std::int64_t>(args[5]));
    case 199: return sys_lseek(static_cast<int>(args[0]), static_cast<std::int64_t>(args[1]), static_cast<int>(args[2]));
    case 201: return sys_ftruncate(ctx, static_cast<int>(args[0]), static_cast<std::int64_t>(args[1]));
    case 202: return sys_sysctl(static_cast<const int*>(ptr(0)), static_cast<std::uint32_t>(args[1]),
                                ptr(2), static_cast<std::size_t*>(ptr(3)),
                                ptr(4), static_cast<std::size_t>(args[5]));
    case 234: return sys_getxattr(ctx, cstr(0), cstr(1), ptr(2), static_cast<std::size_t>(args[3]),
                                  static_cast<std::uint32_t>(args[4]), static_cast<int>(args[5]));
    case 236: return sys_setxattr(ctx, cstr(0), cstr(1), ptr(2), static_cast<std::size_t>(args[3]),
                                  static_cast<std::uint32_t>(args[4]), static_cast<int>(args[5]));
    case 238: return sys_removexattr(ctx, cstr(0), cstr(1), static_cast<int>(args[2]));
    case 240: return sys_listxattr(ctx, cstr(0), static_cast<char*>(ptr(1)),
                                   static_cast<std::size_t>(args[2]), static_cast<int>(args[3]));
    case 274: return sys_sysctlbyname(cstr(0), ptr(1), static_cast<std::size_t*>(ptr(2)),
                                      ptr(3), static_cast<std::size_t>(args[4]));
    case 338: return sys_stat64(ctx, cstr(0), static_cast<darwin::DarwinStat64*>(ptr(1)));
    case 339: return sys_fstat64(ctx, static_cast<int>(args[0]), static_cast<darwin::DarwinStat64*>(ptr(1)));
    case 340: return sys_lstat64(ctx, cstr(0), static_cast<darwin::DarwinStat64*>(ptr(1)));
    case 344: return sys_getdirentries64(ctx, static_cast<int>(args[0]), ptr(1),
                                         static_cast<std::size_t>(args[2]), static_cast<std::int64_t*>(ptr(3)));
    case 345: return sys_statfs64(ctx, cstr(0), static_cast<darwin::DarwinStatfs64*>(ptr(1)));
    case 346: return sys_fstatfs64(ctx, static_cast<int>(args[0]), static_cast<darwin::DarwinStatfs64*>(ptr(1)));
    case 347: return sys_getfsstat64(ctx, static_cast<darwin::DarwinStatfs64*>(ptr(0)),
                                     static_cast<int>(args[1]), static_cast<int>(args[2]));
    case 462: return sys_clonefileat(ctx, static_cast<int>(args[0]), cstr(1),
                                     static_cast<int>(args[2]), cstr(3), static_cast<std::uint32_t>(args[4]));
    case 463: return sys_openat(ctx, static_cast<int>(args[0]), cstr(1),
                                static_cast<int>(args[2]), static_cast<std::uint32_t>(args[3]));
    case 469: return sys_fstatat64(ctx, static_cast<int>(args[0]), cstr(1),
                                   static_cast<darwin::DarwinStat64*>(ptr(2)), static_cast<int>(args[3]));
    case 488: return sys_renameatx_np(ctx, static_cast<int>(args[0]), cstr(1),
                                      static_cast<int>(args[2]), cstr(3), static_cast<std::uint32_t>(args[4]));
    case 500: return sys_getentropy(ptr(0), static_cast<std::size_t>(args[1]));
    default:
        return SysResult{0, 0, darwin::ENOSYS_};
    }
}

SysResult BsdSubsystem::sys_exit(KernelContext& ctx, int status) {
    ctx.exit_requested = true;
    ctx.exit_status = status;
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_reboot(KernelContext& ctx, int opt, const char* msg) {
    RebootAction action = RebootAction::Reboot;
    if (opt & kRbHalt) {
        action = RebootAction::Halt;
    } else if (opt & kRbQuick) {
        action = RebootAction::RebootWithUpdate;
    }
    ctx.exit_requested = true;
    ctx.exit_status = 0;
    if (ctx.on_reboot) {
        ctx.on_reboot(action, msg != nullptr ? std::string_view(msg) : std::string_view{});
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_getpid(KernelContext& ctx) {
    return SysResult{ctx.guest_pid, 0, 0};
}

SysResult BsdSubsystem::sys_getppid(KernelContext& ctx) {
    return SysResult{ctx.guest_ppid, 0, 0};
}

SysResult BsdSubsystem::sys_getuid(KernelContext& ctx) {
    return SysResult{ctx.uid, 0, 0};
}

SysResult BsdSubsystem::sys_geteuid(KernelContext& ctx) {
    return SysResult{ctx.uid, 0, 0};
}

SysResult BsdSubsystem::sys_getgid(KernelContext& ctx) {
    return SysResult{ctx.gid, 0, 0};
}

SysResult BsdSubsystem::sys_getegid(KernelContext& ctx) {
    return SysResult{ctx.gid, 0, 0};
}

SysResult BsdSubsystem::sys_umask(KernelContext& ctx, std::uint32_t new_mask) {
    const std::uint32_t old = ctx.umask_val;
    ctx.umask_val = new_mask & 0777u;
    return SysResult{old, 0, 0};
}

SysResult BsdSubsystem::sys_gettimeofday(darwin::DarwinTimeval* tv, void* /*tz*/) {
    if (tv != nullptr) {
        FILETIME ft{};
        ::GetSystemTimePreciseAsFileTime(&ft);
        ULARGE_INTEGER uli{};
        uli.LowPart = ft.dwLowDateTime;
        uli.HighPart = ft.dwHighDateTime;
        const std::uint64_t unix_100ns = (uli.QuadPart >= kUnixEpochDelta100ns)
                                             ? (uli.QuadPart - kUnixEpochDelta100ns)
                                             : 0;
        tv->tv_sec = static_cast<std::int64_t>(unix_100ns / 10000000ULL);
        tv->tv_usec = static_cast<std::int32_t>((unix_100ns % 10000000ULL) / 10ULL);
        tv->_pad = 0;
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_getrlimit(int resource, darwin::DarwinRlimit* rlim) {
    if (rlim == nullptr) {
        return SysResult{0, 0, darwin::EFAULT_};
    }
    auto it = rlimits_.find(resource);
    if (it != rlimits_.end()) {
        *rlim = it->second;
    } else {
        rlim->rlim_cur = UINT64_MAX;
        rlim->rlim_max = UINT64_MAX;
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_setrlimit(int resource, const darwin::DarwinRlimit* rlim) {
    if (rlim == nullptr) {
        return SysResult{0, 0, darwin::EFAULT_};
    }
    rlimits_[resource] = *rlim;
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_getentropy(void* buf, std::size_t len) {
    if (buf == nullptr && len > 0) {
        return SysResult{0, 0, darwin::EFAULT_};
    }
    if (len > 256) {
        return SysResult{0, 0, darwin::EIO_};
    }
    if (len == 0) {
        return SysResult{0, 0, 0};
    }
    const NTSTATUS st = ::BCryptGenRandom(
        nullptr,
        static_cast<PUCHAR>(buf),
        static_cast<ULONG>(len),
        BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (st < 0) {
        return SysResult{0, 0, darwin::EIO_};
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_mmap(KernelContext& ctx,
                                 std::uintptr_t addr,
                                 std::size_t len,
                                 int prot,
                                 int flags,
                                 int fd,
                                 std::int64_t offset) {
    if (len == 0) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const bool is_anon = (flags & darwin::MAP_ANON_) != 0 || fd == -1;
    const std::uint32_t vm_prot = darwin_prot_to_vm(prot);

    if (ctx.vm != nullptr && ctx.vm->is_reserved()) {
        if (is_anon) {
            auto res = ctx.vm->alloc_anon(addr, len, vm_prot);
            if (!res.ok()) {
                return SysResult{0, 0, darwin::ENOMEM_};
            }
            return SysResult{static_cast<std::uint64_t>(res.value()), 0, 0};
        }
    }

    // Fallback for standalone anonymous allocations when VmSpace is not reserved.
    if (is_anon) {
        DWORD win_prot = PAGE_READWRITE;
        if (vm_prot == pal::kVmProtNone) {
            win_prot = PAGE_NOACCESS;
        } else if (vm_prot == pal::kVmProtRead) {
            win_prot = PAGE_READONLY;
        } else if (vm_prot & pal::kVmProtExec) {
            win_prot = (vm_prot & pal::kVmProtWrite) ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
        }
        void* p = ::VirtualAlloc(reinterpret_cast<void*>(addr), len, MEM_RESERVE | MEM_COMMIT, win_prot);
        if (p == nullptr) {
            return SysResult{0, 0, darwin::ENOMEM_};
        }
        return SysResult{static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)), 0, 0};
    }

    // File-backed mmap: allocate RW buffer and read the mapped range.
    auto f = get_fd(fd);
    if (!f) {
        return SysResult{0, 0, darwin::EBADF_};
    }
    void* p = ::VirtualAlloc(nullptr, len, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (p == nullptr) {
        return SysResult{0, 0, darwin::ENOMEM_};
    }
    (void)sys_pread(ctx, fd, p, len, offset);
    return SysResult{static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(p)), 0, 0};
}

SysResult BsdSubsystem::sys_munmap(KernelContext& ctx, std::uintptr_t addr, std::size_t len) {
    if (addr == 0 || len == 0) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    if (ctx.vm != nullptr && ctx.vm->is_reserved() &&
        addr >= ctx.vm->base() && addr < ctx.vm->base() + ctx.vm->size()) {
        auto st = ctx.vm->unmap(addr, len);
        return SysResult{0, 0, st.ok() ? 0 : darwin::EINVAL_};
    }
    ::VirtualFree(reinterpret_cast<void*>(addr), 0, MEM_RELEASE);
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_mprotect(KernelContext& ctx, std::uintptr_t addr, std::size_t len, int prot) {
    if (addr == 0 || len == 0) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const std::uint32_t vm_prot = darwin_prot_to_vm(prot);
    if (ctx.vm != nullptr && ctx.vm->is_reserved() &&
        addr >= ctx.vm->base() && addr < ctx.vm->base() + ctx.vm->size()) {
        auto st = ctx.vm->protect(addr, len, vm_prot);
        return SysResult{0, 0, st.ok() ? 0 : darwin::EINVAL_};
    }
    DWORD old_prot = 0;
    const BOOL ok = ::VirtualProtect(reinterpret_cast<void*>(addr), len, pal::vm_prot_to_win32(vm_prot), &old_prot);
    return SysResult{0, 0, ok ? 0 : darwin::errno_from_win32(::GetLastError())};
}

SysResult BsdSubsystem::sys_madvise(std::uintptr_t /*addr*/, std::size_t /*len*/, int /*advice*/) {
    return SysResult{0, 0, 0};
}

} // namespace winxnu::kernel
