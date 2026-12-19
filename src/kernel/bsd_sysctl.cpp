// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/bsd.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstring>
#include <string_view>

namespace winxnu::kernel {

namespace {

// Darwin sysctl top-level MIBs
constexpr int kCtlKern = 1;
constexpr int kCtlHw = 6;

// CTL_KERN
constexpr int kKernOsType = 1;
constexpr int kKernOsRelease = 2;
constexpr int kKernHostname = 10;
constexpr int kKernOsVersion = 4;
constexpr int kKernMaxProc = 6;
constexpr int kKernMaxFiles = 7;

// CTL_HW
constexpr int kHwMachine = 1;
constexpr int kHwModel = 2;
constexpr int kHwNcpu = 3;
constexpr int kHwByteOrder = 4;
constexpr int kHwPhysMem = 5;
constexpr int kHwPageSize = 7;
constexpr int kHwMemSize = 24;
constexpr int kHwActiveCpu = 16;

constexpr std::uint32_t kGuestPageSize = 16384;

std::uint32_t host_cpu_count() noexcept {
    SYSTEM_INFO si{};
    ::GetNativeSystemInfo(&si);
    return si.dwNumberOfProcessors > 0 ? si.dwNumberOfProcessors : 12u;
}

std::uint64_t host_mem_size() noexcept {
    MEMORYSTATUSEX ms{};
    ms.dwLength = sizeof(ms);
    if (::GlobalMemoryStatusEx(&ms)) {
        return static_cast<std::uint64_t>(ms.ullTotalPhys);
    }
    return 16ULL * 1024 * 1024 * 1024;
}

SysResult write_str(void* oldp, std::size_t* oldlenp, std::string_view val) {
    const std::size_t needed = val.size() + 1;
    if (oldlenp == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    if (oldp == nullptr) {
        *oldlenp = needed;
        return SysResult{0, 0, 0};
    }
    if (*oldlenp < needed) {
        const std::size_t copy_len = (*oldlenp > 0) ? (*oldlenp - 1) : 0;
        if (copy_len > 0) {
            std::memcpy(oldp, val.data(), copy_len);
        }
        if (*oldlenp > 0) {
            static_cast<char*>(oldp)[copy_len] = '\0';
        }
        *oldlenp = needed;
        return SysResult{0, 0, darwin::ENOMEM_};
    }
    std::memcpy(oldp, val.data(), val.size());
    static_cast<char*>(oldp)[val.size()] = '\0';
    *oldlenp = needed;
    return SysResult{0, 0, 0};
}

template <typename T>
SysResult write_val(void* oldp, std::size_t* oldlenp, T val) {
    if (oldlenp == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    if (oldp == nullptr) {
        *oldlenp = sizeof(T);
        return SysResult{0, 0, 0};
    }
    if (*oldlenp < sizeof(T)) {
        *oldlenp = sizeof(T);
        return SysResult{0, 0, darwin::ENOMEM_};
    }
    std::memcpy(oldp, &val, sizeof(T));
    *oldlenp = sizeof(T);
    return SysResult{0, 0, 0};
}

} // namespace

SysResult BsdSubsystem::sys_sysctlbyname(const char* name,
                                         void* oldp,
                                         std::size_t* oldlenp,
                                         const void* /*newp*/,
                                         std::size_t /*newlen*/) {
    if (name == nullptr) {
        return SysResult{0, 0, darwin::EINVAL_};
    }
    const std::string_view key(name);

    // M6 Mac mini identity
    if (key == "hw.model") {
        return write_str(oldp, oldlenp, "Mac18,5");
    }
    if (key == "hw.machine") {
        return write_str(oldp, oldlenp, "arm64");
    }
    if (key == "hw.targettype") {
        return write_str(oldp, oldlenp, "A3534");
    }
    if (key == "machdep.cpu.brand_string") {
        return write_str(oldp, oldlenp, "Apple M6");
    }
    if (key == "hw.pagesize" || key == "hw.pagesize32") {
        return write_val<std::uint32_t>(oldp, oldlenp, kGuestPageSize);
    }
    if (key == "hw.byteorder") {
        return write_val<std::int32_t>(oldp, oldlenp, 1234); // little-endian
    }
    if (key == "hw.ncpu" || key == "hw.activecpu" || key == "hw.physicalcpu" ||
        key == "hw.physicalcpu_max" || key == "hw.logicalcpu" || key == "hw.logicalcpu_max") {
        return write_val<std::int32_t>(oldp, oldlenp, static_cast<std::int32_t>(host_cpu_count()));
    }
    if (key == "hw.memsize") {
        return write_val<std::uint64_t>(oldp, oldlenp, host_mem_size());
    }
    if (key == "hw.physmem") {
        const std::uint64_t mem = host_mem_size();
        return write_val<std::uint32_t>(oldp, oldlenp, mem > UINT32_MAX ? UINT32_MAX : static_cast<std::uint32_t>(mem));
    }
    if (key == "hw.cachelinesize") {
        return write_val<std::uint64_t>(oldp, oldlenp, 128);
    }
    if (key == "hw.cputype") {
        return write_val<std::int32_t>(oldp, oldlenp, 0x0100000C); // CPU_TYPE_ARM64
    }
    if (key == "hw.cpusubtype") {
        return write_val<std::int32_t>(oldp, oldlenp, 2); // CPU_SUBTYPE_ARM64E
    }
    if (key == "hw.optional.arm64") {
        return write_val<std::int32_t>(oldp, oldlenp, 1);
    }

    // Kernel / OS identity
    if (key == "kern.ostype") {
        return write_str(oldp, oldlenp, "Darwin");
    }
    if (key == "kern.osproductversion" || key == "kern.osproductversioncompat") {
        return write_str(oldp, oldlenp, "27.3");
    }
    if (key == "kern.osrelease") {
        return write_str(oldp, oldlenp, "25.3.0");
    }
    if (key == "kern.osversion") {
        return write_str(oldp, oldlenp, "27D100");
    }
    if (key == "kern.version") {
        return write_str(oldp, oldlenp, "Darwin Kernel Version 25.3.0: WinXNU; root:xnu-11417.81.4~1/RELEASE_ARM64_T8142");
    }
    if (key == "kern.hostname") {
        return write_str(oldp, oldlenp, "mac-mini.local");
    }
    if (key == "kern.maxproc") {
        return write_val<std::int32_t>(oldp, oldlenp, 4096);
    }
    if (key == "kern.maxfiles") {
        return write_val<std::int32_t>(oldp, oldlenp, 65536);
    }
    if (key == "kern.maxfilesperproc") {
        return write_val<std::int32_t>(oldp, oldlenp, 10240);
    }
    if (key == "kern.argmax") {
        return write_val<std::int32_t>(oldp, oldlenp, 1048576);
    }

    return SysResult{0, 0, darwin::ENOENT_};
}

SysResult BsdSubsystem::sys_sysctl(const int* name,
                                   std::uint32_t namelen,
                                   void* oldp,
                                   std::size_t* oldlenp,
                                   const void* newp,
                                   std::size_t newlen) {
    if (name == nullptr || namelen < 2) {
        return SysResult{0, 0, darwin::EINVAL_};
    }

    if (name[0] == kCtlKern) {
        switch (name[1]) {
        case kKernOsType:    return sys_sysctlbyname("kern.ostype", oldp, oldlenp, newp, newlen);
        case kKernOsRelease: return sys_sysctlbyname("kern.osrelease", oldp, oldlenp, newp, newlen);
        case kKernOsVersion: return sys_sysctlbyname("kern.osversion", oldp, oldlenp, newp, newlen);
        case kKernHostname:  return sys_sysctlbyname("kern.hostname", oldp, oldlenp, newp, newlen);
        case kKernMaxProc:   return sys_sysctlbyname("kern.maxproc", oldp, oldlenp, newp, newlen);
        case kKernMaxFiles:  return sys_sysctlbyname("kern.maxfiles", oldp, oldlenp, newp, newlen);
        default: break;
        }
    } else if (name[0] == kCtlHw) {
        switch (name[1]) {
        case kHwMachine:   return sys_sysctlbyname("hw.machine", oldp, oldlenp, newp, newlen);
        case kHwModel:     return sys_sysctlbyname("hw.model", oldp, oldlenp, newp, newlen);
        case kHwNcpu:      return sys_sysctlbyname("hw.ncpu", oldp, oldlenp, newp, newlen);
        case kHwByteOrder: return sys_sysctlbyname("hw.byteorder", oldp, oldlenp, newp, newlen);
        case kHwPhysMem:   return sys_sysctlbyname("hw.physmem", oldp, oldlenp, newp, newlen);
        case kHwPageSize:  return sys_sysctlbyname("hw.pagesize", oldp, oldlenp, newp, newlen);
        case kHwActiveCpu: return sys_sysctlbyname("hw.activecpu", oldp, oldlenp, newp, newlen);
        case kHwMemSize:   return sys_sysctlbyname("hw.memsize", oldp, oldlenp, newp, newlen);
        default: break;
        }
    }

    return SysResult{0, 0, darwin::ENOENT_};
}

} // namespace winxnu::kernel
