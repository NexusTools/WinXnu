// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/commpage.h"

#include "pal/time_win.h"
#include "pal/vm_win.h"

#include <algorithm>
#include <atomic>
#include <cstring>

namespace winxnu::kernel {
namespace {

constexpr char kCommPageSignature[16] = {
    'c', 'o', 'm', 'm', 'p', 'a', 'g', 'e',
    ' ', '6', '4', 'b', 'i', 't', '\0', '\0'
};

template <typename T>
void write_field(std::uint8_t* base, std::size_t offset, T value) noexcept {
    std::memcpy(base + offset, &value, sizeof(T));
}

template <typename T>
T read_field(const std::uint8_t* base, std::size_t offset) noexcept {
    T value{};
    std::memcpy(&value, base + offset, sizeof(T));
    return value;
}

} // namespace

Status CommPage::init(pal::VmSpace& vm, const HardwareIdentity& id) {
    void* rw = nullptr;
    Status st = vm.map_commpages(&rw);
    if (!st.ok()) {
        return st;
    }
    if (rw == nullptr) {
        return Status::Error(ErrorCode::InternalError, "map_commpages returned null kernel alias");
    }

    kernel_rw_ = static_cast<std::uint8_t*>(rw);
    std::memset(kernel_rw_, 0, pal::kGuestPageSize);

    // Signature and version
    std::memcpy(kernel_rw_ + kCommPageSignatureOffset, kCommPageSignature, sizeof(kCommPageSignature));
    write_field<std::uint16_t>(kernel_rw_, kCommPageVersionOffset, kCommPageVersion);

    // CPU topology
    const std::uint32_t clamped_ncpu = std::clamp<std::uint32_t>(id.ncpu, 1u, 255u);
    write_field<std::uint8_t>(kernel_rw_, kCommPageNcpuOffset, static_cast<std::uint8_t>(clamped_ncpu));
    write_field<std::uint8_t>(kernel_rw_, kCommPageLogicalCpusOffset, static_cast<std::uint8_t>(clamped_ncpu));
    write_field<std::uint8_t>(kernel_rw_, kCommPagePhysicalCpusOffset, static_cast<std::uint8_t>(clamped_ncpu));

    // Cache line size
    const std::uint16_t cacheline = static_cast<std::uint16_t>(id.cacheline > 0 ? id.cacheline : 64u);
    write_field<std::uint16_t>(kernel_rw_, kCommPageCachelineOffset, cacheline);

    // Capabilities and timebase
    write_field<std::uint64_t>(kernel_rw_, kCommPageCpuCaps64Offset, kCpuCapDefaultArm64);
    write_field<std::uint64_t>(kernel_rw_, kCommPageTimebaseOffset, kCommPageTimebase24Mhz);

    // Seed quiescent counter with a non-zero initial tick from monotonic clock.
    const std::uint64_t initial_q = pal::mach_absolute_ticks_24mhz() | 1ULL;
    write_field<std::uint64_t>(kernel_rw_, kCommPageQuiescentCounterOffset, initial_q);

    return Status::Ok();
}

std::uint64_t CommPage::quiescent_tick() noexcept {
    if (kernel_rw_ == nullptr) {
        return 0;
    }
    auto* counter = reinterpret_cast<std::atomic_uint64_t*>(kernel_rw_ + kCommPageQuiescentCounterOffset);
    return counter->fetch_add(1, std::memory_order_release) + 1;
}

std::uint64_t CommPage::quiescent_counter() const noexcept {
    if (kernel_rw_ == nullptr) {
        return 0;
    }
    return read_field<std::uint64_t>(kernel_rw_, kCommPageQuiescentCounterOffset);
}

} // namespace winxnu::kernel
