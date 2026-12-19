// SPDX-License-Identifier: GPL-3.0-or-later
#include "darwin.h"

#include <iterator>

#include "gen/mig_names.inc"
#include "gen/trap_names.inc"

#if defined(_WIN32)
#include <winsock2.h>
#include <windows.h>
#endif

namespace winxnu::darwin {

int errno_from_win32(uint32_t win32_err) {
  switch (win32_err) {
    case 0:  // ERROR_SUCCESS
      return 0;
    case 2:  // ERROR_FILE_NOT_FOUND
    case 3:  // ERROR_PATH_NOT_FOUND
    case 161:  // ERROR_BAD_PATHNAME
      return ENOENT_;
    case 4:  // ERROR_TOO_MANY_OPEN_FILES
      return EMFILE_;
    case 5:  // ERROR_ACCESS_DENIED
      return EACCES_;
    case 6:  // ERROR_INVALID_HANDLE
      return EBADF_;
    case 8:  // ERROR_NOT_ENOUGH_MEMORY
    case 14:  // ERROR_OUTOFMEMORY
      return ENOMEM_;
    case 15:  // ERROR_INVALID_DRIVE
      return ENODEV_;
    case 17:  // ERROR_NOT_SAME_DEVICE
      return EXDEV_;
    case 19:  // ERROR_WRITE_PROTECT
      return EROFS_;
    case 21:  // ERROR_NOT_READY
      return EBUSY_;
    case 23:  // ERROR_CRC
    case 29:  // ERROR_WRITE_FAULT
    case 30:  // ERROR_READ_FAULT
      return EIO_;
    case 32:  // ERROR_SHARING_VIOLATION
    case 33:  // ERROR_LOCK_VIOLATION
      return EBUSY_;
    case 50:  // ERROR_NOT_SUPPORTED
      return ENOTSUP_;
    case 80:  // ERROR_FILE_EXISTS
    case 183:  // ERROR_ALREADY_EXISTS
      return EEXIST_;
    case 87:  // ERROR_INVALID_PARAMETER
      return EINVAL_;
    case 109:  // ERROR_BROKEN_PIPE
    case 232:  // ERROR_NO_DATA
      return EPIPE_;
    case 112:  // ERROR_DISK_FULL
    case 39:  // ERROR_HANDLE_DISK_FULL
      return ENOSPC_;
    case 120:  // ERROR_CALL_NOT_IMPLEMENTED
      return ENOSYS_;
    case 123:  // ERROR_INVALID_NAME
    case 206:  // ERROR_FILENAME_EXCED_RANGE
      return ENAMETOOLONG_;
    case 145:  // ERROR_DIR_NOT_EMPTY
      return ENOTEMPTY_;
    case 193:  // ERROR_BAD_EXE_FORMAT
      return ENOEXEC_;
    case 267:  // ERROR_DIRECTORY
      return ENOTDIR_;
    case 995:  // ERROR_OPERATION_ABORTED
      return ECANCELED_;
    case 1314:  // ERROR_PRIVILEGE_NOT_HELD
      return EPERM_;
    case 1460:  // ERROR_TIMEOUT
      return ETIMEDOUT_;
    case 1921:  // ERROR_CANT_RESOLVE_FILENAME
      return ELOOP_;
    default:
      return EIO_;
  }
}

int errno_from_wsa(int wsa_err) {
  switch (wsa_err) {
    case 0:
      return 0;
    case 10004:  // WSAEINTR
      return EINTR_;
    case 10009:  // WSAEBADF
      return EBADF_;
    case 10013:  // WSAEACCES
      return EACCES_;
    case 10014:  // WSAEFAULT
      return EFAULT_;
    case 10022:  // WSAEINVAL
      return EINVAL_;
    case 10024:  // WSAEMFILE
      return EMFILE_;
    case 10035:  // WSAEWOULDBLOCK
      return EWOULDBLOCK_;
    case 10036:  // WSAEINPROGRESS
      return EINPROGRESS_;
    case 10037:  // WSAEALREADY
      return EALREADY_;
    case 10038:  // WSAENOTSOCK
      return ENOTSOCK_;
    case 10039:  // WSAEDESTADDRREQ
      return EDESTADDRREQ_;
    case 10040:  // WSAEMSGSIZE
      return EMSGSIZE_;
    case 10041:  // WSAEPROTOTYPE
      return EPROTOTYPE_;
    case 10042:  // WSAENOPROTOOPT
      return ENOPROTOOPT_;
    case 10043:  // WSAEPROTONOSUPPORT
      return EPROTONOSUPPORT_;
    case 10044:  // WSAESOCKTNOSUPPORT
      return ESOCKTNOSUPPORT_;
    case 10045:  // WSAEOPNOTSUPP
      return EOPNOTSUPP_;
    case 10046:  // WSAEPFNOSUPPORT
      return EPFNOSUPPORT_;
    case 10047:  // WSAEAFNOSUPPORT
      return EAFNOSUPPORT_;
    case 10048:  // WSAEADDRINUSE
      return EADDRINUSE_;
    case 10049:  // WSAEADDRNOTAVAIL
      return EADDRNOTAVAIL_;
    case 10050:  // WSAENETDOWN
      return ENETDOWN_;
    case 10051:  // WSAENETUNREACH
      return ENETUNREACH_;
    case 10052:  // WSAENETRESET
      return ENETRESET_;
    case 10053:  // WSAECONNABORTED
      return ECONNABORTED_;
    case 10054:  // WSAECONNRESET
      return ECONNRESET_;
    case 10055:  // WSAENOBUFS
      return ENOBUFS_;
    case 10056:  // WSAEISCONN
      return EISCONN_;
    case 10057:  // WSAENOTCONN
      return ENOTCONN_;
    case 10058:  // WSAESHUTDOWN
      return ESHUTDOWN_;
    case 10060:  // WSAETIMEDOUT
      return ETIMEDOUT_;
    case 10061:  // WSAECONNREFUSED
      return ECONNREFUSED_;
    case 10062:  // WSAELOOP
      return ELOOP_;
    case 10063:  // WSAENAMETOOLONG
      return ENAMETOOLONG_;
    case 10064:  // WSAEHOSTDOWN
      return EHOSTDOWN_;
    case 10065:  // WSAEHOSTUNREACH
      return EHOSTUNREACH_;
    case 10066:  // WSAENOTEMPTY
      return ENOTEMPTY_;
    default:
      return errno_from_win32(static_cast<uint32_t>(wsa_err));
  }
}

int errno_from_ntstatus(int32_t ntstatus) {
  switch (static_cast<uint32_t>(ntstatus)) {
    case 0x00000000u:  // STATUS_SUCCESS
      return 0;
    case 0x00000102u:  // STATUS_TIMEOUT
      return ETIMEDOUT_;
    case 0xC0000001u:  // STATUS_UNSUCCESSFUL
      return EIO_;
    case 0xC0000002u:  // STATUS_NOT_IMPLEMENTED
      return ENOSYS_;
    case 0xC0000005u:  // STATUS_ACCESS_VIOLATION
      return EFAULT_;
    case 0xC0000008u:  // STATUS_INVALID_HANDLE
      return EBADF_;
    case 0xC000000Du:  // STATUS_INVALID_PARAMETER
      return EINVAL_;
    case 0xC000000Fu:  // STATUS_NO_SUCH_FILE
    case 0xC0000034u:  // STATUS_OBJECT_NAME_NOT_FOUND
    case 0xC000003Au:  // STATUS_OBJECT_PATH_NOT_FOUND
      return ENOENT_;
    case 0xC0000017u:  // STATUS_NO_MEMORY
    case 0xC000009Au:  // STATUS_INSUFFICIENT_RESOURCES
      return ENOMEM_;
    case 0xC0000022u:  // STATUS_ACCESS_DENIED
      return EACCES_;
    case 0xC0000033u:  // STATUS_OBJECT_NAME_INVALID
      return ENAMETOOLONG_;
    case 0xC0000035u:  // STATUS_OBJECT_NAME_COLLISION
      return EEXIST_;
    case 0xC0000043u:  // STATUS_SHARING_VIOLATION
      return EBUSY_;
    case 0xC000007Fu:  // STATUS_DISK_FULL
      return ENOSPC_;
    case 0xC00000BAu:  // STATUS_FILE_IS_A_DIRECTORY
      return EISDIR_;
    case 0xC00000BBu:  // STATUS_NOT_SUPPORTED
      return ENOTSUP_;
    case 0xC0000101u:  // STATUS_DIRECTORY_NOT_EMPTY
      return ENOTEMPTY_;
    case 0xC0000103u:  // STATUS_NOT_A_DIRECTORY
      return ENOTDIR_;
    case 0xC0000120u:  // STATUS_CANCELLED
      return ECANCELED_;
    case 0xC000014Bu:  // STATUS_PIPE_BROKEN
      return EPIPE_;
    default:
      return EIO_;
  }
}

const char* bsd_syscall_name(int n) {
  if (n < 0 || static_cast<size_t>(n) >= std::size(winxnu::gen::kBsd)) {
    return nullptr;
  }
  return winxnu::gen::kBsd[n].name;
}

uint8_t bsd_syscall_nargs(int n) {
  if (n < 0 || static_cast<size_t>(n) >= std::size(winxnu::gen::kBsd)) {
    return 0;
  }
  return winxnu::gen::kBsd[n].nargs;
}

const char* mach_trap_name(int n) {
  if (n < 0) {
    n = -n;
  }
  if (static_cast<size_t>(n) >= std::size(winxnu::gen::kMach)) {
    return nullptr;
  }
  return winxnu::gen::kMach[n].name;
}

const char* mig_routine_name(uint32_t id) {
  for (const auto& entry : winxnu::gen::kMigNames) {
    if (entry.id == id) {
      return entry.name;
    }
  }
  return nullptr;
}

}  // namespace winxnu::darwin
