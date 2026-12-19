#pragma once

#include "common/status.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace winxnu::pal {

inline constexpr std::uintptr_t kGuestVaBase = 0x0000000100000000ULL;  // 4 GiB
inline constexpr std::uintptr_t kGuestVaEnd  = 0x0000003000000000ULL;  // 192 GiB
inline constexpr std::size_t kGuestVaSize    = kGuestVaEnd - kGuestVaBase; // 188 GiB
inline constexpr std::size_t kGuestPageSize  = 0x4000ULL; // 16 KiB

inline constexpr std::uintptr_t kCommPageRoBase     = 0x0000000FFFFF4000ULL;
inline constexpr std::uintptr_t kCommPageAliasBase  = 0x0000000FFFFFC000ULL;
inline constexpr std::uintptr_t kCommPageRegionBase = 0x0000000FFFFF0000ULL;
inline constexpr std::size_t kCommPageRegionSize    = 0x10000ULL; // 64 KiB

// Guest/Win32-agnostic protection flags (matching Mach VM_PROT_*).
enum VmProt : std::uint32_t {
    kVmProtNone  = 0x0u,
    kVmProtRead  = 0x1u,
    kVmProtWrite = 0x2u,
    kVmProtExec  = 0x4u,
    kVmProtRW    = kVmProtRead | kVmProtWrite,
    kVmProtRX    = kVmProtRead | kVmProtExec,
    kVmProtRWX   = kVmProtRead | kVmProtWrite | kVmProtExec,
};

enum class VmaKind : std::uint8_t {
    Anonymous = 0,
    Section   = 1,
    CommPage  = 2,
};

struct VmaEntry {
    std::uintptr_t base = 0;
    std::size_t size = 0;
    std::uint32_t prot = kVmProtNone;
    VmaKind kind = VmaKind::Anonymous;
    void* section_handle = nullptr; // optional non-owning or duplicated handle
    std::uint64_t section_offset = 0;
};

class VmSpace {
public:
    VmSpace() noexcept;
    ~VmSpace();

    VmSpace(const VmSpace&) = delete;
    VmSpace& operator=(const VmSpace&) = delete;

    // Reserves the guest VA placeholder region [kGuestVaBase, kGuestVaEnd).
    // Uses a smaller reserve size if requested (primarily for unit tests).
    [[nodiscard]] Status reserve_guest_space(std::uintptr_t base = kGuestVaBase,
                                             std::size_t size = kGuestVaSize);

    // Releases the entire guest VA reservation and any commpage mappings.
    void release_all() noexcept;

    // Allocates an anonymous read/write/exec region with 16 KiB granularity.
    // If hint == 0, picks the first free gap starting from base_.
    [[nodiscard]] Result<std::uintptr_t> alloc_anon(std::uintptr_t hint,
                                                    std::size_t size,
                                                    std::uint32_t prot);

    // Maps a Windows section handle into the guest VA space with 16 KiB granularity.
    [[nodiscard]] Result<std::uintptr_t> map_section(std::uintptr_t hint,
                                                     std::size_t size,
                                                     void* section_handle,
                                                     std::uint64_t section_offset,
                                                     std::uint32_t prot);

    // Changes protection of an existing mapped range [addr, addr + size).
    [[nodiscard]] Status protect(std::uintptr_t addr, std::size_t size, std::uint32_t prot);

    // Unmaps a previously mapped range [addr, addr + size) and coalesces placeholders.
    [[nodiscard]] Status unmap(std::uintptr_t addr, std::size_t size);

    // Maps the two Apple commpages at exact addresses:
    //   0xFFFFF4000 (16 KiB, read-only)
    //   0xFFFFFC000 (16 KiB, read-only guest view; RW kernel alias returned in *kernel_rw_out)
    [[nodiscard]] Status map_commpages(void** kernel_rw_out);

    // Queries the VMA containing addr.
    [[nodiscard]] Result<VmaEntry> query_vma(std::uintptr_t addr) const;

    // Returns a sorted snapshot of all active VMAs.
    [[nodiscard]] std::vector<VmaEntry> snapshot_vmas() const;

    [[nodiscard]] bool is_reserved() const noexcept { return reserved_; }
    [[nodiscard]] std::uintptr_t base() const noexcept { return base_; }
    [[nodiscard]] std::size_t size() const noexcept { return size_; }

private:
    [[nodiscard]] std::uintptr_t find_free_gap_locked(std::uintptr_t hint, std::size_t size) const noexcept;
    void insert_vma_locked(const VmaEntry& entry);
    void remove_vma_locked(std::uintptr_t addr, std::size_t size);

    mutable void* srw_lock_ = nullptr; // SRWLOCK stored inline via init helper
    std::uintptr_t base_ = 0;
    std::size_t size_ = 0;
    bool reserved_ = false;

    void* commpage_ro_section_ = nullptr;
    void* commpage_alias_section_ = nullptr;
    void* commpage_kernel_rw_ = nullptr;
    bool commpages_mapped_ = false;

    std::vector<VmaEntry> vmas_;
};

// Converts VmProt flags to Win32 PAGE_* protection constant.
[[nodiscard]] std::uint32_t vm_prot_to_win32(std::uint32_t prot) noexcept;

} // namespace winxnu::pal
