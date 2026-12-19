// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>

namespace winxnu::darwin {

// ============================================================================
// Darwin ARM64 errno values (XNU bsd/sys/errno.h)
// Suffixed with '_' to avoid colliding with MSVC/Windows CRT macros.
// ============================================================================
enum Errno : int {
  EPERM_ = 1,
  ENOENT_ = 2,
  ESRCH_ = 3,
  EINTR_ = 4,
  EIO_ = 5,
  ENXIO_ = 6,
  E2BIG_ = 7,
  ENOEXEC_ = 8,
  EBADF_ = 9,
  ECHILD_ = 10,
  EDEADLK_ = 11,
  ENOMEM_ = 12,
  EACCES_ = 13,
  EFAULT_ = 14,
  ENOTBLK_ = 15,
  EBUSY_ = 16,
  EEXIST_ = 17,
  EXDEV_ = 18,
  ENODEV_ = 19,
  ENOTDIR_ = 20,
  EISDIR_ = 21,
  EINVAL_ = 22,
  ENFILE_ = 23,
  EMFILE_ = 24,
  ENOTTY_ = 25,
  ETXTBSY_ = 26,
  EFBIG_ = 27,
  ENOSPC_ = 28,
  ESPIPE_ = 29,
  EROFS_ = 30,
  EMLINK_ = 31,
  EPIPE_ = 32,
  EDOM_ = 33,
  ERANGE_ = 34,
  EAGAIN_ = 35,
  EWOULDBLOCK_ = EAGAIN_,
  EINPROGRESS_ = 36,
  EALREADY_ = 37,
  ENOTSOCK_ = 38,
  EDESTADDRREQ_ = 39,
  EMSGSIZE_ = 40,
  EPROTOTYPE_ = 41,
  ENOPROTOOPT_ = 42,
  EPROTONOSUPPORT_ = 43,
  ESOCKTNOSUPPORT_ = 44,
  ENOTSUP_ = 45,
  EPFNOSUPPORT_ = 46,
  EAFNOSUPPORT_ = 47,
  EADDRINUSE_ = 48,
  EADDRNOTAVAIL_ = 49,
  ENETDOWN_ = 50,
  ENETUNREACH_ = 51,
  ENETRESET_ = 52,
  ECONNABORTED_ = 53,
  ECONNRESET_ = 54,
  ENOBUFS_ = 55,
  EISCONN_ = 56,
  ENOTCONN_ = 57,
  ESHUTDOWN_ = 58,
  ETOOMANYREFS_ = 59,
  ETIMEDOUT_ = 60,
  ECONNREFUSED_ = 61,
  ELOOP_ = 62,
  ENAMETOOLONG_ = 63,
  EHOSTDOWN_ = 64,
  EHOSTUNREACH_ = 65,
  ENOTEMPTY_ = 66,
  EPROCLIM_ = 67,
  EUSERS_ = 68,
  EDQUOT_ = 69,
  ESTALE_ = 70,
  EREMOTE_ = 71,
  EBADRPC_ = 72,
  ERPCMISMATCH_ = 73,
  EPROGUNAVAIL_ = 74,
  EPROGMISMATCH_ = 75,
  EPROCUNAVAIL_ = 76,
  ENOLCK_ = 77,
  ENOSYS_ = 78,
  EFTYPE_ = 79,
  EAUTH_ = 80,
  ENEEDAUTH_ = 81,
  EPWROFF_ = 82,
  EDEVERR_ = 83,
  EOVERFLOW_ = 84,
  EBADEXEC_ = 85,
  EBADARCH_ = 86,
  ESHLIBVERS_ = 87,
  EBADMACHO_ = 88,
  ECANCELED_ = 89,
  EIDRM_ = 90,
  ENOMSG_ = 91,
  EILSEQ_ = 92,
  ENOATTR_ = 93,
  EBADMSG_ = 94,
  EMULTIHOP_ = 95,
  ENODATA_ = 96,
  ENOLINK_ = 97,
  ENOSR_ = 98,
  ENOSTR_ = 99,
  EPROTO_ = 100,
  ETIME_ = 101,
  EOPNOTSUPP_ = 102,
  ENOPOLICY_ = 103,
  ENOTRECOVERABLE_ = 104,
  EOWNERDEAD_ = 105,
};

// ============================================================================
// open(2) flags (XNU bsd/sys/fcntl.h)
// ============================================================================
enum OpenFlags : int {
  O_RDONLY_ = 0x00000000,
  O_WRONLY_ = 0x00000001,
  O_RDWR_ = 0x00000002,
  O_ACCMODE_ = 0x00000003,
  O_NONBLOCK_ = 0x00000004,
  O_APPEND_ = 0x00000008,
  O_SHLOCK_ = 0x00000010,
  O_EXLOCK_ = 0x00000020,
  O_ASYNC_ = 0x00000040,
  O_SYNC_ = 0x00000080,
  O_NOFOLLOW_ = 0x00000100,
  O_CREAT_ = 0x00000200,
  O_TRUNC_ = 0x00000400,
  O_EXCL_ = 0x00000800,
  O_EVTONLY_ = 0x00008000,
  O_NOCTTY_ = 0x00020000,
  O_DIRECTORY_ = 0x00100000,
  O_SYMLINK_ = 0x00200000,
  O_DSYNC_ = 0x00400000,
  O_CLOEXEC_ = 0x01000000,
};

// ============================================================================
// *at(2) constants
// ============================================================================
inline constexpr int AT_FDCWD_ = -2;
inline constexpr int AT_EACCESS_ = 0x0010;
inline constexpr int AT_SYMLINK_NOFOLLOW_ = 0x0020;
inline constexpr int AT_SYMLINK_FOLLOW_ = 0x0040;
inline constexpr int AT_REMOVEDIR_ = 0x0080;

// ============================================================================
// mmap(2) flags and protection bits (XNU bsd/sys/mman.h)
// ============================================================================
enum ProtFlags : int {
  PROT_NONE_ = 0x00,
  PROT_READ_ = 0x01,
  PROT_WRITE_ = 0x02,
  PROT_EXEC_ = 0x04,
};

enum MapFlags : int {
  MAP_SHARED_ = 0x0001,
  MAP_PRIVATE_ = 0x0002,
  MAP_FIXED_ = 0x0010,
  MAP_RENAME_ = 0x0020,
  MAP_NORESERVE_ = 0x0040,
  MAP_NOEXTEND_ = 0x0100,
  MAP_HASSEMAPHORE_ = 0x0200,
  MAP_NOCACHE_ = 0x0400,
  MAP_JIT_ = 0x0800,
  MAP_FILE_ = 0x0000,
  MAP_ANON_ = 0x1000,
  MAP_ANONYMOUS_ = MAP_ANON_,
};

// ============================================================================
// fcntl(2) commands (XNU bsd/sys/fcntl.h)
// ============================================================================
enum FcntlCmd : int {
  F_DUPFD_ = 0,
  F_GETFD_ = 1,
  F_SETFD_ = 2,
  F_GETFL_ = 3,
  F_SETFL_ = 4,
  F_GETOWN_ = 5,
  F_SETOWN_ = 6,
  F_GETLK_ = 7,
  F_SETLK_ = 8,
  F_SETLKW_ = 9,
  F_CHKCLEAN_ = 41,
  F_PREALLOCATE_ = 42,
  F_SETSIZE_ = 43,
  F_RDADVISE_ = 44,
  F_RDAHEAD_ = 45,
  F_NOCACHE_ = 48,
  F_FULLFSYNC_ = 51,
  F_GETPATH_ = 50,
  F_DUPFD_CLOEXEC_ = 67,
  FD_CLOEXEC_ = 1,
};

// ============================================================================
// Socket constants (XNU bsd/sys/socket.h)
// ============================================================================
enum AddressFamily : int {
  AF_UNSPEC_ = 0,
  AF_UNIX_ = 1,
  AF_LOCAL_ = AF_UNIX_,
  AF_INET_ = 2,
  AF_INET6_ = 30,
};

enum SocketType : int {
  SOCK_STREAM_ = 1,
  SOCK_DGRAM_ = 2,
  SOCK_RAW_ = 3,
  SOCK_SEQPACKET_ = 5,
};

inline constexpr int SOL_SOCKET_ = 0xFFFF;
inline constexpr int SO_DEBUG_ = 0x0001;
inline constexpr int SO_ACCEPTCONN_ = 0x0002;
inline constexpr int SO_REUSEADDR_ = 0x0004;
inline constexpr int SO_KEEPALIVE_ = 0x0008;
inline constexpr int SO_DONTROUTE_ = 0x0010;
inline constexpr int SO_BROADCAST_ = 0x0020;
inline constexpr int SO_LINGER_ = 0x0080;
inline constexpr int SO_RCVBUF_ = 0x1002;
inline constexpr int SO_SNDBUF_ = 0x1001;
inline constexpr int SO_RCVTIMEO_ = 0x1006;
inline constexpr int SO_SNDTIMEO_ = 0x1005;
inline constexpr int SO_ERROR_ = 0x1007;
inline constexpr int SO_TYPE_ = 0x1008;
inline constexpr int SO_NOSIGPIPE_ = 0x1022;

// ============================================================================
// Signals (XNU bsd/sys/signal.h)
// ============================================================================
enum Signal : int {
  SIGHUP_ = 1,
  SIGINT_ = 2,
  SIGQUIT_ = 3,
  SIGILL_ = 4,
  SIGTRAP_ = 5,
  SIGABRT_ = 6,
  SIGEMT_ = 7,
  SIGFPE_ = 8,
  SIGKILL_ = 9,
  SIGBUS_ = 10,
  SIGSEGV_ = 11,
  SIGSYS_ = 12,
  SIGPIPE_ = 13,
  SIGALRM_ = 14,
  SIGTERM_ = 15,
  SIGURG_ = 16,
  SIGSTOP_ = 17,
  SIGTSTP_ = 18,
  SIGCONT_ = 19,
  SIGCHLD_ = 20,
  SIGTTIN_ = 21,
  SIGTTOU_ = 22,
  SIGIO_ = 23,
  SIGXCPU_ = 24,
  SIGXFSZ_ = 25,
  SIGVTALRM_ = 26,
  SIGPROF_ = 27,
  SIGWINCH_ = 28,
  SIGINFO_ = 29,
  SIGUSR1_ = 30,
  SIGUSR2_ = 31,
};

// ============================================================================
// Exact binary-layout ARM64 Darwin ABI structs
// ============================================================================
struct DarwinTimespec {
  int64_t tv_sec;
  int64_t tv_nsec;
};
static_assert(sizeof(DarwinTimespec) == 16);
static_assert(offsetof(DarwinTimespec, tv_sec) == 0);
static_assert(offsetof(DarwinTimespec, tv_nsec) == 8);

struct DarwinTimeval {
  int64_t tv_sec;
  int32_t tv_usec;
  int32_t _pad;
};
static_assert(sizeof(DarwinTimeval) == 16);
static_assert(offsetof(DarwinTimeval, tv_sec) == 0);
static_assert(offsetof(DarwinTimeval, tv_usec) == 8);

struct DarwinStat64 {
  int32_t st_dev;
  uint16_t st_mode;
  uint16_t st_nlink;
  uint64_t st_ino;
  uint32_t st_uid;
  uint32_t st_gid;
  int32_t st_rdev;
  int32_t _pad0;
  DarwinTimespec st_atimespec;
  DarwinTimespec st_mtimespec;
  DarwinTimespec st_ctimespec;
  DarwinTimespec st_birthtimespec;
  int64_t st_size;
  int64_t st_blocks;
  int32_t st_blksize;
  uint32_t st_flags;
  uint32_t st_gen;
  int32_t st_lspare;
  int64_t st_qspare[2];
};
static_assert(sizeof(DarwinStat64) == 144);
static_assert(offsetof(DarwinStat64, st_dev) == 0);
static_assert(offsetof(DarwinStat64, st_mode) == 4);
static_assert(offsetof(DarwinStat64, st_nlink) == 6);
static_assert(offsetof(DarwinStat64, st_ino) == 8);
static_assert(offsetof(DarwinStat64, st_uid) == 16);
static_assert(offsetof(DarwinStat64, st_gid) == 20);
static_assert(offsetof(DarwinStat64, st_rdev) == 24);
static_assert(offsetof(DarwinStat64, st_atimespec) == 32);
static_assert(offsetof(DarwinStat64, st_mtimespec) == 48);
static_assert(offsetof(DarwinStat64, st_ctimespec) == 64);
static_assert(offsetof(DarwinStat64, st_birthtimespec) == 80);
static_assert(offsetof(DarwinStat64, st_size) == 96);
static_assert(offsetof(DarwinStat64, st_blocks) == 104);
static_assert(offsetof(DarwinStat64, st_blksize) == 112);
static_assert(offsetof(DarwinStat64, st_flags) == 116);
static_assert(offsetof(DarwinStat64, st_gen) == 120);

struct DarwinStatfs64 {
  uint32_t f_bsize;
  int32_t f_iosize;
  uint64_t f_blocks;
  uint64_t f_bfree;
  uint64_t f_bavail;
  uint64_t f_files;
  uint64_t f_ffree;
  int32_t f_fsid[2];
  uint32_t f_owner;
  uint32_t f_type;
  uint32_t f_flags;
  uint32_t f_fssubtype;
  char f_fstypename[16];
  char f_mntonname[1024];
  char f_mntfromname[1024];
  uint32_t f_flags_ext;
  uint32_t f_reserved[7];
};
static_assert(sizeof(DarwinStatfs64) == 2168);
static_assert(offsetof(DarwinStatfs64, f_bsize) == 0);
static_assert(offsetof(DarwinStatfs64, f_blocks) == 8);
static_assert(offsetof(DarwinStatfs64, f_fstypename) == 72);
static_assert(offsetof(DarwinStatfs64, f_mntonname) == 88);
static_assert(offsetof(DarwinStatfs64, f_mntfromname) == 1112);
static_assert(offsetof(DarwinStatfs64, f_flags_ext) == 2136);

struct DarwinDirent {
  uint64_t d_ino;
  uint64_t d_seekoff;
  uint16_t d_reclen;
  uint16_t d_namlen;
  uint8_t d_type;
  char d_name[1024];
  uint8_t _pad[3];
};
static_assert(sizeof(DarwinDirent) == 1048);
static_assert(offsetof(DarwinDirent, d_ino) == 0);
static_assert(offsetof(DarwinDirent, d_seekoff) == 8);
static_assert(offsetof(DarwinDirent, d_reclen) == 16);
static_assert(offsetof(DarwinDirent, d_namlen) == 18);
static_assert(offsetof(DarwinDirent, d_type) == 20);
static_assert(offsetof(DarwinDirent, d_name) == 21);

struct DarwinRlimit {
  uint64_t rlim_cur;
  uint64_t rlim_max;
};
static_assert(sizeof(DarwinRlimit) == 16);
static_assert(offsetof(DarwinRlimit, rlim_cur) == 0);
static_assert(offsetof(DarwinRlimit, rlim_max) == 8);

struct DarwinKevent64 {
  uint64_t ident;
  int16_t filter;
  uint16_t flags;
  uint32_t fflags;
  int64_t data;
  uint64_t udata;
  uint64_t ext[2];
};
static_assert(sizeof(DarwinKevent64) == 48);
static_assert(offsetof(DarwinKevent64, ident) == 0);
static_assert(offsetof(DarwinKevent64, filter) == 8);
static_assert(offsetof(DarwinKevent64, flags) == 10);
static_assert(offsetof(DarwinKevent64, fflags) == 12);
static_assert(offsetof(DarwinKevent64, data) == 16);
static_assert(offsetof(DarwinKevent64, udata) == 24);
static_assert(offsetof(DarwinKevent64, ext) == 32);

struct DarwinKeventQos {
  uint64_t ident;
  int16_t filter;
  uint16_t flags;
  uint32_t qos;
  uint64_t udata;
  uint32_t fflags;
  uint32_t xflags;
  int64_t data;
  uint64_t ext[3];
};
static_assert(sizeof(DarwinKeventQos) == 64);
static_assert(offsetof(DarwinKeventQos, ident) == 0);
static_assert(offsetof(DarwinKeventQos, filter) == 8);
static_assert(offsetof(DarwinKeventQos, flags) == 10);
static_assert(offsetof(DarwinKeventQos, qos) == 12);
static_assert(offsetof(DarwinKeventQos, udata) == 16);
static_assert(offsetof(DarwinKeventQos, fflags) == 24);
static_assert(offsetof(DarwinKeventQos, xflags) == 28);
static_assert(offsetof(DarwinKeventQos, data) == 32);
static_assert(offsetof(DarwinKeventQos, ext) == 40);

struct MachMsgHeader {
  uint32_t msgh_bits;
  uint32_t msgh_size;
  uint32_t msgh_remote_port;
  uint32_t msgh_local_port;
  uint32_t msgh_voucher_port;
  int32_t msgh_id;
};
static_assert(sizeof(MachMsgHeader) == 24);
static_assert(offsetof(MachMsgHeader, msgh_bits) == 0);
static_assert(offsetof(MachMsgHeader, msgh_size) == 4);
static_assert(offsetof(MachMsgHeader, msgh_remote_port) == 8);
static_assert(offsetof(MachMsgHeader, msgh_local_port) == 12);
static_assert(offsetof(MachMsgHeader, msgh_voucher_port) == 16);
static_assert(offsetof(MachMsgHeader, msgh_id) == 20);

struct MachMsgBody {
  uint32_t msgh_descriptor_count;
};
static_assert(sizeof(MachMsgBody) == 4);
static_assert(offsetof(MachMsgBody, msgh_descriptor_count) == 0);

struct MachMsgPortDescriptor {
  uint32_t name;
  uint32_t pad1;
  uint16_t pad2;
  uint8_t disposition;
  uint8_t type;
};
static_assert(sizeof(MachMsgPortDescriptor) == 12);
static_assert(offsetof(MachMsgPortDescriptor, name) == 0);
static_assert(offsetof(MachMsgPortDescriptor, disposition) == 10);
static_assert(offsetof(MachMsgPortDescriptor, type) == 11);

struct MachMsgOolDescriptor {
  uint64_t address;
  uint32_t size;
  uint8_t deallocate;
  uint8_t copy;
  uint8_t pad1;
  uint8_t type;
};
static_assert(sizeof(MachMsgOolDescriptor) == 16);
static_assert(offsetof(MachMsgOolDescriptor, address) == 0);
static_assert(offsetof(MachMsgOolDescriptor, size) == 8);
static_assert(offsetof(MachMsgOolDescriptor, deallocate) == 12);
static_assert(offsetof(MachMsgOolDescriptor, copy) == 13);
static_assert(offsetof(MachMsgOolDescriptor, type) == 15);

// ============================================================================
// Host -> Darwin error mappers
// ============================================================================
int errno_from_win32(uint32_t win32_err);
int errno_from_wsa(int wsa_err);
int errno_from_ntstatus(int32_t ntstatus);

// ============================================================================
// XNU name lookup helpers
// ============================================================================
const char* bsd_syscall_name(int n);
uint8_t bsd_syscall_nargs(int n);
const char* mach_trap_name(int n);
const char* mig_routine_name(uint32_t id);

}  // namespace winxnu::darwin
