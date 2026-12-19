// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/bsd.h"

#include "fs_images/apfs_rw.h"
#include "kernel/dmg_vfs.h"
#include "pal/fs_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#include <winsock2.h>

#include <algorithm>
#include <cstring>
#include <span>

namespace winxnu::kernel {

namespace {

constexpr std::uint64_t kUnixEpochDelta100ns = 116444736000000000ULL;
constexpr std::uint16_t kSIfDir = 0040000;
constexpr std::uint16_t kSIfReg = 0100000;
constexpr std::uint16_t kSIfLnk = 0120000;
constexpr std::uint16_t kSIfChr = 0020000;
constexpr std::uint16_t kSIfBlk = 0060000;
constexpr std::uint16_t kSIfIFO = 0010000;
constexpr std::uint16_t kSIfSock = 0140000;

constexpr std::uint8_t kDtUnknown = 0;
constexpr std::uint8_t kDtFifo = 1;
constexpr std::uint8_t kDtChr = 2;
constexpr std::uint8_t kDtDir = 4;
constexpr std::uint8_t kDtBlk = 6;
constexpr std::uint8_t kDtReg = 8;
constexpr std::uint8_t kDtLnk = 10;
constexpr std::uint8_t kDtSock = 12;

constexpr std::uint32_t kRenameSwap = 0x00000002u;
constexpr std::uint32_t kRenameExcl = 0x00000004u;
constexpr std::uint32_t kMntRdOnly = 0x00000001u;

constexpr int kSeekSet = 0;
constexpr int kSeekCur = 1;
constexpr int kSeekEnd = 2;

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) {
        return {};
    }
    const int n = ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) {
        return {};
    }
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    ::MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), w.data(), n);
    return w;
}

std::string wide_to_utf8(const wchar_t* s, int len = -1) {
    if (s == nullptr || len == 0) {
        return {};
    }
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, s, len, nullptr, 0, nullptr, nullptr);
    if (n <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(n), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, s, len, out.data(), n, nullptr, nullptr);
    if (len == -1 && !out.empty() && out.back() == '\0') {
        out.pop_back();
    }
    return out;
}

darwin::DarwinTimespec ns_to_timespec(std::int64_t ns) noexcept {
    darwin::DarwinTimespec ts{};
    ts.tv_sec = ns / 1000000000LL;
    ts.tv_nsec = ns % 1000000000LL;
    if (ts.tv_nsec < 0) {
        ts.tv_nsec += 1000000000LL;
        ts.tv_sec -= 1;
    }
    return ts;
}

darwin::DarwinTimespec filetime_to_timespec(const FILETIME& ft) noexcept {
    ULARGE_INTEGER uli{};
    uli.LowPart = ft.dwLowDateTime;
    uli.HighPart = ft.dwHighDateTime;
    if (uli.QuadPart < kUnixEpochDelta100ns) {
        return darwin::DarwinTimespec{0, 0};
    }
    const std::uint64_t unix_100ns = uli.QuadPart - kUnixEpochDelta100ns;
    return darwin::DarwinTimespec{
        static_cast<std::int64_t>(unix_100ns / 10000000ULL),
        static_cast<std::int64_t>((unix_100ns % 10000000ULL) * 100ULL),
    };
}

int map_apfs_error(const Status& st) noexcept {
    switch (st.code) {
    case ErrorCode::Ok: return 0;
    case ErrorCode::NotFound: return darwin::ENOENT_;
    case ErrorCode::AlreadyExists: return darwin::EEXIST_;
    case ErrorCode::InvalidArgument: return darwin::EINVAL_;
    case ErrorCode::PermissionDenied: return darwin::EACCES_;
    case ErrorCode::OutOfMemory: return darwin::ENOMEM_;
    case ErrorCode::NotSupported: return darwin::ENOTSUP_;
    case ErrorCode::Timeout: return darwin::ETIMEDOUT_;
    case ErrorCode::IoError: return darwin::EIO_;
    default: return darwin::EIO_;
    }
}

void fill_apfs_stat(const fs::ApfsStatInfo& info, darwin::DarwinStat64& st) noexcept {
    std::memset(&st, 0, sizeof(st));
    st.st_dev = 1;
    st.st_ino = info.inode_id;
    st.st_nlink = static_cast<std::uint16_t>(std::min<std::uint32_t>(info.nlink, UINT16_MAX));
    st.st_uid = info.uid;
    st.st_gid = info.gid;
    std::uint16_t type_bits = kSIfReg;
    if (info.type == fs::ApfsNodeType::Directory) {
        type_bits = kSIfDir;
    } else if (info.type == fs::ApfsNodeType::Symlink) {
        type_bits = kSIfLnk;
    }
    st.st_mode = static_cast<std::uint16_t>(type_bits | (info.mode & 07777u));
    st.st_size = static_cast<std::int64_t>(info.size);
    st.st_blocks = static_cast<std::int64_t>((info.size + 511u) / 512u);
    st.st_blksize = 4096;
    st.st_atimespec = ns_to_timespec(info.atime_ns);
    st.st_mtimespec = ns_to_timespec(info.mtime_ns);
    st.st_ctimespec = ns_to_timespec(info.ctime_ns);
    st.st_birthtimespec = st.st_ctimespec;
}

void fill_win_stat(const std::wstring& wpath, darwin::DarwinStat64& st, bool& out_ok) {
    WIN32_FILE_ATTRIBUTE_DATA fad{};
    if (!::GetFileAttributesExW(wpath.c_str(), GetFileExInfoStandard, &fad)) {
        out_ok = false;
        return;
    }
    std::memset(&st, 0, sizeof(st));
    st.st_dev = 2;
    st.st_nlink = 1;
    st.st_uid = 501;
    st.st_gid = 20;
    const bool is_dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const bool is_lnk = (fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    st.st_mode = is_lnk ? (kSIfLnk | 0777u) : (is_dir ? (kSIfDir | 0755u) : (kSIfReg | 0644u));
    ULARGE_INTEGER sz{};
    sz.LowPart = fad.nFileSizeLow;
    sz.HighPart = fad.nFileSizeHigh;
    st.st_size = static_cast<std::int64_t>(sz.QuadPart);
    st.st_blocks = static_cast<std::int64_t>((sz.QuadPart + 511u) / 512u);
    st.st_blksize = 4096;
    st.st_atimespec = filetime_to_timespec(fad.ftLastAccessTime);
    st.st_mtimespec = filetime_to_timespec(fad.ftLastWriteTime);
    st.st_ctimespec = st.st_mtimespec;
    st.st_birthtimespec = filetime_to_timespec(fad.ftCreationTime);
    out_ok = true;
}

void fill_dmg_stat(const fs::VfsStat& vs, darwin::DarwinStat64& st) noexcept {
    std::memset(&st, 0, sizeof(st));
    st.st_dev = 3;
    st.st_ino = vs.inode;
    st.st_nlink = static_cast<std::uint16_t>(std::min<std::uint32_t>(vs.nlink, UINT16_MAX));
    st.st_uid = vs.uid;
    st.st_gid = vs.gid;
    std::uint16_t type_bits = kSIfReg;
    switch (vs.type) {
    case fs::VfsFileType::Directory:   type_bits = kSIfDir; break;
    case fs::VfsFileType::Symlink:     type_bits = kSIfLnk; break;
    case fs::VfsFileType::CharDevice:  type_bits = kSIfChr; break;
    case fs::VfsFileType::BlockDevice: type_bits = kSIfBlk; break;
    case fs::VfsFileType::Fifo:        type_bits = kSIfIFO; break;
    case fs::VfsFileType::Socket:      type_bits = kSIfSock; break;
    default: break;
    }
    st.st_mode = static_cast<std::uint16_t>(type_bits | (vs.mode & 07777u));
    st.st_size = static_cast<std::int64_t>(vs.size);
    st.st_blocks = static_cast<std::int64_t>((vs.size + 511u) / 512u);
    st.st_blksize = 4096;
    st.st_mtimespec = ns_to_timespec(vs.mtime_ns);
    st.st_ctimespec = ns_to_timespec(vs.ctime_ns);
    st.st_atimespec = st.st_mtimespec;
    st.st_birthtimespec = st.st_ctimespec;
}

void copy_cstr(char* dst, std::size_t dst_size, std::string_view src) noexcept {
    if (dst_size == 0) {
        return;
    }
    const std::size_t n = std::min(src.size(), dst_size - 1);
    if (n > 0) {
        std::memcpy(dst, src.data(), n);
    }
    dst[n] = '\0';
}

bool append_dirent(std::uint8_t* dst,
                   std::size_t cap,
                   std::size_t& used,
                   std::uint64_t ino,
                   std::uint8_t dtype,
                   std::string_view name) {
    const std::uint16_t namlen = static_cast<std::uint16_t>(std::min<std::size_t>(name.size(), 1023));
    const std::size_t raw_len = 21u + namlen + 1u;
    const std::uint16_t reclen = static_cast<std::uint16_t>((raw_len + 7u) & ~std::size_t{7u});
    if (used + reclen > cap) {
        return false;
    }
    std::memset(dst + used, 0, reclen);
    auto* d = reinterpret_cast<darwin::DarwinDirent*>(dst + used);
    d->d_ino = ino;
    d->d_seekoff = static_cast<std::uint64_t>(used + reclen);
    d->d_reclen = reclen;
    d->d_namlen = namlen;
    d->d_type = dtype;
    if (namlen > 0) {
        std::memcpy(d->d_name, name.data(), namlen);
    }
    d->d_name[namlen] = '\0';
    used += reclen;
    return true;
}

} // namespace

std::string BsdSubsystem::resolve_at_path(KernelContext& ctx, int dirfd, const char* path) const {
    if (path == nullptr) {
        return {};
    }
    std::string_view sv(path);
    if (!sv.empty() && sv.front() == '/') {
        return VfsRouter::normalize_path(sv, ctx.cwd);
    }
    if (dirfd == darwin::AT_FDCWD_) {
        return VfsRouter::normalize_path(sv, ctx.cwd);
    }
    auto df = get_fd(dirfd);
    if (!df) {
        return {};
    }
    return VfsRouter::normalize_path(sv, df->darwin_path);
}

VfsRoute BsdSubsystem::route_path(KernelContext& ctx, std::string_view path) const {
    if (ctx.vfs_router != nullptr) {
        return ctx.vfs_router->route(path, ctx.cwd);
    }
    VfsRouter fallback(ctx.vfs, ctx.dmg_vfs, ctx.apfs);
    return fallback.route(path, ctx.cwd);
}

void BsdSubsystem::fill_apfs_statfs(KernelContext& ctx,
                                    darwin::DarwinStatfs64& sfs,
                                    const char* mntonname) const {
    std::memset(&sfs, 0, sizeof(sfs));
    sfs.f_bsize = 4096;
    sfs.f_iosize = 65536;
    sfs.f_files = 1000000;
    sfs.f_ffree = 900000;
    sfs.f_type = 0x1A; // APFS
    sfs.f_flags = 0x0480D000u;
    copy_cstr(sfs.f_fstypename, sizeof(sfs.f_fstypename), "apfs");
    copy_cstr(sfs.f_mntonname, sizeof(sfs.f_mntonname), mntonname != nullptr ? mntonname : "/");
    copy_cstr(sfs.f_mntfromname, sizeof(sfs.f_mntfromname), "/dev/disk1s1");

    if (ctx.apfs != nullptr && ctx.apfs->is_open()) {
        auto sp = ctx.apfs->query_host_drive_space();
        if (sp.ok()) {
            sfs.f_blocks = sp.value().total_bytes / sfs.f_bsize;
            sfs.f_bfree = sp.value().free_bytes / sfs.f_bsize;
            sfs.f_bavail = sp.value().available_bytes / sfs.f_bsize;
            return;
        }
    }
    ULARGE_INTEGER avail{}, total{}, free_b{};
    if (::GetDiskFreeSpaceExW(nullptr, &avail, &total, &free_b)) {
        sfs.f_blocks = total.QuadPart / sfs.f_bsize;
        sfs.f_bfree = free_b.QuadPart / sfs.f_bsize;
        sfs.f_bavail = avail.QuadPart / sfs.f_bsize;
    }
}

void BsdSubsystem::fill_host_drive_statfs(char letter,
                                          bool read_only,
                                          std::string_view mnton,
                                          darwin::DarwinStatfs64& sfs) const {
    std::memset(&sfs, 0, sizeof(sfs));
    sfs.f_bsize = 4096;
    sfs.f_iosize = 65536;
    sfs.f_files = 1000000;
    sfs.f_ffree = 900000;
    sfs.f_type = 0x1B; // winfs
    sfs.f_flags = read_only ? kMntRdOnly : 0u;
    copy_cstr(sfs.f_fstypename, sizeof(sfs.f_fstypename), "winfs");
    copy_cstr(sfs.f_mntonname, sizeof(sfs.f_mntonname), mnton);

    std::string from;
    from.push_back(letter);
    from.append(":\\");
    copy_cstr(sfs.f_mntfromname, sizeof(sfs.f_mntfromname), from);

    const std::wstring wroot = utf8_to_wide(from);
    ULARGE_INTEGER avail{}, total{}, free_b{};
    if (::GetDiskFreeSpaceExW(wroot.c_str(), &avail, &total, &free_b)) {
        sfs.f_blocks = total.QuadPart / sfs.f_bsize;
        sfs.f_bfree = free_b.QuadPart / sfs.f_bsize;
        sfs.f_bavail = avail.QuadPart / sfs.f_bsize;
    }
}

SysResult BsdSubsystem::sys_open(KernelContext& ctx, const char* path, int flags, std::uint32_t mode) {
    return sys_openat(ctx, darwin::AT_FDCWD_, path, flags, mode);
}

SysResult BsdSubsystem::sys_openat(KernelContext& ctx,
                                   int dirfd,
                                   const char* path,
                                   int flags,
                                   std::uint32_t mode) {
    if (path == nullptr || path[0] == '\0') {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    const std::string resolved = resolve_at_path(ctx, dirfd, path);
    if (resolved.empty()) {
        return SysResult{0, 0, darwin::EBADF_};
    }
    const VfsRoute r = route_path(ctx, resolved);

    auto f = std::make_shared<OpenFile>();
    f->darwin_path = r.darwin_path;
    f->open_flags = flags;
    if (flags & darwin::O_CLOEXEC_) {
        f->fd_flags |= darwin::FD_CLOEXEC_;
    }

    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }

    if (r.kind == VfsRouteKind::WindowsRoot || r.kind == VfsRouteKind::VolumesRoot) {
        const int acc = flags & darwin::O_ACCMODE_;
        if (acc == darwin::O_WRONLY_ || acc == darwin::O_RDWR_ ||
            (flags & (darwin::O_CREAT_ | darwin::O_TRUNC_ | darwin::O_APPEND_))) {
            return SysResult{0, 0, darwin::EROFS_};
        }
        f->kind = (r.kind == VfsRouteKind::WindowsRoot) ? FdKind::WindowsRootDir : FdKind::VolumesRootDir;
        f->read_only = true;
        return SysResult{static_cast<std::uint64_t>(alloc_fd(std::move(f))), 0, 0};
    }

    if (r.kind == VfsRouteKind::SyntheticDev) {
        f->kind = FdKind::SyntheticDev;
        f->dev_name = r.dev_name;
        return SysResult{static_cast<std::uint64_t>(alloc_fd(std::move(f))), 0, 0};
    }

    if (r.kind == VfsRouteKind::Dmg) {
        if (ctx.dmg_vfs == nullptr) {
            return SysResult{0, 0, darwin::ENODEV_};
        }
        const int acc = flags & darwin::O_ACCMODE_;
        if (acc == darwin::O_WRONLY_ || acc == darwin::O_RDWR_ ||
            (flags & (darwin::O_CREAT_ | darwin::O_TRUNC_))) {
            return SysResult{0, 0, darwin::EROFS_};
        }
        fs::VfsStat vs{};
        if (!ctx.dmg_vfs->stat(r.dmg_volume, r.dmg_rel_path, vs, nullptr)) {
            return SysResult{0, 0, darwin::ENOENT_};
        }
        f->kind = (vs.type == fs::VfsFileType::Directory) ? FdKind::Directory : FdKind::DmgFile;
        f->dmg_volume = r.dmg_volume;
        f->dmg_rel_path = r.dmg_rel_path;
        return SysResult{static_cast<std::uint64_t>(alloc_fd(std::move(f))), 0, 0};
    }

    if (r.kind == VfsRouteKind::HostOverlay) {
        const int acc = flags & darwin::O_ACCMODE_;
        if (r.read_only && (acc == darwin::O_WRONLY_ || acc == darwin::O_RDWR_ ||
                            (flags & (darwin::O_CREAT_ | darwin::O_TRUNC_ | darwin::O_APPEND_)))) {
            return SysResult{0, 0, darwin::EROFS_};
        }
        const std::wstring wpath = utf8_to_wide(r.win_path);
        const DWORD attrs = ::GetFileAttributesW(wpath.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0) {
            f->kind = FdKind::Directory;
            f->win_path = r.win_path;
            f->read_only = r.read_only;
            f->drive_letter = r.drive_letter;
            return SysResult{static_cast<std::uint64_t>(alloc_fd(std::move(f))), 0, 0};
        }

        DWORD access = GENERIC_READ;
        if (acc == darwin::O_WRONLY_) {
            access = GENERIC_WRITE;
        } else if (acc == darwin::O_RDWR_) {
            access = GENERIC_READ | GENERIC_WRITE;
        }
        DWORD disp = OPEN_EXISTING;
        if (flags & darwin::O_CREAT_) {
            if (flags & darwin::O_EXCL_) {
                disp = CREATE_NEW;
            } else if (flags & darwin::O_TRUNC_) {
                disp = CREATE_ALWAYS;
            } else {
                disp = OPEN_ALWAYS;
            }
        } else if (flags & darwin::O_TRUNC_) {
            disp = TRUNCATE_EXISTING;
        }

        HANDLE h = ::CreateFileW(
            wpath.c_str(),
            access,
            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            nullptr,
            disp,
            FILE_ATTRIBUTE_NORMAL,
            nullptr);
        if (h == INVALID_HANDLE_VALUE) {
            return SysResult{0, 0, darwin::errno_from_win32(::GetLastError())};
        }
        f->kind = FdKind::HostFile;
        f->win_path = r.win_path;
        f->win_handle = h;
        f->read_only = r.read_only;
        f->drive_letter = r.drive_letter;
        return SysResult{static_cast<std::uint64_t>(alloc_fd(std::move(f))), 0, 0};
    }

    // VfsRouteKind::Apfs
    if (ctx.apfs == nullptr || !ctx.apfs->is_open()) {
        return SysResult{0, 0, darwin::ENODEV_};
    }
    auto st_res = ctx.apfs->stat(r.apfs_volume, r.apfs_path);
    if (!st_res.ok()) {
        if (flags & darwin::O_CREAT_) {
            const std::uint32_t eff_mode = (mode == 0 ? 0644u : mode) & ~ctx.umask_val;
            auto cst = ctx.apfs->create_file(r.apfs_volume, r.apfs_path, eff_mode);
            if (!cst.ok()) {
                return SysResult{0, 0, map_apfs_error(cst)};
            }
            f->kind = FdKind::ApfsFile;
        } else {
            return SysResult{0, 0, map_apfs_error(st_res.status())};
        }
    } else {
        if ((flags & darwin::O_CREAT_) && (flags & darwin::O_EXCL_)) {
            return SysResult{0, 0, darwin::EEXIST_};
        }
        if (st_res.value().type == fs::ApfsNodeType::Directory) {
            f->kind = FdKind::Directory;
        } else {
            f->kind = FdKind::ApfsFile;
            if (flags & darwin::O_TRUNC_) {
                (void)ctx.apfs->truncate(r.apfs_volume, r.apfs_path, 0);
            }
        }
    }
    f->apfs_volume = r.apfs_volume;
    f->apfs_path = r.apfs_path;
    return SysResult{static_cast<std::uint64_t>(alloc_fd(std::move(f))), 0, 0};
}

SysResult BsdSubsystem::sys_close(int fd) {
    return close_fd(fd) ? SysResult{0, 0, 0} : SysResult{0, 0, darwin::EBADF_};
}

SysResult BsdSubsystem::sys_read(KernelContext& ctx, int fd, void* buf, std::size_t count) {
    auto f = get_fd(fd);
    if (!f) {
        return SysResult{0, 0, darwin::EBADF_};
    }
    if (f->kind == FdKind::Socket) {
        return sys_recvfrom(fd, buf, count, 0, nullptr, nullptr);
    }
    if (f->kind == FdKind::PipeRead && f->pipe) {
        std::lock_guard<std::mutex> lock(f->pipe->mutex);
        const std::size_t n = std::min(count, f->pipe->data.size());
        if (n > 0) {
            std::memcpy(buf, f->pipe->data.data(), n);
            f->pipe->data.erase(f->pipe->data.begin(), f->pipe->data.begin() + static_cast<std::ptrdiff_t>(n));
        }
        return SysResult{static_cast<std::uint64_t>(n), 0, 0};
    }
    auto res = sys_pread(ctx, fd, buf, count, static_cast<std::int64_t>(f->offset));
    if (res.err == 0) {
        f->offset += res.v0;
    }
    return res;
}

SysResult BsdSubsystem::sys_write(KernelContext& ctx, int fd, const void* buf, std::size_t count) {
    auto f = get_fd(fd);
    if (!f) {
        return SysResult{0, 0, darwin::EBADF_};
    }
    if (f->kind == FdKind::Socket) {
        return sys_sendto(fd, buf, count, 0, nullptr, 0);
    }
    if (f->kind == FdKind::PipeWrite && f->pipe) {
        std::lock_guard<std::mutex> lock(f->pipe->mutex);
        if (f->pipe->read_closed) {
            return SysResult{0, 0, darwin::EPIPE_};
        }
        const auto* bytes = static_cast<const std::uint8_t*>(buf);
        f->pipe->data.insert(f->pipe->data.end(), bytes, bytes + count);
        return SysResult{static_cast<std::uint64_t>(count), 0, 0};
    }
    if (f->kind == FdKind::SyntheticDev) {
        return SysResult{static_cast<std::uint64_t>(count), 0, 0};
    }
    if ((f->open_flags & darwin::O_APPEND_) && f->kind == FdKind::ApfsFile && ctx.apfs != nullptr) {
        auto st = ctx.apfs->stat(f->apfs_volume, f->apfs_path);
        if (st.ok()) {
            f->offset = st.value().size;
        }
    }
    auto res = sys_pwrite(ctx, fd, buf, count, static_cast<std::int64_t>(f->offset));
    if (res.err == 0) {
        f->offset += res.v0;
    }
    return res;
}

SysResult BsdSubsystem::sys_pread(KernelContext& ctx, int fd, void* buf, std::size_t count, std::int64_t offset) {
    if (offset < 0) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    auto f = get_fd(fd);
    if (!f) {
        return SysResult{0, 0, darwin::EBADF_};
    }
    if (count == 0) {
        return SysResult{0, 0, 0};
    }
    if (f->kind == FdKind::SyntheticDev) {
        if (f->dev_name == "/dev/null") {
            return SysResult{0, 0, 0};
        }
        if (f->dev_name == "/dev/zero") {
            std::memset(buf, 0, count);
            return SysResult{static_cast<std::uint64_t>(count), 0, 0};
        }
        if (f->dev_name == "/dev/urandom" || f->dev_name == "/dev/random") {
            ::BCryptGenRandom(nullptr, static_cast<PUCHAR>(buf), static_cast<ULONG>(count),
                              BCRYPT_USE_SYSTEM_PREFERRED_RNG);
            return SysResult{static_cast<std::uint64_t>(count), 0, 0};
        }
        if (ctx.dmg_vfs != nullptr && f->dev_name.starts_with("/dev/")) {
            const std::size_t n = ctx.dmg_vfs->read_dev(f->dev_name, static_cast<std::uint64_t>(offset), buf, count);
            return SysResult{static_cast<std::uint64_t>(n), 0, 0};
        }
        return SysResult{0, 0, 0};
    }
    if (f->kind == FdKind::HostFile) {
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(static_cast<std::uint64_t>(offset) & 0xFFFFFFFFULL);
        ov.OffsetHigh = static_cast<DWORD>(static_cast<std::uint64_t>(offset) >> 32);
        DWORD read_bytes = 0;
        if (!::ReadFile(static_cast<HANDLE>(f->win_handle), buf, static_cast<DWORD>(count), &read_bytes, &ov)) {
            const DWORD err = ::GetLastError();
            if (err == ERROR_HANDLE_EOF) {
                return SysResult{0, 0, 0};
            }
            return SysResult{0, 0, darwin::errno_from_win32(err)};
        }
        return SysResult{static_cast<std::uint64_t>(read_bytes), 0, 0};
    }
    if (f->kind == FdKind::ApfsFile && ctx.apfs != nullptr) {
        auto res = ctx.apfs->read_at(f->apfs_volume, f->apfs_path, static_cast<std::uint64_t>(offset), count);
        if (!res.ok()) {
            return SysResult{0, 0, map_apfs_error(res.status())};
        }
        const auto& bytes = res.value();
        if (!bytes.empty()) {
            std::memcpy(buf, bytes.data(), bytes.size());
        }
        return SysResult{static_cast<std::uint64_t>(bytes.size()), 0, 0};
    }
    if (f->kind == FdKind::DmgFile && ctx.dmg_vfs != nullptr) {
        if (!f->dmg_data_loaded) {
            if (!ctx.dmg_vfs->read_file(f->dmg_volume, f->dmg_rel_path, f->dmg_cached_data, nullptr)) {
                return SysResult{0, 0, darwin::EIO_};
            }
            f->dmg_data_loaded = true;
        }
        const std::size_t off = static_cast<std::size_t>(offset);
        if (off >= f->dmg_cached_data.size()) {
            return SysResult{0, 0, 0};
        }
        const std::size_t n = std::min(count, f->dmg_cached_data.size() - off);
        std::memcpy(buf, f->dmg_cached_data.data() + off, n);
        return SysResult{static_cast<std::uint64_t>(n), 0, 0};
    }
    return SysResult{0, 0, darwin::EBADF_};
}

SysResult BsdSubsystem::sys_pwrite(KernelContext& ctx, int fd, const void* buf, std::size_t count, std::int64_t offset) {
    if (offset < 0) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    auto f = get_fd(fd);
    if (!f) {
        return SysResult{0, 0, darwin::EBADF_};
    }
    if (f->read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (f->kind == FdKind::HostFile) {
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(static_cast<std::uint64_t>(offset) & 0xFFFFFFFFULL);
        ov.OffsetHigh = static_cast<DWORD>(static_cast<std::uint64_t>(offset) >> 32);
        DWORD written = 0;
        if (!::WriteFile(static_cast<HANDLE>(f->win_handle), buf, static_cast<DWORD>(count), &written, &ov)) {
            return SysResult{0, 0, darwin::errno_from_win32(::GetLastError())};
        }
        return SysResult{static_cast<std::uint64_t>(written), 0, 0};
    }
    if (f->kind == FdKind::ApfsFile && ctx.apfs != nullptr) {
        std::span<const std::uint8_t> sp(static_cast<const std::uint8_t*>(buf), count);
        auto res = ctx.apfs->write_at(f->apfs_volume, f->apfs_path, static_cast<std::uint64_t>(offset), sp);
        if (!res.ok()) {
            return SysResult{0, 0, map_apfs_error(res.status())};
        }
        return SysResult{static_cast<std::uint64_t>(res.value()), 0, 0};
    }
    if (f->kind == FdKind::DmgFile) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    return SysResult{0, 0, darwin::EBADF_};
}

SysResult BsdSubsystem::sys_lseek(int fd, std::int64_t offset, int whence) {
    auto f = get_fd(fd);
    if (!f) {
        return SysResult{0, 0, darwin::EBADF_};
    }
    std::int64_t base = 0;
    if (whence == kSeekSet) {
        base = 0;
    } else if (whence == kSeekCur) {
        base = static_cast<std::int64_t>(f->offset);
    } else if (whence == kSeekEnd) {
        if (f->kind == FdKind::HostFile) {
            LARGE_INTEGER sz{};
            ::GetFileSizeEx(static_cast<HANDLE>(f->win_handle), &sz);
            base = sz.QuadPart;
        } else if (f->kind == FdKind::DmgFile && f->dmg_data_loaded) {
            base = static_cast<std::int64_t>(f->dmg_cached_data.size());
        } else {
            base = static_cast<std::int64_t>(f->offset);
        }
    } else {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const std::int64_t next = base + offset;
    if (next < 0) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    f->offset = static_cast<std::uint64_t>(next);
    return SysResult{static_cast<std::uint64_t>(next), 0, 0};
}

SysResult BsdSubsystem::sys_stat64(KernelContext& ctx, const char* path, darwin::DarwinStat64* st) {
    return sys_fstatat64(ctx, darwin::AT_FDCWD_, path, st, 0);
}

SysResult BsdSubsystem::sys_lstat64(KernelContext& ctx, const char* path, darwin::DarwinStat64* st) {
    return sys_fstatat64(ctx, darwin::AT_FDCWD_, path, st, darwin::AT_SYMLINK_NOFOLLOW_);
}

SysResult BsdSubsystem::sys_fstat64(KernelContext& ctx, int fd, darwin::DarwinStat64* st) {
    if (st == nullptr) {
        return SysResult{0, 0, darwin::EFAULT_};
    }
    auto f = get_fd(fd);
    if (!f) {
        return SysResult{0, 0, darwin::EBADF_};
    }
    if (f->kind == FdKind::SyntheticDev) {
        std::memset(st, 0, sizeof(*st));
        st->st_mode = kSIfChr | 0666u;
        st->st_nlink = 1;
        return SysResult{0, 0, 0};
    }
    if (f->kind == FdKind::WindowsRootDir || f->kind == FdKind::VolumesRootDir) {
        std::memset(st, 0, sizeof(*st));
        st->st_mode = kSIfDir | 0555u;
        st->st_nlink = 2;
        return SysResult{0, 0, 0};
    }
    return sys_fstatat64(ctx, darwin::AT_FDCWD_, f->darwin_path.c_str(), st, 0);
}

SysResult BsdSubsystem::sys_fstatat64(KernelContext& ctx,
                                      int dirfd,
                                      const char* path,
                                      darwin::DarwinStat64* st,
                                      int /*flags*/) {
    if (st == nullptr) {
        return SysResult{0, 0, darwin::EFAULT_};
    }
    const std::string resolved = resolve_at_path(ctx, dirfd, path);
    if (resolved.empty()) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    const VfsRoute r = route_path(ctx, resolved);

    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.kind == VfsRouteKind::WindowsRoot || r.kind == VfsRouteKind::VolumesRoot) {
        std::memset(st, 0, sizeof(*st));
        st->st_mode = kSIfDir | 0555u;
        st->st_nlink = 2;
        return SysResult{0, 0, 0};
    }
    if (r.kind == VfsRouteKind::SyntheticDev) {
        std::memset(st, 0, sizeof(*st));
        st->st_mode = (r.dev_name == "/dev") ? (kSIfDir | 0755u) : (kSIfChr | 0666u);
        st->st_nlink = 1;
        return SysResult{0, 0, 0};
    }
    if (r.kind == VfsRouteKind::HostOverlay) {
        bool ok = false;
        fill_win_stat(utf8_to_wide(r.win_path), *st, ok);
        if (ok && r.read_only) {
            st->st_mode &= static_cast<std::uint16_t>(~0222u);
        }
        return ok ? SysResult{0, 0, 0} : SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.kind == VfsRouteKind::Dmg && ctx.dmg_vfs != nullptr) {
        fs::VfsStat vs{};
        if (!ctx.dmg_vfs->stat(r.dmg_volume, r.dmg_rel_path, vs, nullptr)) {
            return SysResult{0, 0, darwin::ENOENT_};
        }
        fill_dmg_stat(vs, *st);
        return SysResult{0, 0, 0};
    }
    if (r.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr && ctx.apfs->is_open()) {
        auto res = ctx.apfs->stat(r.apfs_volume, r.apfs_path);
        if (!res.ok()) {
            return SysResult{0, 0, map_apfs_error(res.status())};
        }
        fill_apfs_stat(res.value(), *st);
        return SysResult{0, 0, 0};
    }
    return SysResult{0, 0, darwin::ENOENT_};
}

SysResult BsdSubsystem::sys_getdirentries64(KernelContext& ctx,
                                            int fd,
                                            void* buf,
                                            std::size_t nbytes,
                                            std::int64_t* basep) {
    if (buf == nullptr) {
        return SysResult{0, 0, darwin::EFAULT_};
    }
    auto f = get_fd(fd);
    if (!f || (f->kind != FdKind::Directory &&
               f->kind != FdKind::WindowsRootDir &&
               f->kind != FdKind::VolumesRootDir)) {
        return SysResult{0, 0, darwin::ENOTDIR_};
    }
    auto* dst = static_cast<std::uint8_t*>(buf);
    std::size_t used = 0;

    if (f->kind == FdKind::WindowsRootDir) {
        std::vector<std::string> names{".", ".."};
        if (ctx.vfs != nullptr) {
            for (const auto& drv : ctx.vfs->visible_drives()) {
                names.emplace_back(1, drv.letter);
            }
        }
        for (std::size_t i = static_cast<std::size_t>(f->offset); i < names.size(); ++i) {
            if (!append_dirent(dst, nbytes, used, static_cast<std::uint64_t>(i + 1), kDtDir, names[i])) {
                break;
            }
            ++f->offset;
        }
    } else if (f->kind == FdKind::VolumesRootDir) {
        std::vector<std::string> names{".", ".."};
        auto already_present = [&](std::string_view n) {
            return std::any_of(names.begin(), names.end(), [&](const std::string& e) { return e == n; });
        };
        if (ctx.dmg_vfs != nullptr) {
            for (const auto& m : ctx.dmg_vfs->list_mounts()) {
                if (!already_present(m.volume_name)) {
                    names.push_back(m.volume_name);
                }
            }
        }
        if (ctx.vfs != nullptr && ctx.vfs->drives_config().expose_in_volumes) {
            for (const auto& drv : ctx.vfs->visible_drives()) {
                const std::string dname(1, drv.letter);
                if (!already_present(dname)) {
                    names.push_back(dname);
                }
            }
        }
        for (std::size_t i = static_cast<std::size_t>(f->offset); i < names.size(); ++i) {
            if (!append_dirent(dst, nbytes, used, static_cast<std::uint64_t>(i + 1), kDtDir, names[i])) {
                break;
            }
            ++f->offset;
        }
    } else if (!f->apfs_volume.empty() && ctx.apfs != nullptr) {
        auto res = ctx.apfs->readdir(f->apfs_volume, f->apfs_path);
        if (!res.ok()) {
            return SysResult{0, 0, map_apfs_error(res.status())};
        }
        for (std::size_t i = static_cast<std::size_t>(f->offset); i < res.value().size(); ++i) {
            const auto& e = res.value()[i];
            const std::uint8_t dt = (e.type == fs::ApfsNodeType::Directory) ? kDtDir
                                  : (e.type == fs::ApfsNodeType::Symlink)   ? kDtLnk
                                                                             : kDtReg;
            if (!append_dirent(dst, nbytes, used, e.inode_id, dt, e.name)) {
                break;
            }
            ++f->offset;
        }
    } else if (!f->dmg_volume.empty() && ctx.dmg_vfs != nullptr) {
        std::vector<fs::VfsDirEntry> entries;
        if (!ctx.dmg_vfs->readdir(f->dmg_volume, f->dmg_rel_path, entries, nullptr)) {
            return SysResult{0, 0, darwin::EIO_};
        }
        for (std::size_t i = static_cast<std::size_t>(f->offset); i < entries.size(); ++i) {
            const auto& e = entries[i];
            const std::uint8_t dt = (e.type == fs::VfsFileType::Directory) ? kDtDir
                                  : (e.type == fs::VfsFileType::Symlink)   ? kDtLnk
                                                                             : kDtReg;
            if (!append_dirent(dst, nbytes, used, e.inode, dt, e.name)) {
                break;
            }
            ++f->offset;
        }
    } else if (!f->win_path.empty()) {
        std::wstring pattern = utf8_to_wide(f->win_path);
        if (!pattern.empty() && pattern.back() != L'\\') {
            pattern.push_back(L'\\');
        }
        pattern.push_back(L'*');
        WIN32_FIND_DATAW fd_data{};
        HANDLE hfind = ::FindFirstFileW(pattern.c_str(), &fd_data);
        if (hfind != INVALID_HANDLE_VALUE) {
            std::uint64_t idx = 0;
            do {
                if (idx >= f->offset) {
                    const std::string name = wide_to_utf8(fd_data.cFileName);
                    const std::uint8_t dt = (fd_data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? kDtDir : kDtReg;
                    if (!append_dirent(dst, nbytes, used, idx + 1, dt, name)) {
                        break;
                    }
                    ++f->offset;
                }
                ++idx;
            } while (::FindNextFileW(hfind, &fd_data));
            ::FindClose(hfind);
        }
    }

    if (basep != nullptr) {
        *basep = static_cast<std::int64_t>(f->offset);
    }
    return SysResult{static_cast<std::uint64_t>(used), 0, 0};
}

SysResult BsdSubsystem::sys_mkdir(KernelContext& ctx, const char* path, std::uint32_t mode) {
    if (path == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute r = route_path(ctx, path);
    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (r.kind == VfsRouteKind::HostOverlay) {
        const BOOL ok = ::CreateDirectoryW(utf8_to_wide(r.win_path).c_str(), nullptr);
        return ok ? SysResult{0, 0, 0} : SysResult{0, 0, darwin::errno_from_win32(::GetLastError())};
    }
    if (r.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        auto st = ctx.apfs->mkdir(r.apfs_volume, r.apfs_path, mode == 0 ? 0755u : mode);
        return SysResult{0, 0, map_apfs_error(st)};
    }
    return SysResult{0, 0, darwin::EROFS_};
}

SysResult BsdSubsystem::sys_rmdir(KernelContext& ctx, const char* path) {
    if (path == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute r = route_path(ctx, path);
    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (r.kind == VfsRouteKind::HostOverlay) {
        const BOOL ok = ::RemoveDirectoryW(utf8_to_wide(r.win_path).c_str());
        return ok ? SysResult{0, 0, 0} : SysResult{0, 0, darwin::errno_from_win32(::GetLastError())};
    }
    if (r.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        auto st = ctx.apfs->rmdir(r.apfs_volume, r.apfs_path);
        return SysResult{0, 0, map_apfs_error(st)};
    }
    return SysResult{0, 0, darwin::EROFS_};
}

SysResult BsdSubsystem::sys_unlink(KernelContext& ctx, const char* path) {
    if (path == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute r = route_path(ctx, path);
    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (r.kind == VfsRouteKind::HostOverlay) {
        const BOOL ok = ::DeleteFileW(utf8_to_wide(r.win_path).c_str());
        return ok ? SysResult{0, 0, 0} : SysResult{0, 0, darwin::errno_from_win32(::GetLastError())};
    }
    if (r.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        auto st = ctx.apfs->unlink(r.apfs_volume, r.apfs_path);
        return SysResult{0, 0, map_apfs_error(st)};
    }
    return SysResult{0, 0, darwin::EROFS_};
}

SysResult BsdSubsystem::sys_rename(KernelContext& ctx, const char* old_path, const char* new_path) {
    return sys_renameatx_np(ctx, darwin::AT_FDCWD_, old_path, darwin::AT_FDCWD_, new_path, 0);
}

SysResult BsdSubsystem::sys_renameatx_np(KernelContext& ctx,
                                         int from_dirfd,
                                         const char* from_path,
                                         int to_dirfd,
                                         const char* to_path,
                                         std::uint32_t flags) {
    const std::string src = resolve_at_path(ctx, from_dirfd, from_path);
    const std::string dst = resolve_at_path(ctx, to_dirfd, to_path);
    if (src.empty() || dst.empty()) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute rs = route_path(ctx, src);
    const VfsRoute rd = route_path(ctx, dst);
    if (rs.kind == VfsRouteKind::Hidden || rd.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (rs.read_only || rd.read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (rs.kind == VfsRouteKind::HostOverlay && rd.kind == VfsRouteKind::HostOverlay) {
        const DWORD mv_flags = (flags & kRenameExcl) ? 0u : MOVEFILE_REPLACE_EXISTING;
        const BOOL ok = ::MoveFileExW(utf8_to_wide(rs.win_path).c_str(), utf8_to_wide(rd.win_path).c_str(), mv_flags);
        return ok ? SysResult{0, 0, 0} : SysResult{0, 0, darwin::errno_from_win32(::GetLastError())};
    }
    if (rs.kind == VfsRouteKind::Apfs && rd.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        fs::ApfsRenameFlags af = fs::ApfsRenameFlags::None;
        if (flags & kRenameExcl) af = af | fs::ApfsRenameFlags::Excl;
        if (flags & kRenameSwap) af = af | fs::ApfsRenameFlags::Swap;
        auto st = ctx.apfs->rename(rs.apfs_volume, rs.apfs_path, rd.apfs_path, af);
        return SysResult{0, 0, map_apfs_error(st)};
    }
    return SysResult{0, 0, darwin::EXDEV_};
}

SysResult BsdSubsystem::sys_symlink(KernelContext& ctx, const char* target, const char* link_path) {
    if (target == nullptr || link_path == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute r = route_path(ctx, link_path);
    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (r.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        auto st = ctx.apfs->symlink(r.apfs_volume, target, r.apfs_path);
        return SysResult{0, 0, map_apfs_error(st)};
    }
    return SysResult{0, 0, darwin::EOPNOTSUPP_};
}

SysResult BsdSubsystem::sys_readlink(KernelContext& ctx, const char* path, char* buf, std::size_t bufsize) {
    if (path == nullptr || buf == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute r = route_path(ctx, path);
    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        auto res = ctx.apfs->readlink(r.apfs_volume, r.apfs_path);
        if (!res.ok()) {
            return SysResult{0, 0, map_apfs_error(res.status())};
        }
        const std::size_t n = std::min(bufsize, res.value().size());
        if (n > 0) {
            std::memcpy(buf, res.value().data(), n);
        }
        return SysResult{static_cast<std::uint64_t>(n), 0, 0};
    }
    if (r.kind == VfsRouteKind::Dmg && ctx.dmg_vfs != nullptr) {
        std::string target;
        if (!ctx.dmg_vfs->readlink(r.dmg_volume, r.dmg_rel_path, target, nullptr)) {
            return SysResult{0, 0, darwin::EINVAL_};
        }
        const std::size_t n = std::min(bufsize, target.size());
        if (n > 0) {
            std::memcpy(buf, target.data(), n);
        }
        return SysResult{static_cast<std::uint64_t>(n), 0, 0};
    }
    return SysResult{0, 0, darwin::EINVAL_};
}

SysResult BsdSubsystem::sys_link(KernelContext& ctx, const char* existing_path, const char* new_path) {
    if (existing_path == nullptr || new_path == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute rs = route_path(ctx, existing_path);
    const VfsRoute rd = route_path(ctx, new_path);
    if (rs.kind == VfsRouteKind::Hidden || rd.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (rd.read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (rs.kind == VfsRouteKind::Apfs && rd.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        auto st = ctx.apfs->hardlink(rs.apfs_volume, rs.apfs_path, rd.apfs_path);
        return SysResult{0, 0, map_apfs_error(st)};
    }
    if (rs.kind == VfsRouteKind::HostOverlay && rd.kind == VfsRouteKind::HostOverlay) {
        const BOOL ok = ::CreateHardLinkW(utf8_to_wide(rd.win_path).c_str(), utf8_to_wide(rs.win_path).c_str(), nullptr);
        return ok ? SysResult{0, 0, 0} : SysResult{0, 0, darwin::errno_from_win32(::GetLastError())};
    }
    return SysResult{0, 0, darwin::EXDEV_};
}

SysResult BsdSubsystem::sys_chmod(KernelContext& ctx, const char* path, std::uint32_t mode) {
    if (path == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute r = route_path(ctx, path);
    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (r.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        auto st = ctx.apfs->chmod(r.apfs_volume, r.apfs_path, mode);
        return SysResult{0, 0, map_apfs_error(st)};
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_chown(KernelContext& ctx, const char* path, std::uint32_t uid, std::uint32_t gid) {
    if (path == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute r = route_path(ctx, path);
    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (r.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        auto st = ctx.apfs->chown(r.apfs_volume, r.apfs_path, uid, gid);
        return SysResult{0, 0, map_apfs_error(st)};
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_ftruncate(KernelContext& ctx, int fd, std::int64_t length) {
    if (length < 0) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    auto f = get_fd(fd);
    if (!f) {
        return SysResult{0, 0, darwin::EBADF_};
    }
    if (f->read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (f->kind == FdKind::ApfsFile && ctx.apfs != nullptr) {
        auto st = ctx.apfs->truncate(f->apfs_volume, f->apfs_path, static_cast<std::uint64_t>(length));
        return SysResult{0, 0, map_apfs_error(st)};
    }
    if (f->kind == FdKind::HostFile) {
        LARGE_INTEGER pos{};
        pos.QuadPart = length;
        if (!::SetFilePointerEx(static_cast<HANDLE>(f->win_handle), pos, nullptr, FILE_BEGIN) ||
            !::SetEndOfFile(static_cast<HANDLE>(f->win_handle))) {
            return SysResult{0, 0, darwin::errno_from_win32(::GetLastError())};
        }
        return SysResult{0, 0, 0};
    }
    return SysResult{0, 0, darwin::EINVAL_};
}

SysResult BsdSubsystem::sys_fsync(KernelContext& ctx, int fd) {
    auto f = get_fd(fd);
    if (!f) {
        return SysResult{0, 0, darwin::EBADF_};
    }
    if (f->read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (f->kind == FdKind::HostFile) {
        ::FlushFileBuffers(static_cast<HANDLE>(f->win_handle));
        return SysResult{0, 0, 0};
    }
    if (f->kind == FdKind::ApfsFile && ctx.apfs != nullptr) {
        auto st = ctx.apfs->commit();
        return SysResult{0, 0, map_apfs_error(st)};
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_flock(int fd, int /*operation*/) {
    return get_fd(fd) ? SysResult{0, 0, 0} : SysResult{0, 0, darwin::EBADF_};
}

SysResult BsdSubsystem::sys_clonefileat(KernelContext& ctx,
                                        int src_dirfd,
                                        const char* src_path,
                                        int dst_dirfd,
                                        const char* dst_path,
                                        std::uint32_t /*flags*/) {
    const std::string src = resolve_at_path(ctx, src_dirfd, src_path);
    const std::string dst = resolve_at_path(ctx, dst_dirfd, dst_path);
    if (src.empty() || dst.empty()) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute rs = route_path(ctx, src);
    const VfsRoute rd = route_path(ctx, dst);
    if (rs.kind == VfsRouteKind::Hidden || rd.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (rd.read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (rs.kind == VfsRouteKind::Apfs && rd.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        auto st = ctx.apfs->clonefile(rs.apfs_volume, rs.apfs_path, rd.apfs_path);
        return SysResult{0, 0, map_apfs_error(st)};
    }
    if (rs.kind == VfsRouteKind::HostOverlay && rd.kind == VfsRouteKind::HostOverlay) {
        const BOOL ok = ::CopyFileW(utf8_to_wide(rs.win_path).c_str(), utf8_to_wide(rd.win_path).c_str(), TRUE);
        return ok ? SysResult{0, 0, 0} : SysResult{0, 0, darwin::errno_from_win32(::GetLastError())};
    }
    return SysResult{0, 0, darwin::EXDEV_};
}

SysResult BsdSubsystem::sys_statfs64(KernelContext& ctx, const char* path, darwin::DarwinStatfs64* sfs) {
    if (sfs == nullptr) {
        return SysResult{0, 0, darwin::EFAULT_};
    }
    const char* target = path != nullptr ? path : "/";
    const VfsRoute r = route_path(ctx, target);
    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.kind == VfsRouteKind::HostOverlay && r.drive_letter != '\0') {
        fill_host_drive_statfs(r.drive_letter, r.read_only, r.darwin_path, *sfs);
        return SysResult{0, 0, 0};
    }
    fill_apfs_statfs(ctx, *sfs, r.darwin_path.c_str());
    if (r.kind == VfsRouteKind::WindowsRoot || r.kind == VfsRouteKind::VolumesRoot ||
        r.kind == VfsRouteKind::Dmg || r.read_only) {
        sfs->f_flags |= kMntRdOnly;
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_fstatfs64(KernelContext& ctx, int fd, darwin::DarwinStatfs64* sfs) {
    if (sfs == nullptr) {
        return SysResult{0, 0, darwin::EFAULT_};
    }
    auto f = get_fd(fd);
    if (!f) {
        return SysResult{0, 0, darwin::EBADF_};
    }
    return sys_statfs64(ctx, f->darwin_path.c_str(), sfs);
}

SysResult BsdSubsystem::sys_getfsstat64(KernelContext& ctx,
                                        darwin::DarwinStatfs64* buf,
                                        int bufsize,
                                        int /*flags*/) {
    std::vector<darwin::DarwinStatfs64> entries;
    darwin::DarwinStatfs64 root_sfs{};
    fill_apfs_statfs(ctx, root_sfs, "/");
    entries.push_back(root_sfs);

    if (ctx.vfs != nullptr) {
        const std::string mount_root = ctx.vfs->drives_config().mount_root.empty()
                                           ? std::string("/Windows")
                                           : VfsRouter::normalize_path(ctx.vfs->drives_config().mount_root, "/");
        for (const auto& drv : ctx.vfs->visible_drives()) {
            darwin::DarwinStatfs64 ds{};
            std::string mnton = mount_root;
            if (mnton.back() != '/') {
                mnton.push_back('/');
            }
            mnton.push_back(drv.letter);
            fill_host_drive_statfs(drv.letter, drv.read_only, mnton, ds);
            entries.push_back(ds);
        }
    }

    if (ctx.dmg_vfs != nullptr) {
        for (const auto& m : ctx.dmg_vfs->list_mounts()) {
            darwin::DarwinStatfs64 ds{};
            fill_apfs_statfs(ctx, ds, m.mount_point.c_str());
            copy_cstr(ds.f_fstypename, sizeof(ds.f_fstypename), m.fs_type.empty() ? "apfs" : m.fs_type);
            copy_cstr(ds.f_mntfromname, sizeof(ds.f_mntfromname), m.dev_path);
            ds.f_flags |= kMntRdOnly;
            entries.push_back(ds);
        }
    }

    if (buf == nullptr) {
        return SysResult{static_cast<std::uint64_t>(entries.size()), 0, 0};
    }
    const int max_entries = bufsize / static_cast<int>(sizeof(darwin::DarwinStatfs64));
    const std::size_t to_copy = (max_entries > 0)
                                    ? std::min<std::size_t>(entries.size(), static_cast<std::size_t>(max_entries))
                                    : 0u;
    for (std::size_t i = 0; i < to_copy; ++i) {
        buf[i] = entries[i];
    }
    return SysResult{static_cast<std::uint64_t>(to_copy), 0, 0};
}

SysResult BsdSubsystem::sys_getxattr(KernelContext& ctx,
                                     const char* path,
                                     const char* name,
                                     void* value,
                                     std::size_t size,
                                     std::uint32_t /*position*/,
                                     int /*options*/) {
    if (path == nullptr || name == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute r = route_path(ctx, path);
    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        auto res = ctx.apfs->getxattr(r.apfs_volume, r.apfs_path, name);
        if (!res.ok()) {
            return SysResult{0, 0, darwin::ENOATTR_};
        }
        const auto& v = res.value();
        if (value == nullptr || size == 0) {
            return SysResult{static_cast<std::uint64_t>(v.size()), 0, 0};
        }
        if (size < v.size()) {
            return SysResult{0, 0, darwin::ERANGE_};
        }
        if (!v.empty()) {
            std::memcpy(value, v.data(), v.size());
        }
        return SysResult{static_cast<std::uint64_t>(v.size()), 0, 0};
    }
    if (r.kind == VfsRouteKind::HostOverlay) {
        auto res = pal::get_xattr(r.win_path, name);
        if (!res.ok()) {
            return SysResult{0, 0, darwin::ENOATTR_};
        }
        const auto& v = res.value();
        if (value == nullptr || size == 0) {
            return SysResult{static_cast<std::uint64_t>(v.size()), 0, 0};
        }
        if (size < v.size()) {
            return SysResult{0, 0, darwin::ERANGE_};
        }
        if (!v.empty()) {
            std::memcpy(value, v.data(), v.size());
        }
        return SysResult{static_cast<std::uint64_t>(v.size()), 0, 0};
    }
    return SysResult{0, 0, darwin::ENOATTR_};
}

SysResult BsdSubsystem::sys_setxattr(KernelContext& ctx,
                                     const char* path,
                                     const char* name,
                                     const void* value,
                                     std::size_t size,
                                     std::uint32_t /*position*/,
                                     int /*options*/) {
    if (path == nullptr || name == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute r = route_path(ctx, path);
    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (r.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        std::span<const std::uint8_t> sp(static_cast<const std::uint8_t*>(value), size);
        auto st = ctx.apfs->setxattr(r.apfs_volume, r.apfs_path, name, sp);
        return SysResult{0, 0, map_apfs_error(st)};
    }
    if (r.kind == VfsRouteKind::HostOverlay) {
        auto st = pal::set_xattr(r.win_path, name, static_cast<const std::uint8_t*>(value), size);
        return SysResult{0, 0, st.ok() ? 0 : darwin::EIO_};
    }
    return SysResult{0, 0, darwin::EROFS_};
}

SysResult BsdSubsystem::sys_listxattr(KernelContext& ctx,
                                      const char* path,
                                      char* namebuf,
                                      std::size_t size,
                                      int /*options*/) {
    if (path == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    std::vector<std::string> names;
    const VfsRoute r = route_path(ctx, path);
    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        auto res = ctx.apfs->listxattr(r.apfs_volume, r.apfs_path);
        if (!res.ok()) {
            return SysResult{0, 0, map_apfs_error(res.status())};
        }
        names = std::move(res.value());
    } else if (r.kind == VfsRouteKind::HostOverlay) {
        auto res = pal::list_xattr(r.win_path);
        if (!res.ok()) {
            return SysResult{0, 0, 0};
        }
        names = std::move(res.value());
    }
    std::size_t total = 0;
    for (const auto& n : names) {
        total += n.size() + 1;
    }
    if (namebuf == nullptr || size == 0) {
        return SysResult{static_cast<std::uint64_t>(total), 0, 0};
    }
    if (size < total) {
        return SysResult{0, 0, darwin::ERANGE_};
    }
    std::size_t off = 0;
    for (const auto& n : names) {
        std::memcpy(namebuf + off, n.c_str(), n.size() + 1);
        off += n.size() + 1;
    }
    return SysResult{static_cast<std::uint64_t>(total), 0, 0};
}

SysResult BsdSubsystem::sys_removexattr(KernelContext& ctx,
                                        const char* path,
                                        const char* name,
                                        int /*options*/) {
    if (path == nullptr || name == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute r = route_path(ctx, path);
    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if (r.read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    if (r.kind == VfsRouteKind::Apfs && ctx.apfs != nullptr) {
        auto st = ctx.apfs->removexattr(r.apfs_volume, r.apfs_path, name);
        return SysResult{0, 0, map_apfs_error(st)};
    }
    if (r.kind == VfsRouteKind::HostOverlay) {
        auto st = pal::remove_xattr(r.win_path, name);
        return SysResult{0, 0, st.ok() ? 0 : darwin::ENOATTR_};
    }
    return SysResult{0, 0, darwin::EROFS_};
}

SysResult BsdSubsystem::sys_access(KernelContext& ctx, const char* path, int mode) {
    if (path == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const VfsRoute r = route_path(ctx, path);
    if (r.kind == VfsRouteKind::Hidden) {
        return SysResult{0, 0, darwin::ENOENT_};
    }
    if ((mode & 2) != 0 && r.read_only) {
        return SysResult{0, 0, darwin::EROFS_};
    }
    darwin::DarwinStat64 st{};
    return sys_stat64(ctx, path, &st);
}

SysResult BsdSubsystem::sys_chdir(KernelContext& ctx, const char* path) {
    if (path == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const std::string normalized = VfsRouter::normalize_path(path, ctx.cwd);
    ctx.cwd = normalized;
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_pipe(int out_fds[2]) {
    if (out_fds == nullptr) {
        return SysResult{0, 0, darwin::EFAULT_};
    }
    auto pb = std::make_shared<PipeBuffer>();
    auto rf = std::make_shared<OpenFile>();
    rf->kind = FdKind::PipeRead;
    rf->open_flags = darwin::O_RDONLY_;
    rf->pipe = pb;
    auto wf = std::make_shared<OpenFile>();
    wf->kind = FdKind::PipeWrite;
    wf->open_flags = darwin::O_WRONLY_;
    wf->pipe = pb;
    out_fds[0] = alloc_fd(std::move(rf));
    out_fds[1] = alloc_fd(std::move(wf));
    return SysResult{static_cast<std::uint64_t>(out_fds[0]), static_cast<std::uint64_t>(out_fds[1]), 0};
}

SysResult BsdSubsystem::sys_dup(int old_fd) {
    const int nfd = dup_fd(old_fd, 0, false);
    return (nfd < 0) ? SysResult{0, 0, darwin::EBADF_} : SysResult{static_cast<std::uint64_t>(nfd), 0, 0};
}

SysResult BsdSubsystem::sys_dup2(int old_fd, int new_fd) {
    const int nfd = dup2_fd(old_fd, new_fd);
    return (nfd < 0) ? SysResult{0, 0, darwin::EBADF_} : SysResult{static_cast<std::uint64_t>(nfd), 0, 0};
}

SysResult BsdSubsystem::sys_fcntl(int fd, int cmd, std::uint64_t arg) {
    auto f = get_fd(fd);
    if (!f) {
        return SysResult{0, 0, darwin::EBADF_};
    }
    switch (cmd) {
    case darwin::F_DUPFD_: {
        const int nfd = dup_fd(fd, static_cast<int>(arg), false);
        return (nfd < 0) ? SysResult{0, 0, darwin::EBADF_} : SysResult{static_cast<std::uint64_t>(nfd), 0, 0};
    }
    case darwin::F_DUPFD_CLOEXEC_: {
        const int nfd = dup_fd(fd, static_cast<int>(arg), true);
        return (nfd < 0) ? SysResult{0, 0, darwin::EBADF_} : SysResult{static_cast<std::uint64_t>(nfd), 0, 0};
    }
    case darwin::F_GETFD_:
        return SysResult{static_cast<std::uint64_t>(f->fd_flags), 0, 0};
    case darwin::F_SETFD_:
        f->fd_flags = static_cast<int>(arg);
        return SysResult{0, 0, 0};
    case darwin::F_GETFL_:
        return SysResult{static_cast<std::uint64_t>(f->open_flags), 0, 0};
    case darwin::F_SETFL_:
        f->open_flags = (f->open_flags & darwin::O_ACCMODE_) | (static_cast<int>(arg) & ~darwin::O_ACCMODE_);
        return SysResult{0, 0, 0};
    case darwin::F_GETPATH_:
        if (arg != 0) {
            copy_cstr(reinterpret_cast<char*>(static_cast<std::uintptr_t>(arg)), 1024, f->darwin_path);
        }
        return SysResult{0, 0, 0};
    case darwin::F_FULLFSYNC_:
    case darwin::F_NOCACHE_:
    case darwin::F_RDAHEAD_:
        return SysResult{0, 0, 0};
    default:
        return SysResult{0, 0, 0};
    }
}

} // namespace winxnu::kernel
