// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "common/status.h"
#include "kernel/identity.h"

#include <cstdint>

namespace winxnu::pal {
class VmSpace;
} // namespace winxnu::pal

namespace winxnu::kernel {

// XNU ARM64 commpage offsets (osfmk/arm/cpu_capabilities.h)
inline constexpr std::uintptr_t kCommPageRoAddr = 0x0000000FFFFF4000ULL;
inline constexpr std::uintptr_t kCommPageRwAddr = 0x0000000FFFFFC000ULL;

inline constexpr std::size_t kCommPageSignatureOffset = 0x000;          // 16 bytes
inline constexpr std::size_t kCommPageVersionOffset = 0x01E;            // uint16_t
inline constexpr std::size_t kCommPageNcpuOffset = 0x022;               // uint8_t
inline constexpr std::size_t kCommPageCachelineOffset = 0x026;          // uint16_t
inline constexpr std::size_t kCommPageLogicalCpusOffset = 0x034;        // uint8_t
inline constexpr std::size_t kCommPagePhysicalCpusOffset = 0x035;       // uint8_t
inline constexpr std::size_t kCommPageCpuCaps64Offset = 0x048;          // uint64_t
inline constexpr std::size_t kCommPageTimebaseOffset = 0x050;           // uint64_t
inline constexpr std::size_t kCommPageQuiescentCounterOffset = 0x180;   // uint64_t

inline constexpr std::uint16_t kCommPageVersion = 13;
inline constexpr std::uint64_t kCommPageTimebase24Mhz = 24000000ULL;

// Representative ARM64 capability bits exposed to Darwin userland.
inline constexpr std::uint64_t kCpuCap64Bit = (1ULL << 0);
inline constexpr std::uint64_t kCpuCapAdvSimd = (1ULL << 4);
inline constexpr std::uint64_t kCpuCapAdvSimdHpfp = (1ULL << 5);
inline constexpr std::uint64_t kCpuCapAes = (1ULL << 7);
inline constexpr std::uint64_t kCpuCapSha1 = (1ULL << 8);
inline constexpr std::uint64_t kCpuCapSha256 = (1ULL << 9);
inline constexpr std::uint64_t kCpuCapCrc32 = (1ULL << 10);
inline constexpr std::uint64_t kCpuCapAtomics = (1ULL << 12);
inline constexpr std::uint64_t kCpuCapFp = (1ULL << 14);
inline constexpr std::uint64_t kCpuCapDefaultArm64 =
    kCpuCap64Bit | kCpuCapAdvSimd | kCpuCapAdvSimdHpfp |
    kCpuCapAes | kCpuCapSha1 | kCpuCapSha256 | kCpuCapCrc32 |
    kCpuCapAtomics | kCpuCapFp;

class CommPage {
public:
    CommPage() noexcept = default;

    // Maps the RO (0xFFFFF4000) and RW/alias (0xFFFFFC000) commpages in `vm`
    // and populates all standard XNU ARM64 fields from `id`.
    [[nodiscard]] Status init(pal::VmSpace& vm, const HardwareIdentity& id);

    // Increments _COMM_PAGE_CPU_QUIESCENT_COUNTER (offset 0x180) atomically.
    std::uint64_t quiescent_tick() noexcept;

    [[nodiscard]] bool is_initialized() const noexcept { return kernel_rw_ != nullptr; }
    [[nodiscard]] void* kernel_rw_ptr() const noexcept { return kernel_rw_; }
    [[nodiscard]] std::uint64_t quiescent_counter() const noexcept;

private:
    std::uint8_t* kernel_rw_ = nullptr;
};

} // namespace winxnu::kernel
