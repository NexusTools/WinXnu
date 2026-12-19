// SPDX-License-Identifier: GPL-3.0-or-later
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

#include "kernel/net_bridge.h"

#include "kernel/bsd.h"
#include "kernel/dns_bridge.h"
#include "kernel/iokit.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace winxnu::kernel {
namespace {

std::string wide_to_utf8(const wchar_t* wide) {
    if (wide == nullptr || wide[0] == L'\0') {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(static_cast<size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

std::string format_mac(const BYTE* addr, ULONG len) {
    if (addr == nullptr || len == 0) {
        return {};
    }
    std::string out;
    out.reserve(static_cast<size_t>(len) * 3);
    for (ULONG i = 0; i < len; ++i) {
        char part[4]{};
        std::snprintf(part, sizeof(part), i == 0 ? "%02x" : ":%02x", static_cast<unsigned>(addr[i]));
        out.append(part);
    }
    return out;
}

std::string format_sockaddr(const SOCKADDR* sa) {
    if (sa == nullptr) {
        return {};
    }
    std::array<char, INET6_ADDRSTRLEN> buf{};
    const char* formatted = nullptr;
    if (sa->sa_family == AF_INET) {
        const auto* sa4 = reinterpret_cast<const sockaddr_in*>(sa);
        formatted = inet_ntop(AF_INET, &sa4->sin_addr, buf.data(), buf.size());
    } else if (sa->sa_family == AF_INET6) {
        const auto* sa6 = reinterpret_cast<const sockaddr_in6*>(sa);
        formatted = inet_ntop(AF_INET6, &sa6->sin6_addr, buf.data(), buf.size());
    }
    return formatted != nullptr ? std::string(formatted) : std::string{};
}

// Minimal WLAN API ABI definitions for dynamic LoadLibraryW(L"wlanapi.dll").
struct WlanDot11Ssid {
    ULONG uSSIDLength;
    UCHAR ucSSID[32];
};

enum WlanInterfaceState : DWORD {
    kWlanInterfaceStateConnected = 1,
};

struct WlanInterfaceInfo {
    GUID InterfaceGuid;
    WCHAR strInterfaceDescription[256];
    WlanInterfaceState isState;
};

struct WlanInterfaceInfoList {
    DWORD dwNumberOfItems;
    DWORD dwIndex;
    WlanInterfaceInfo InterfaceInfo[1];
};

enum WlanIntfOpcode : DWORD {
    kWlanIntfOpcodeCurrentConnection = 7,
};

enum WlanOpcodeValueType : DWORD {
    kWlanOpcodeValueTypeInvalid = 0,
};

struct WlanAssociationAttributes {
    WlanDot11Ssid dot11Ssid;
    DWORD dot11BssType;
    UCHAR dot11Bssid[6];
    UCHAR padding[2];
    DWORD dot11PhyType;
    ULONG uDot11PhyIndex;
    ULONG wlanSignalQuality;
    ULONG ulRxRate;
    ULONG ulTxRate;
};

struct WlanConnectionAttributes {
    WlanInterfaceState isState;
    DWORD wlanConnectionMode;
    WCHAR strProfileName[256];
    WlanAssociationAttributes wlanAssociationAttributes;
    // Remaining security attributes omitted; WlanQueryInterface allocates the full struct.
};

struct ActiveWifiInfo {
    std::string ssid;
    uint32_t signal_quality = 0;
    std::string description;
};

std::vector<ActiveWifiInfo> query_active_wifi_via_wlanapi() {
    std::vector<ActiveWifiInfo> results;
    HMODULE wlan = LoadLibraryW(L"wlanapi.dll");
    if (wlan == nullptr) {
        return results;
    }

    using PFN_WlanOpenHandle = DWORD(WINAPI*)(DWORD, PVOID, PDWORD, PHANDLE);
    using PFN_WlanCloseHandle = DWORD(WINAPI*)(HANDLE, PVOID);
    using PFN_WlanEnumInterfaces = DWORD(WINAPI*)(HANDLE, PVOID, WlanInterfaceInfoList**);
    using PFN_WlanQueryInterface = DWORD(WINAPI*)(HANDLE, const GUID*, WlanIntfOpcode, PVOID, PDWORD, PVOID*, WlanOpcodeValueType*);
    using PFN_WlanFreeMemory = VOID(WINAPI*)(PVOID);

    const auto p_open = reinterpret_cast<PFN_WlanOpenHandle>(GetProcAddress(wlan, "WlanOpenHandle"));
    const auto p_close = reinterpret_cast<PFN_WlanCloseHandle>(GetProcAddress(wlan, "WlanCloseHandle"));
    const auto p_enum = reinterpret_cast<PFN_WlanEnumInterfaces>(GetProcAddress(wlan, "WlanEnumInterfaces"));
    const auto p_query = reinterpret_cast<PFN_WlanQueryInterface>(GetProcAddress(wlan, "WlanQueryInterface"));
    const auto p_free = reinterpret_cast<PFN_WlanFreeMemory>(GetProcAddress(wlan, "WlanFreeMemory"));

    if (p_open == nullptr || p_close == nullptr || p_enum == nullptr || p_query == nullptr || p_free == nullptr) {
        FreeLibrary(wlan);
        return results;
    }

    DWORD negotiated = 0;
    HANDLE client = nullptr;
    if (p_open(2, nullptr, &negotiated, &client) != ERROR_SUCCESS || client == nullptr) {
        FreeLibrary(wlan);
        return results;
    }

    WlanInterfaceInfoList* list = nullptr;
    if (p_enum(client, nullptr, &list) == ERROR_SUCCESS && list != nullptr) {
        for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
            const auto& iface = list->InterfaceInfo[i];
            if (iface.isState != kWlanInterfaceStateConnected) {
                continue;
            }
            DWORD data_size = 0;
            PVOID raw_data = nullptr;
            WlanOpcodeValueType val_type = kWlanOpcodeValueTypeInvalid;
            if (p_query(client, &iface.InterfaceGuid, kWlanIntfOpcodeCurrentConnection,
                        nullptr, &data_size, &raw_data, &val_type) == ERROR_SUCCESS &&
                raw_data != nullptr &&
                data_size >= sizeof(WlanConnectionAttributes)) {
                const auto* conn = reinterpret_cast<const WlanConnectionAttributes*>(raw_data);
                ActiveWifiInfo info;
                const ULONG ssid_len = std::min<ULONG>(conn->wlanAssociationAttributes.dot11Ssid.uSSIDLength, 32UL);
                info.ssid.assign(
                    reinterpret_cast<const char*>(conn->wlanAssociationAttributes.dot11Ssid.ucSSID),
                    static_cast<size_t>(ssid_len));
                info.signal_quality = static_cast<uint32_t>(conn->wlanAssociationAttributes.wlanSignalQuality);
                info.description = wide_to_utf8(iface.strInterfaceDescription);
                results.push_back(std::move(info));
                p_free(raw_data);
            }
        }
        p_free(list);
    }

    p_close(client, nullptr);
    FreeLibrary(wlan);
    return results;
}

std::vector<uint8_t> parse_mac_bytes(const std::string& mac) {
    std::vector<uint8_t> bytes;
    unsigned int b = 0;
    size_t pos = 0;
    while (pos < mac.size()) {
        if (std::sscanf(mac.c_str() + pos, "%02x", &b) == 1) {
            bytes.push_back(static_cast<uint8_t>(b));
        }
        const size_t next = mac.find(':', pos);
        if (next == std::string::npos) {
            break;
        }
        pos = next + 1;
    }
    return bytes;
}

struct DarwinSockAddrIn {
    uint8_t sin_len;
    uint8_t sin_family;
    uint16_t sin_port;
    uint32_t sin_addr;
    uint8_t sin_zero[8];
};

static_assert(sizeof(DarwinSockAddrIn) == 16);

constexpr int kDarwinAfInet = 2;
constexpr int kDarwinSockStream = 1;
constexpr int kDarwinShutWr = 1;

} // namespace

std::vector<NetworkAdapterInfo> NetBridge::enumerate_adapters() {
    std::vector<NetworkAdapterInfo> adapters;

    ULONG buf_len = 16 * 1024;
    std::vector<uint8_t> buffer(buf_len);
    DWORD ret = ERROR_BUFFER_OVERFLOW;

    for (int attempt = 0; attempt < 4 && ret == ERROR_BUFFER_OVERFLOW; ++attempt) {
        buffer.resize(buf_len);
        ret = GetAdaptersAddresses(
            AF_UNSPEC,
            GAA_FLAG_INCLUDE_PREFIX,
            nullptr,
            reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buffer.data()),
            &buf_len);
    }
    if (ret != NO_ERROR) {
        return adapters;
    }

    const auto wifi_list = query_active_wifi_via_wlanapi();

    for (const auto* cur = reinterpret_cast<const IP_ADAPTER_ADDRESSES*>(buffer.data());
         cur != nullptr;
         cur = cur->Next) {
        NetworkAdapterInfo info;
        info.windows_name = wide_to_utf8(cur->FriendlyName);
        info.description = wide_to_utf8(cur->Description);
        info.mac_address = format_mac(cur->PhysicalAddress, cur->PhysicalAddressLength);
        info.is_loopback = (cur->IfType == IF_TYPE_SOFTWARE_LOOPBACK);
        info.is_wifi = (cur->IfType == IF_TYPE_IEEE80211);
        info.is_up = (cur->OperStatus == IfOperStatusUp);
        if (cur->TransmitLinkSpeed != ~ULONG64{0}) {
            info.link_speed_bps = static_cast<uint64_t>(cur->TransmitLinkSpeed);
        }

        for (const auto* ua = cur->FirstUnicastAddress; ua != nullptr; ua = ua->Next) {
            std::string addr = format_sockaddr(ua->Address.lpSockaddr);
            if (addr.empty()) {
                continue;
            }
            if (ua->Address.lpSockaddr->sa_family == AF_INET) {
                info.ipv4_addresses.push_back(std::move(addr));
            } else if (ua->Address.lpSockaddr->sa_family == AF_INET6) {
                info.ipv6_addresses.push_back(std::move(addr));
            }
        }

        for (const auto* dns = cur->FirstDnsServerAddress; dns != nullptr; dns = dns->Next) {
            std::string addr = format_sockaddr(dns->Address.lpSockaddr);
            if (!addr.empty()) {
                info.dns_servers.push_back(std::move(addr));
            }
        }

        if (info.is_wifi && info.is_up && !wifi_list.empty()) {
            const auto it = std::find_if(
                wifi_list.begin(), wifi_list.end(),
                [&info](const ActiveWifiInfo& w) { return !w.description.empty() && w.description == info.description; });
            const ActiveWifiInfo& chosen = (it != wifi_list.end()) ? *it : wifi_list.front();
            info.wifi_ssid = chosen.ssid;
            info.wifi_signal_quality = chosen.signal_quality;
        }

        adapters.push_back(std::move(info));
    }

    // Order non-loopback adapters so the primary active IPv4 adapter is first ("en0").
    std::stable_sort(adapters.begin(), adapters.end(), [](const NetworkAdapterInfo& a, const NetworkAdapterInfo& b) {
        if (a.is_loopback != b.is_loopback) {
            return !a.is_loopback;
        }
        const bool a_primary = a.is_up && !a.ipv4_addresses.empty();
        const bool b_primary = b.is_up && !b.ipv4_addresses.empty();
        if (a_primary != b_primary) {
            return a_primary;
        }
        if (a.is_up != b.is_up) {
            return a.is_up;
        }
        return false;
    });

    uint32_t en_index = 0;
    for (auto& adapter : adapters) {
        if (adapter.is_loopback) {
            adapter.darwin_name = "lo0";
        } else {
            adapter.darwin_name = "en" + std::to_string(en_index++);
        }
    }

    return adapters;
}

NetworkStatusSummary NetBridge::query_status() {
    NetworkStatusSummary summary;
    summary.adapters = enumerate_adapters();
    summary.dns_ok = !DnsBridge::resolve_localhost().empty();

    for (const auto& adapter : summary.adapters) {
        if (!adapter.is_loopback && adapter.is_up && !adapter.ipv4_addresses.empty()) {
            summary.has_active_adapter = true;
            summary.primary_darwin_name = adapter.darwin_name;
            summary.primary_description = adapter.description;
            summary.primary_ip = adapter.ipv4_addresses.front();
            summary.primary_type = adapter.is_wifi ? "Wi-Fi" : "Ethernet";
            summary.wifi_ssid = adapter.wifi_ssid;
            summary.wifi_signal_quality = adapter.wifi_signal_quality;
            break;
        }
    }
    return summary;
}

bool NetBridge::test_bsd_tcp_loopback(std::string* out_error) {
    BsdSubsystem bsd;
    KernelContext ctx;

    const auto set_err = [out_error](const char* msg) {
        if (out_error != nullptr) {
            *out_error = msg;
        }
        return false;
    };

    const SysResult srv_res = bsd.sys_socket(kDarwinAfInet, kDarwinSockStream, 0);
    if (srv_res.err != 0) {
        return set_err("sys_socket(server) failed");
    }
    const int server_fd = static_cast<int>(srv_res.v0);

    DarwinSockAddrIn bind_addr{};
    bind_addr.sin_len = sizeof(DarwinSockAddrIn);
    bind_addr.sin_family = static_cast<uint8_t>(kDarwinAfInet);
    bind_addr.sin_port = 0;
    bind_addr.sin_addr = htonl(INADDR_LOOPBACK);

    if (bsd.sys_bind(ctx, server_fd, &bind_addr, sizeof(bind_addr)).err != 0) {
        bsd.sys_close(server_fd);
        return set_err("sys_bind failed");
    }
    if (bsd.sys_listen(server_fd, 1).err != 0) {
        bsd.sys_close(server_fd);
        return set_err("sys_listen failed");
    }

    DarwinSockAddrIn bound_addr{};
    std::uint32_t bound_len = sizeof(bound_addr);
    if (bsd.sys_getsockname(server_fd, &bound_addr, &bound_len).err != 0) {
        bsd.sys_close(server_fd);
        return set_err("sys_getsockname failed");
    }

    const SysResult cli_res = bsd.sys_socket(kDarwinAfInet, kDarwinSockStream, 0);
    if (cli_res.err != 0) {
        bsd.sys_close(server_fd);
        return set_err("sys_socket(client) failed");
    }
    const int client_fd = static_cast<int>(cli_res.v0);

    bound_addr.sin_len = sizeof(DarwinSockAddrIn);
    bound_addr.sin_family = static_cast<uint8_t>(kDarwinAfInet);
    bound_addr.sin_addr = htonl(INADDR_LOOPBACK);

    if (bsd.sys_connect(ctx, client_fd, &bound_addr, sizeof(bound_addr)).err != 0) {
        bsd.sys_close(client_fd);
        bsd.sys_close(server_fd);
        return set_err("sys_connect failed");
    }

    DarwinSockAddrIn peer_addr{};
    std::uint32_t peer_len = sizeof(peer_addr);
    const SysResult acc_res = bsd.sys_accept(server_fd, &peer_addr, &peer_len);
    if (acc_res.err != 0) {
        bsd.sys_close(client_fd);
        bsd.sys_close(server_fd);
        return set_err("sys_accept failed");
    }
    const int accepted_fd = static_cast<int>(acc_res.v0);

    const char payload[] = "winxnu-bsd-loopback-ok";
    const size_t payload_len = sizeof(payload) - 1;
    const SysResult send_res = bsd.sys_sendto(client_fd, payload, payload_len, 0, nullptr, 0);
    if (send_res.err != 0 || send_res.v0 != payload_len) {
        bsd.sys_close(accepted_fd);
        bsd.sys_close(client_fd);
        bsd.sys_close(server_fd);
        return set_err("sys_sendto failed");
    }

    bsd.sys_shutdown(client_fd, kDarwinShutWr);

    std::array<char, 64> recv_buf{};
    std::uint32_t src_len = 0;
    const SysResult recv_res = bsd.sys_recvfrom(accepted_fd, recv_buf.data(), recv_buf.size(), 0, nullptr, &src_len);
    bsd.sys_close(accepted_fd);
    bsd.sys_close(client_fd);
    bsd.sys_close(server_fd);

    if (recv_res.err != 0 || recv_res.v0 != payload_len ||
        std::memcmp(recv_buf.data(), payload, payload_len) != 0) {
        return set_err("sys_recvfrom payload mismatch");
    }
    return true;
}

void NetBridge::register_in_iokit(IoKitSubsystem& iokit) {
    const std::uint32_t root = iokit.find_matching("IOPlatformExpertDevice");
    if (root == 0) {
        return;
    }

    const auto adapters = enumerate_adapters();
    for (const auto& adapter : adapters) {
        if (adapter.is_loopback) {
            continue;
        }
        const std::string class_name = adapter.is_wifi ? "IO80211Interface" : "IOEthernetInterface";
        const std::uint32_t entry_id = iokit.add_entry(class_name, adapter.darwin_name, root);
        iokit.set_property(entry_id, "BSD Name", adapter.darwin_name);
        iokit.set_property(entry_id, "IOMACAddress", parse_mac_bytes(adapter.mac_address));
        iokit.set_property(entry_id, "IOActive", adapter.is_up);
        iokit.set_property(entry_id, "WinXNUAdapterName", adapter.description);
        if (!adapter.ipv4_addresses.empty()) {
            iokit.set_property(entry_id, "WinXNUPrimaryIP", adapter.ipv4_addresses.front());
        }
    }
}

} // namespace winxnu::kernel
