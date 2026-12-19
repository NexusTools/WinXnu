// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace winxnu::kernel {

class IoKitSubsystem;

struct NetworkAdapterInfo {
    std::string darwin_name;
    std::string windows_name;
    std::string description;
    std::string mac_address;
    std::vector<std::string> ipv4_addresses;
    std::vector<std::string> ipv6_addresses;
    std::vector<std::string> dns_servers;
    std::string wifi_ssid;
    uint32_t wifi_signal_quality = 0;
    bool is_wifi = false;
    bool is_up = false;
    bool is_loopback = false;
    uint64_t link_speed_bps = 0;
};

struct NetworkStatusSummary {
    bool has_active_adapter = false;
    bool dns_ok = false;
    std::string primary_darwin_name;
    std::string primary_description;
    std::string primary_ip;
    std::string primary_type;
    std::string wifi_ssid;
    uint32_t wifi_signal_quality = 0;
    std::vector<NetworkAdapterInfo> adapters;
};

class NetBridge {
public:
    // Enumerate host Ethernet, Wi-Fi, VPN, and loopback adapters via GetAdaptersAddresses.
    // Assigns "lo0" to loopback and "en0", "en1", ... to non-loopback NICs (primary up IPv4 first).
    static std::vector<NetworkAdapterInfo> enumerate_adapters();

    // Enumerate adapters and verify DNS resolution via DnsBridge::resolve_localhost().
    static NetworkStatusSummary query_status();

    // Run a real end-to-end Darwin BSD TCP loopback transfer using BsdSubsystem.
    static bool test_bsd_tcp_loopback(std::string* out_error = nullptr);

    // Register IOEthernetInterface / IO80211Interface entries under IOPlatformExpertDevice.
    static void register_in_iokit(IoKitSubsystem& iokit);
};

} // namespace winxnu::kernel
