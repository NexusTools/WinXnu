// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/bsd.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include <windows.h>

#include <cstring>
#include <mutex>
#include <string>

namespace winxnu::kernel {

namespace {

// Darwin sockaddr_in / sockaddr_un have 1-byte sa_len + 1-byte sa_family.
struct DarwinSockAddrHeader {
    std::uint8_t sa_len;
    std::uint8_t sa_family;
    char sa_data[14];
};

struct DarwinSockAddrUn {
    std::uint8_t sun_len;
    std::uint8_t sun_family;
    char sun_path[104];
};

std::string map_af_unix_path(KernelContext& ctx, const DarwinSockAddrUn* dun, std::uint32_t addrlen) {
    if (dun == nullptr || addrlen <= 2) {
        return {};
    }
    const std::size_t max_chars = std::min<std::size_t>(addrlen - 2, sizeof(dun->sun_path));
    std::string darwin_path(dun->sun_path, ::strnlen(dun->sun_path, max_chars));
    if (ctx.vfs_router != nullptr) {
        auto route = ctx.vfs_router->route(darwin_path, ctx.cwd);
        if (route.kind == VfsRouteKind::HostOverlay && !route.win_path.empty()) {
            return route.win_path;
        }
    }
    // Map APFS/synthetic AF_UNIX paths into Windows temp directory deterministically.
    wchar_t tmp[MAX_PATH]{};
    const DWORD n = ::GetTempPathW(MAX_PATH, tmp);
    std::string host_base;
    if (n > 0) {
        const int utf8_len = ::WideCharToMultiByte(CP_UTF8, 0, tmp, static_cast<int>(n), nullptr, 0, nullptr, nullptr);
        if (utf8_len > 0) {
            host_base.resize(static_cast<std::size_t>(utf8_len));
            ::WideCharToMultiByte(CP_UTF8, 0, tmp, static_cast<int>(n), host_base.data(), utf8_len, nullptr, nullptr);
        }
    }
    host_base.append("winxnu_unix_");
    for (char c : darwin_path) {
        if (c == '/' || c == '\\' || c == ':' || c == ' ') {
            host_base.push_back('_');
        } else {
            host_base.push_back(c);
        }
    }
    return host_base;
}

bool to_win_sockaddr(KernelContext& ctx,
                     const void* darwin_addr,
                     std::uint32_t addrlen,
                     sockaddr_storage& out_ss,
                     int& out_len) {
    if (darwin_addr == nullptr || addrlen < 2) {
        return false;
    }
    std::memset(&out_ss, 0, sizeof(out_ss));
    const auto* hdr = static_cast<const DarwinSockAddrHeader*>(darwin_addr);
    const int fam = static_cast<int>(hdr->sa_family);

    if (fam == darwin::AF_INET_ && addrlen >= 16) {
        auto* sin = reinterpret_cast<sockaddr_in*>(&out_ss);
        sin->sin_family = AF_INET;
        std::memcpy(&sin->sin_port, static_cast<const std::uint8_t*>(darwin_addr) + 2, 2);
        std::memcpy(&sin->sin_addr, static_cast<const std::uint8_t*>(darwin_addr) + 4, 4);
        out_len = static_cast<int>(sizeof(sockaddr_in));
        return true;
    }
    if (fam == darwin::AF_INET6_ && addrlen >= 28) {
        auto* sin6 = reinterpret_cast<sockaddr_in6*>(&out_ss);
        sin6->sin6_family = AF_INET6;
        std::memcpy(&sin6->sin6_port, static_cast<const std::uint8_t*>(darwin_addr) + 2, 2);
        std::memcpy(&sin6->sin6_flowinfo, static_cast<const std::uint8_t*>(darwin_addr) + 4, 4);
        std::memcpy(&sin6->sin6_addr, static_cast<const std::uint8_t*>(darwin_addr) + 8, 16);
        std::memcpy(&sin6->sin6_scope_id, static_cast<const std::uint8_t*>(darwin_addr) + 24, 4);
        out_len = static_cast<int>(sizeof(sockaddr_in6));
        return true;
    }
    if (fam == darwin::AF_UNIX_) {
        const auto* dun = static_cast<const DarwinSockAddrUn*>(darwin_addr);
        const std::string host_path = map_af_unix_path(ctx, dun, addrlen);
        if (host_path.empty() || host_path.size() >= UNIX_PATH_MAX) {
            return false;
        }
        auto* sun = reinterpret_cast<SOCKADDR_UN*>(&out_ss);
        sun->sun_family = AF_UNIX;
        std::memcpy(sun->sun_path, host_path.c_str(), host_path.size() + 1);
        out_len = static_cast<int>(sizeof(SOCKADDR_UN));
        return true;
    }
    return false;
}

void from_win_sockaddr(const sockaddr_storage& ss,
                       void* darwin_addr,
                       std::uint32_t* addrlen) {
    if (darwin_addr == nullptr || addrlen == nullptr) {
        return;
    }
    if (ss.ss_family == AF_INET && *addrlen >= 16) {
        const auto* sin = reinterpret_cast<const sockaddr_in*>(&ss);
        auto* dst = static_cast<std::uint8_t*>(darwin_addr);
        std::memset(dst, 0, 16);
        dst[0] = 16;
        dst[1] = static_cast<std::uint8_t>(darwin::AF_INET_);
        std::memcpy(dst + 2, &sin->sin_port, 2);
        std::memcpy(dst + 4, &sin->sin_addr, 4);
        *addrlen = 16;
    } else if (ss.ss_family == AF_INET6 && *addrlen >= 28) {
        const auto* sin6 = reinterpret_cast<const sockaddr_in6*>(&ss);
        auto* dst = static_cast<std::uint8_t*>(darwin_addr);
        std::memset(dst, 0, 28);
        dst[0] = 28;
        dst[1] = static_cast<std::uint8_t>(darwin::AF_INET6_);
        std::memcpy(dst + 2, &sin6->sin6_port, 2);
        std::memcpy(dst + 4, &sin6->sin6_flowinfo, 4);
        std::memcpy(dst + 8, &sin6->sin6_addr, 16);
        std::memcpy(dst + 24, &sin6->sin6_scope_id, 4);
        *addrlen = 28;
    } else if (ss.ss_family == AF_UNIX && *addrlen >= 2) {
        const auto* sun = reinterpret_cast<const SOCKADDR_UN*>(&ss);
        auto* dun = static_cast<DarwinSockAddrUn*>(darwin_addr);
        std::memset(dun, 0, std::min<std::size_t>(*addrlen, sizeof(DarwinSockAddrUn)));
        dun->sun_family = static_cast<std::uint8_t>(darwin::AF_UNIX_);
        const std::size_t plen = ::strnlen(sun->sun_path, sizeof(dun->sun_path) - 1);
        const std::size_t avail = (*addrlen > 2) ? (*addrlen - 2) : 0;
        const std::size_t copy_n = std::min(plen, avail > 0 ? avail - 1 : 0);
        if (copy_n > 0) {
            std::memcpy(dun->sun_path, sun->sun_path, copy_n);
            dun->sun_path[copy_n] = '\0';
        }
        dun->sun_len = static_cast<std::uint8_t>(2 + copy_n + 1);
        *addrlen = dun->sun_len;
    }
}

int darwin_domain_to_win(int domain) noexcept {
    switch (domain) {
    case darwin::AF_UNIX_:  return AF_UNIX;
    case darwin::AF_INET_:  return AF_INET;
    case darwin::AF_INET6_: return AF_INET6;
    default: return domain;
    }
}

int darwin_sockopt_to_win(int optname) noexcept {
    switch (optname) {
    case darwin::SO_DEBUG_:      return SO_DEBUG;
    case darwin::SO_ACCEPTCONN_: return SO_ACCEPTCONN;
    case darwin::SO_REUSEADDR_:  return SO_REUSEADDR;
    case darwin::SO_KEEPALIVE_:  return SO_KEEPALIVE;
    case darwin::SO_DONTROUTE_:  return SO_DONTROUTE;
    case darwin::SO_BROADCAST_:  return SO_BROADCAST;
    case darwin::SO_LINGER_:     return SO_LINGER;
    case darwin::SO_RCVBUF_:     return SO_RCVBUF;
    case darwin::SO_SNDBUF_:     return SO_SNDBUF;
    case darwin::SO_RCVTIMEO_:   return SO_RCVTIMEO;
    case darwin::SO_SNDTIMEO_:   return SO_SNDTIMEO;
    case darwin::SO_ERROR_:      return SO_ERROR;
    case darwin::SO_TYPE_:       return SO_TYPE;
    default: return optname;
    }
}

} // namespace

bool BsdSubsystem::ensure_winsock() {
    static std::once_flag flag;
    static bool initialized = false;
    std::call_once(flag, []() {
        WSADATA wsa{};
        if (::WSAStartup(MAKEWORD(2, 2), &wsa) == 0) {
            initialized = true;
        }
    });
    return initialized;
}

SysResult BsdSubsystem::sys_socket(int domain, int type, int protocol) {
    if (!ensure_winsock()) {
        return SysResult{0, 0, darwin::ENETDOWN_};
    }
    const int win_dom = darwin_domain_to_win(domain);
    const int win_type = type & 0xFF;
    const SOCKET s = ::socket(win_dom, win_type, protocol);
    if (s == INVALID_SOCKET) {
        return SysResult{0, 0, darwin::errno_from_wsa(::WSAGetLastError())};
    }
    auto f = std::make_shared<OpenFile>();
    f->kind = FdKind::Socket;
    f->wsa_socket = static_cast<std::uintptr_t>(s);
    f->sock_domain = domain;
    f->sock_type = win_type;
    const int fd = alloc_fd(std::move(f));
    return SysResult{static_cast<std::uint64_t>(fd), 0, 0};
}

SysResult BsdSubsystem::sys_bind(KernelContext& ctx, int fd, const void* addr, std::uint32_t addrlen) {
    auto f = get_fd(fd);
    if (!f || f->kind != FdKind::Socket) {
        return SysResult{0, 0, darwin::ENOTSOCK_};
    }
    sockaddr_storage ss{};
    int win_len = 0;
    if (!to_win_sockaddr(ctx, addr, addrlen, ss, win_len)) {
        return SysResult{0, 0, darwin::EAFNOSUPPORT_};
    }
    if (f->sock_domain == darwin::AF_UNIX_) {
        const auto* sun = reinterpret_cast<const SOCKADDR_UN*>(&ss);
        ::DeleteFileA(sun->sun_path);
    }
    const int rc = ::bind(static_cast<SOCKET>(f->wsa_socket),
                          reinterpret_cast<const sockaddr*>(&ss), win_len);
    if (rc == SOCKET_ERROR) {
        return SysResult{0, 0, darwin::errno_from_wsa(::WSAGetLastError())};
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_listen(int fd, int backlog) {
    auto f = get_fd(fd);
    if (!f || f->kind != FdKind::Socket) {
        return SysResult{0, 0, darwin::ENOTSOCK_};
    }
    const int rc = ::listen(static_cast<SOCKET>(f->wsa_socket), backlog);
    if (rc == SOCKET_ERROR) {
        return SysResult{0, 0, darwin::errno_from_wsa(::WSAGetLastError())};
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_accept(int fd, void* addr, std::uint32_t* addrlen) {
    auto f = get_fd(fd);
    if (!f || f->kind != FdKind::Socket) {
        return SysResult{0, 0, darwin::ENOTSOCK_};
    }
    sockaddr_storage ss{};
    int win_len = static_cast<int>(sizeof(ss));
    const SOCKET client = ::accept(static_cast<SOCKET>(f->wsa_socket),
                                   reinterpret_cast<sockaddr*>(&ss), &win_len);
    if (client == INVALID_SOCKET) {
        return SysResult{0, 0, darwin::errno_from_wsa(::WSAGetLastError())};
    }
    if (addr != nullptr && addrlen != nullptr) {
        from_win_sockaddr(ss, addr, addrlen);
    }
    auto cf = std::make_shared<OpenFile>();
    cf->kind = FdKind::Socket;
    cf->wsa_socket = static_cast<std::uintptr_t>(client);
    cf->sock_domain = f->sock_domain;
    cf->sock_type = f->sock_type;
    const int cfd = alloc_fd(std::move(cf));
    return SysResult{static_cast<std::uint64_t>(cfd), 0, 0};
}

SysResult BsdSubsystem::sys_connect(KernelContext& ctx, int fd, const void* addr, std::uint32_t addrlen) {
    auto f = get_fd(fd);
    if (!f || f->kind != FdKind::Socket) {
        return SysResult{0, 0, darwin::ENOTSOCK_};
    }
    sockaddr_storage ss{};
    int win_len = 0;
    if (!to_win_sockaddr(ctx, addr, addrlen, ss, win_len)) {
        return SysResult{0, 0, darwin::EAFNOSUPPORT_};
    }
    const int rc = ::connect(static_cast<SOCKET>(f->wsa_socket),
                             reinterpret_cast<const sockaddr*>(&ss), win_len);
    if (rc == SOCKET_ERROR) {
        return SysResult{0, 0, darwin::errno_from_wsa(::WSAGetLastError())};
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_sendto(int fd,
                                   const void* buf,
                                   std::size_t len,
                                   int flags,
                                   const void* dest,
                                   std::uint32_t addrlen) {
    auto f = get_fd(fd);
    if (!f || f->kind != FdKind::Socket) {
        return SysResult{0, 0, darwin::ENOTSOCK_};
    }
    int sent = 0;
    if (dest == nullptr || addrlen == 0) {
        sent = ::send(static_cast<SOCKET>(f->wsa_socket),
                      static_cast<const char*>(buf), static_cast<int>(len), flags);
    } else {
        KernelContext dummy;
        sockaddr_storage ss{};
        int win_len = 0;
        if (!to_win_sockaddr(dummy, dest, addrlen, ss, win_len)) {
            return SysResult{0, 0, darwin::EAFNOSUPPORT_};
        }
        sent = ::sendto(static_cast<SOCKET>(f->wsa_socket),
                        static_cast<const char*>(buf), static_cast<int>(len), flags,
                        reinterpret_cast<const sockaddr*>(&ss), win_len);
    }
    if (sent == SOCKET_ERROR) {
        return SysResult{0, 0, darwin::errno_from_wsa(::WSAGetLastError())};
    }
    return SysResult{static_cast<std::uint64_t>(sent), 0, 0};
}

SysResult BsdSubsystem::sys_recvfrom(int fd,
                                     void* buf,
                                     std::size_t len,
                                     int flags,
                                     void* src,
                                     std::uint32_t* addrlen) {
    auto f = get_fd(fd);
    if (!f || f->kind != FdKind::Socket) {
        return SysResult{0, 0, darwin::ENOTSOCK_};
    }
    sockaddr_storage ss{};
    int win_len = static_cast<int>(sizeof(ss));
    const int n = ::recvfrom(static_cast<SOCKET>(f->wsa_socket),
                             static_cast<char*>(buf), static_cast<int>(len), flags,
                             src != nullptr ? reinterpret_cast<sockaddr*>(&ss) : nullptr,
                             src != nullptr ? &win_len : nullptr);
    if (n == SOCKET_ERROR) {
        return SysResult{0, 0, darwin::errno_from_wsa(::WSAGetLastError())};
    }
    if (src != nullptr && addrlen != nullptr) {
        from_win_sockaddr(ss, src, addrlen);
    }
    return SysResult{static_cast<std::uint64_t>(n), 0, 0};
}

SysResult BsdSubsystem::sys_shutdown(int fd, int how) {
    auto f = get_fd(fd);
    if (!f || f->kind != FdKind::Socket) {
        return SysResult{0, 0, darwin::ENOTSOCK_};
    }
    const int rc = ::shutdown(static_cast<SOCKET>(f->wsa_socket), how);
    if (rc == SOCKET_ERROR) {
        return SysResult{0, 0, darwin::errno_from_wsa(::WSAGetLastError())};
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_setsockopt(int fd,
                                       int level,
                                       int optname,
                                       const void* optval,
                                       std::uint32_t optlen) {
    auto f = get_fd(fd);
    if (!f || f->kind != FdKind::Socket) {
        return SysResult{0, 0, darwin::ENOTSOCK_};
    }
    if (level == darwin::SOL_SOCKET_ && optname == darwin::SO_NOSIGPIPE_) {
        return SysResult{0, 0, 0};
    }
    const int win_level = (level == darwin::SOL_SOCKET_) ? SOL_SOCKET : level;
    const int win_opt = (level == darwin::SOL_SOCKET_) ? darwin_sockopt_to_win(optname) : optname;
    const int rc = ::setsockopt(static_cast<SOCKET>(f->wsa_socket),
                                win_level, win_opt,
                                static_cast<const char*>(optval), static_cast<int>(optlen));
    if (rc == SOCKET_ERROR) {
        return SysResult{0, 0, darwin::errno_from_wsa(::WSAGetLastError())};
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_getsockopt(int fd,
                                       int level,
                                       int optname,
                                       void* optval,
                                       std::uint32_t* optlen) {
    auto f = get_fd(fd);
    if (!f || f->kind != FdKind::Socket) {
        return SysResult{0, 0, darwin::ENOTSOCK_};
    }
    const int win_level = (level == darwin::SOL_SOCKET_) ? SOL_SOCKET : level;
    const int win_opt = (level == darwin::SOL_SOCKET_) ? darwin_sockopt_to_win(optname) : optname;
    int len = optlen != nullptr ? static_cast<int>(*optlen) : 0;
    const int rc = ::getsockopt(static_cast<SOCKET>(f->wsa_socket),
                                win_level, win_opt,
                                static_cast<char*>(optval), &len);
    if (rc == SOCKET_ERROR) {
        return SysResult{0, 0, darwin::errno_from_wsa(::WSAGetLastError())};
    }
    if (optlen != nullptr) {
        *optlen = static_cast<std::uint32_t>(len);
    }
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_getsockname(int fd, void* addr, std::uint32_t* addrlen) {
    auto f = get_fd(fd);
    if (!f || f->kind != FdKind::Socket) {
        return SysResult{0, 0, darwin::ENOTSOCK_};
    }
    sockaddr_storage ss{};
    int win_len = static_cast<int>(sizeof(ss));
    const int rc = ::getsockname(static_cast<SOCKET>(f->wsa_socket),
                                 reinterpret_cast<sockaddr*>(&ss), &win_len);
    if (rc == SOCKET_ERROR) {
        return SysResult{0, 0, darwin::errno_from_wsa(::WSAGetLastError())};
    }
    from_win_sockaddr(ss, addr, addrlen);
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_getpeername(int fd, void* addr, std::uint32_t* addrlen) {
    auto f = get_fd(fd);
    if (!f || f->kind != FdKind::Socket) {
        return SysResult{0, 0, darwin::ENOTSOCK_};
    }
    sockaddr_storage ss{};
    int win_len = static_cast<int>(sizeof(ss));
    const int rc = ::getpeername(static_cast<SOCKET>(f->wsa_socket),
                                 reinterpret_cast<sockaddr*>(&ss), &win_len);
    if (rc == SOCKET_ERROR) {
        return SysResult{0, 0, darwin::errno_from_wsa(::WSAGetLastError())};
    }
    from_win_sockaddr(ss, addr, addrlen);
    return SysResult{0, 0, 0};
}

SysResult BsdSubsystem::sys_socketpair(int /*domain*/, int /*type*/, int /*protocol*/, int out_fds[2]) {
    if (out_fds == nullptr) {
        return SysResult{0, 0, darwin::EFAULT_};
    }
    if (!ensure_winsock()) {
        return SysResult{0, 0, darwin::ENETDOWN_};
    }
    SOCKET listener = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listener == INVALID_SOCKET) {
        return SysResult{0, 0, darwin::errno_from_wsa(::WSAGetLastError())};
    }
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(listener, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR ||
        ::listen(listener, 1) == SOCKET_ERROR) {
        const int err = ::WSAGetLastError();
        ::closesocket(listener);
        return SysResult{0, 0, darwin::errno_from_wsa(err)};
    }
    int addrlen = sizeof(addr);
    ::getsockname(listener, reinterpret_cast<sockaddr*>(&addr), &addrlen);

    SOCKET s1 = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s1 == INVALID_SOCKET || ::connect(s1, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) == SOCKET_ERROR) {
        const int err = ::WSAGetLastError();
        if (s1 != INVALID_SOCKET) ::closesocket(s1);
        ::closesocket(listener);
        return SysResult{0, 0, darwin::errno_from_wsa(err)};
    }
    SOCKET s2 = ::accept(listener, nullptr, nullptr);
    ::closesocket(listener);
    if (s2 == INVALID_SOCKET) {
        const int err = ::WSAGetLastError();
        ::closesocket(s1);
        return SysResult{0, 0, darwin::errno_from_wsa(err)};
    }
    auto f1 = std::make_shared<OpenFile>();
    f1->kind = FdKind::Socket;
    f1->wsa_socket = static_cast<std::uintptr_t>(s1);
    f1->sock_domain = darwin::AF_UNIX_;
    f1->sock_type = darwin::SOCK_STREAM_;
    auto f2 = std::make_shared<OpenFile>();
    f2->kind = FdKind::Socket;
    f2->wsa_socket = static_cast<std::uintptr_t>(s2);
    f2->sock_domain = darwin::AF_UNIX_;
    f2->sock_type = darwin::SOCK_STREAM_;
    out_fds[0] = alloc_fd(std::move(f1));
    out_fds[1] = alloc_fd(std::move(f2));
    return SysResult{0, 0, 0};
}

} // namespace winxnu::kernel
