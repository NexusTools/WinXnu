#pragma once

#include <string>
#include <vector>

namespace winxnu::kernel {

class DnsBridge {
public:
    // Resolve hostname via Windows GetAddrInfoW and return numeric IPv4/IPv6 strings.
    static std::vector<std::string> resolve_host(const std::string& hostname);

    // Convenience helper resolving "localhost".
    static std::vector<std::string> resolve_localhost();
};

} // namespace winxnu::kernel
