// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/identity.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <charconv>
#include <fstream>
#include <sstream>

namespace winxnu::kernel {
namespace {

std::string_view trim_ascii(std::string_view sv) noexcept {
    while (!sv.empty() && (sv.front() == ' ' || sv.front() == '\t' || sv.front() == '\r' || sv.front() == '\n')) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && (sv.back() == ' ' || sv.back() == '\t' || sv.back() == '\r' || sv.back() == '\n')) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool parse_u32(std::string_view sv, std::uint32_t& out) noexcept {
    std::uint32_t val = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
    if (ec != std::errc{} || ptr != sv.data() + sv.size()) {
        return false;
    }
    out = val;
    return true;
}

bool parse_u64(std::string_view sv, std::uint64_t& out) noexcept {
    std::uint64_t val = 0;
    const auto [ptr, ec] = std::from_chars(sv.data(), sv.data() + sv.size(), val);
    if (ec != std::errc{} || ptr != sv.data() + sv.size()) {
        return false;
    }
    out = val;
    return true;
}

bool parse_bool(std::string_view sv, bool& out) noexcept {
    if (sv == "true" || sv == "1" || sv == "yes") {
        out = true;
        return true;
    }
    if (sv == "false" || sv == "0" || sv == "no") {
        out = false;
        return true;
    }
    return false;
}

} // namespace

HardwareIdentity default_hardware_identity() {
    HardwareIdentity id{};

    SYSTEM_INFO sys_info{};
    GetSystemInfo(&sys_info);
    id.ncpu = sys_info.dwNumberOfProcessors > 0 ? static_cast<std::uint32_t>(sys_info.dwNumberOfProcessors) : 1u;

    MEMORYSTATUSEX mem_status{};
    mem_status.dwLength = sizeof(mem_status);
    if (GlobalMemoryStatusEx(&mem_status)) {
        id.memsize = static_cast<std::uint64_t>(mem_status.ullTotalPhys);
    }

    return id;
}

void apply_identity_overrides(HardwareIdentity& id, std::string_view text) {
    std::size_t pos = 0;
    while (pos < text.size()) {
        const std::size_t nl = text.find('\n', pos);
        const std::string_view raw_line =
            (nl == std::string_view::npos) ? text.substr(pos) : text.substr(pos, nl - pos);
        pos = (nl == std::string_view::npos) ? text.size() : nl + 1;

        const std::string_view line = trim_ascii(raw_line);
        if (line.empty() || line.front() == '#') {
            continue;
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string_view::npos) {
            continue;
        }

        const std::string_view key = trim_ascii(line.substr(0, eq));
        const std::string_view val = trim_ascii(line.substr(eq + 1));
        if (key.empty()) {
            continue;
        }

        if (key == "model") {
            id.model.assign(val);
        } else if (key == "product") {
            id.product.assign(val);
        } else if (key == "model_number") {
            id.model_number.assign(val);
        } else if (key == "board") {
            id.board.assign(val);
        } else if (key == "brand_string") {
            id.brand_string.assign(val);
        } else if (key == "machine") {
            id.machine.assign(val);
        } else if (key == "os_version") {
            id.os_version.assign(val);
        } else if (key == "os_build") {
            id.os_build.assign(val);
        } else if (key == "kern_version") {
            id.kern_version.assign(val);
        } else if (key == "is_desktop") {
            bool b = false;
            if (parse_bool(val, b)) {
                id.is_desktop = b;
            }
        } else if (key == "ncpu") {
            std::uint32_t v = 0;
            if (parse_u32(val, v) && v > 0) {
                id.ncpu = v;
            }
        } else if (key == "memsize") {
            std::uint64_t v = 0;
            if (parse_u64(val, v)) {
                id.memsize = v;
            }
        } else if (key == "cacheline") {
            std::uint32_t v = 0;
            if (parse_u32(val, v) && v > 0) {
                id.cacheline = v;
            }
        }
    }
}

Status load_identity_file(HardwareIdentity& id, std::string_view path) {
    if (path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "identity file path is empty");
    }
    std::string path_str(path);
    std::ifstream in(path_str, std::ios::in | std::ios::binary);
    if (!in.is_open()) {
        return Status::Error(ErrorCode::NotFound, "failed to open identity file: " + path_str);
    }
    std::ostringstream ss;
    ss << in.rdbuf();
    apply_identity_overrides(id, ss.str());
    return Status::Ok();
}

} // namespace winxnu::kernel
