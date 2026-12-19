#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include "kernel/dns_bridge.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <array>

namespace winxnu::kernel {
namespace {

class WsaScope {
public:
    WsaScope() {
        WSADATA wsa{};
        ok_ = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    }
    ~WsaScope() {
        if (ok_) {
            WSACleanup();
        }
    }
    WsaScope(const WsaScope&) = delete;
    WsaScope& operator=(const WsaScope&) = delete;
    bool ok() const noexcept { return ok_; }

private:
    bool ok_ = false;
};

std::wstring utf8_to_wide(const std::string& str) {
    if (str.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, str.data(), static_cast<int>(str.size()), out.data(), needed);
    return out;
}

} // namespace

std::vector<std::string> DnsBridge::resolve_host(const std::string& hostname) {
    std::vector<std::string> results;
    if (hostname.empty()) {
        return results;
    }

    WsaScope wsa;
    if (!wsa.ok()) {
        return results;
    }

    const std::wstring wide_host = utf8_to_wide(hostname);
    if (wide_host.empty()) {
        return results;
    }

    ADDRINFOW hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;

    ADDRINFOW* res = nullptr;
    if (GetAddrInfoW(wide_host.c_str(), nullptr, &hints, &res) != 0 || res == nullptr) {
        return results;
    }

    for (const ADDRINFOW* p = res; p != nullptr; p = p->ai_next) {
        std::array<char, INET6_ADDRSTRLEN> buf{};
        const char* formatted = nullptr;
        if (p->ai_family == AF_INET) {
            const auto* sa = reinterpret_cast<const sockaddr_in*>(p->ai_addr);
            formatted = inet_ntop(AF_INET, &sa->sin_addr, buf.data(), buf.size());
        } else if (p->ai_family == AF_INET6) {
            const auto* sa6 = reinterpret_cast<const sockaddr_in6*>(p->ai_addr);
            formatted = inet_ntop(AF_INET6, &sa6->sin6_addr, buf.data(), buf.size());
        }
        if (formatted != nullptr) {
            std::string addr(formatted);
            if (std::find(results.begin(), results.end(), addr) == results.end()) {
                results.push_back(std::move(addr));
            }
        }
    }

    FreeAddrInfoW(res);
    return results;
}

std::vector<std::string> DnsBridge::resolve_localhost() {
    return resolve_host("localhost");
}

} // namespace winxnu::kernel
