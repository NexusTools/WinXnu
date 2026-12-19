// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "kernel/darwin.h"
#include "kernel/kernel_ctx.h"
#include "kernel/vfs_router.h"

namespace winxnu::kernel {

enum class FdKind : std::uint8_t {
    None = 0,
    HostFile = 1,
    ApfsFile = 2,
    DmgFile = 3,
    SyntheticDev = 4,
    PipeRead = 5,
    PipeWrite = 6,
    Socket = 7,
    Directory = 8,
    WindowsRootDir = 9,
    VolumesRootDir = 10,
};

struct PipeBuffer {
    std::mutex mutex;
    std::vector<std::uint8_t> data;
    bool read_closed = false;
    bool write_closed = false;
};

struct OpenFile {
    FdKind kind = FdKind::None;
    int open_flags = 0;
    int fd_flags = 0; // FD_CLOEXEC_
    std::uint64_t offset = 0;
    std::string darwin_path;
    std::string win_path;
    std::string apfs_volume;
    std::string apfs_path;
    std::string dmg_volume;
    std::string dmg_rel_path;
    std::string dev_name;
    void* win_handle = nullptr;              // HANDLE for HostFile
    std::uintptr_t wsa_socket = ~std::uintptr_t{0}; // SOCKET for Socket
    int sock_domain = 0;
    int sock_type = 0;
    std::shared_ptr<PipeBuffer> pipe;
    std::vector<std::uint8_t> dmg_cached_data;
    bool dmg_data_loaded = false;
    bool read_only = false;
    char drive_letter = '\0';
};

class BsdSubsystem {
public:
    BsdSubsystem();
    ~BsdSubsystem();

    BsdSubsystem(const BsdSubsystem&) = delete;
    BsdSubsystem& operator=(const BsdSubsystem&) = delete;

    // Master Darwin ARM64 BSD syscall dispatcher.
    SysResult dispatch_syscall(KernelContext& ctx,
                               std::uint32_t syscall_num,
                               const std::uint64_t args[6]);

    // FD table helpers.
    int alloc_fd(std::shared_ptr<OpenFile> file, int min_fd = 0);
    std::shared_ptr<OpenFile> get_fd(int fd) const;
    bool close_fd(int fd);
    int dup_fd(int old_fd, int min_fd = 0, bool cloexec = false);
    int dup2_fd(int old_fd, int new_fd);

    // Core process / VM / time / entropy / lifecycle syscalls (bsd.cpp).
    SysResult sys_exit(KernelContext& ctx, int status);
    SysResult sys_reboot(KernelContext& ctx, int opt, const char* msg);
    SysResult sys_getpid(KernelContext& ctx);
    SysResult sys_getppid(KernelContext& ctx);
    SysResult sys_getuid(KernelContext& ctx);
    SysResult sys_geteuid(KernelContext& ctx);
    SysResult sys_getgid(KernelContext& ctx);
    SysResult sys_getegid(KernelContext& ctx);
    SysResult sys_umask(KernelContext& ctx, std::uint32_t new_mask);
    SysResult sys_gettimeofday(darwin::DarwinTimeval* tv, void* tz);
    SysResult sys_getrlimit(int resource, darwin::DarwinRlimit* rlim);
    SysResult sys_setrlimit(int resource, const darwin::DarwinRlimit* rlim);
    SysResult sys_getentropy(void* buf, std::size_t len);
    SysResult sys_mmap(KernelContext& ctx,
                       std::uintptr_t addr,
                       std::size_t len,
                       int prot,
                       int flags,
                       int fd,
                       std::int64_t offset);
    SysResult sys_munmap(KernelContext& ctx, std::uintptr_t addr, std::size_t len);
    SysResult sys_mprotect(KernelContext& ctx, std::uintptr_t addr, std::size_t len, int prot);
    SysResult sys_madvise(std::uintptr_t addr, std::size_t len, int advice);

    // Filesystem syscalls (bsd_fs.cpp).
    SysResult sys_open(KernelContext& ctx, const char* path, int flags, std::uint32_t mode);
    SysResult sys_openat(KernelContext& ctx, int dirfd, const char* path, int flags, std::uint32_t mode);
    SysResult sys_close(int fd);
    SysResult sys_read(KernelContext& ctx, int fd, void* buf, std::size_t count);
    SysResult sys_write(KernelContext& ctx, int fd, const void* buf, std::size_t count);
    SysResult sys_pread(KernelContext& ctx, int fd, void* buf, std::size_t count, std::int64_t offset);
    SysResult sys_pwrite(KernelContext& ctx, int fd, const void* buf, std::size_t count, std::int64_t offset);
    SysResult sys_lseek(int fd, std::int64_t offset, int whence);
    SysResult sys_stat64(KernelContext& ctx, const char* path, darwin::DarwinStat64* st);
    SysResult sys_lstat64(KernelContext& ctx, const char* path, darwin::DarwinStat64* st);
    SysResult sys_fstat64(KernelContext& ctx, int fd, darwin::DarwinStat64* st);
    SysResult sys_fstatat64(KernelContext& ctx, int dirfd, const char* path, darwin::DarwinStat64* st, int flags);
    SysResult sys_getdirentries64(KernelContext& ctx, int fd, void* buf, std::size_t nbytes, std::int64_t* basep);
    SysResult sys_mkdir(KernelContext& ctx, const char* path, std::uint32_t mode);
    SysResult sys_rmdir(KernelContext& ctx, const char* path);
    SysResult sys_unlink(KernelContext& ctx, const char* path);
    SysResult sys_rename(KernelContext& ctx, const char* old_path, const char* new_path);
    SysResult sys_renameatx_np(KernelContext& ctx,
                               int from_dirfd,
                               const char* from_path,
                               int to_dirfd,
                               const char* to_path,
                               std::uint32_t flags);
    SysResult sys_symlink(KernelContext& ctx, const char* target, const char* link_path);
    SysResult sys_readlink(KernelContext& ctx, const char* path, char* buf, std::size_t bufsize);
    SysResult sys_link(KernelContext& ctx, const char* existing_path, const char* new_path);
    SysResult sys_chmod(KernelContext& ctx, const char* path, std::uint32_t mode);
    SysResult sys_chown(KernelContext& ctx, const char* path, std::uint32_t uid, std::uint32_t gid);
    SysResult sys_ftruncate(KernelContext& ctx, int fd, std::int64_t length);
    SysResult sys_fsync(KernelContext& ctx, int fd);
    SysResult sys_flock(int fd, int operation);
    SysResult sys_clonefileat(KernelContext& ctx,
                              int src_dirfd,
                              const char* src_path,
                              int dst_dirfd,
                              const char* dst_path,
                              std::uint32_t flags);
    SysResult sys_statfs64(KernelContext& ctx, const char* path, darwin::DarwinStatfs64* sfs);
    SysResult sys_fstatfs64(KernelContext& ctx, int fd, darwin::DarwinStatfs64* sfs);
    SysResult sys_getfsstat64(KernelContext& ctx, darwin::DarwinStatfs64* buf, int bufsize, int flags);
    SysResult sys_getxattr(KernelContext& ctx,
                           const char* path,
                           const char* name,
                           void* value,
                           std::size_t size,
                           std::uint32_t position,
                           int options);
    SysResult sys_setxattr(KernelContext& ctx,
                           const char* path,
                           const char* name,
                           const void* value,
                           std::size_t size,
                           std::uint32_t position,
                           int options);
    SysResult sys_listxattr(KernelContext& ctx,
                            const char* path,
                            char* namebuf,
                            std::size_t size,
                            int options);
    SysResult sys_removexattr(KernelContext& ctx, const char* path, const char* name, int options);
    SysResult sys_access(KernelContext& ctx, const char* path, int mode);
    SysResult sys_chdir(KernelContext& ctx, const char* path);
    SysResult sys_pipe(int out_fds[2]);
    SysResult sys_dup(int old_fd);
    SysResult sys_dup2(int old_fd, int new_fd);
    SysResult sys_fcntl(int fd, int cmd, std::uint64_t arg);

    // Networking syscalls (bsd_net.cpp).
    static bool ensure_winsock();
    SysResult sys_socket(int domain, int type, int protocol);
    SysResult sys_bind(KernelContext& ctx, int fd, const void* addr, std::uint32_t addrlen);
    SysResult sys_listen(int fd, int backlog);
    SysResult sys_accept(int fd, void* addr, std::uint32_t* addrlen);
    SysResult sys_connect(KernelContext& ctx, int fd, const void* addr, std::uint32_t addrlen);
    SysResult sys_sendto(int fd, const void* buf, std::size_t len, int flags, const void* dest, std::uint32_t addrlen);
    SysResult sys_recvfrom(int fd, void* buf, std::size_t len, int flags, void* src, std::uint32_t* addrlen);
    SysResult sys_shutdown(int fd, int how);
    SysResult sys_setsockopt(int fd, int level, int optname, const void* optval, std::uint32_t optlen);
    SysResult sys_getsockopt(int fd, int level, int optname, void* optval, std::uint32_t* optlen);
    SysResult sys_getsockname(int fd, void* addr, std::uint32_t* addrlen);
    SysResult sys_getpeername(int fd, void* addr, std::uint32_t* addrlen);
    SysResult sys_socketpair(int domain, int type, int protocol, int out_fds[2]);

    // Sysctl syscalls (bsd_sysctl.cpp).
    SysResult sys_sysctl(const int* name, std::uint32_t namelen, void* oldp, std::size_t* oldlenp, const void* newp, std::size_t newlen);
    SysResult sys_sysctlbyname(const char* name, void* oldp, std::size_t* oldlenp, const void* newp, std::size_t newlen);

private:
    std::string resolve_at_path(KernelContext& ctx, int dirfd, const char* path) const;
    VfsRoute route_path(KernelContext& ctx, std::string_view path) const;
    void fill_apfs_statfs(KernelContext& ctx, darwin::DarwinStatfs64& sfs, const char* mntonname) const;
    void fill_host_drive_statfs(char letter, bool read_only, std::string_view mnton, darwin::DarwinStatfs64& sfs) const;

    mutable std::mutex fd_mutex_;
    std::unordered_map<int, std::shared_ptr<OpenFile>> fds_;
    int next_fd_ = 3;
    std::unordered_map<int, darwin::DarwinRlimit> rlimits_;
};

} // namespace winxnu::kernel
