#include "pal/vm_win.h"

#include "common/log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>

namespace winxnu::pal {
namespace {

std::uintptr_t align_down_16k(std::uintptr_t v) noexcept {
    return v & ~(kGuestPageSize - 1ULL);
}

std::size_t align_up_16k(std::size_t v) noexcept {
    return (v + kGuestPageSize - 1ULL) & ~(kGuestPageSize - 1ULL);
}

SRWLOCK* as_srw(void* p) noexcept {
    return static_cast<SRWLOCK*>(p);
}

struct SrwSharedGuard {
    SRWLOCK* lock;
    explicit SrwSharedGuard(SRWLOCK* l) noexcept : lock(l) { AcquireSRWLockShared(lock); }
    ~SrwSharedGuard() { ReleaseSRWLockShared(lock); }
};

struct SrwExclusiveGuard {
    SRWLOCK* lock;
    explicit SrwExclusiveGuard(SRWLOCK* l) noexcept : lock(l) { AcquireSRWLockExclusive(lock); }
    ~SrwExclusiveGuard() { ReleaseSRWLockExclusive(lock); }
};

// Splits a placeholder region so that [addr, addr + size) is isolated as its own placeholder.
bool split_placeholder_range(std::uintptr_t region_base,
                             std::size_t region_size,
                             std::uintptr_t addr,
                             std::size_t size) noexcept {
    const std::uintptr_t region_end = region_base + region_size;
    const std::uintptr_t end = addr + size;
    if (addr < region_base || end > region_end || size == 0) {
        return false;
    }

    if (addr > region_base && end < region_end) {
        // Middle of region: split at addr first, then split right piece at end.
        if (!VirtualFree(reinterpret_cast<void*>(addr), size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
            return false;
        }
        return true;
    }

    if (addr > region_base) {
        // At end of region: split at addr.
        return VirtualFree(reinterpret_cast<void*>(addr), size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) != FALSE;
    }

    if (end < region_end) {
        // At start of region: split at end.
        return VirtualFree(reinterpret_cast<void*>(addr), size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) != FALSE;
    }

    // Matches the entire placeholder already.
    return true;
}

void find_enclosing_placeholder_bounds(std::uintptr_t space_base,
                                       std::size_t space_size,
                                       const std::vector<VmaEntry>& vmas,
                                       std::uintptr_t target,
                                       std::size_t size,
                                       std::uintptr_t& out_ph_base,
                                       std::uintptr_t& out_ph_end) noexcept {
    std::uintptr_t ph_base = space_base;
    std::uintptr_t ph_end = space_base + space_size;
    for (const auto& vma : vmas) {
        const std::uintptr_t vma_end = vma.base + vma.size;
        if (vma_end <= target && vma_end > ph_base) {
            ph_base = vma_end;
        }
        if (vma.base >= target + size && vma.base < ph_end) {
            ph_end = vma.base;
        }
    }
    out_ph_base = ph_base;
    out_ph_end = ph_end;
}

void coalesce_placeholder_neighbors(std::uintptr_t ph_base,
                                    std::size_t ph_size,
                                    std::size_t unmapped_size) noexcept {
    if (ph_size > unmapped_size) {
        (void)VirtualFree(reinterpret_cast<void*>(ph_base), ph_size, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS);
    }
}

} // namespace

std::uint32_t vm_prot_to_win32(std::uint32_t prot) noexcept {
    const bool r = (prot & kVmProtRead) != 0;
    const bool w = (prot & kVmProtWrite) != 0;
    const bool x = (prot & kVmProtExec) != 0;

    if (x) {
        if (w) return PAGE_EXECUTE_READWRITE;
        if (r) return PAGE_EXECUTE_READ;
        return PAGE_EXECUTE;
    }
    if (w) return PAGE_READWRITE;
    if (r) return PAGE_READONLY;
    return PAGE_NOACCESS;
}

VmSpace::VmSpace() noexcept {
    auto* lock = new SRWLOCK;
    InitializeSRWLock(lock);
    srw_lock_ = lock;
}

VmSpace::~VmSpace() {
    release_all();
    delete as_srw(srw_lock_);
    srw_lock_ = nullptr;
}

Status VmSpace::reserve_guest_space(std::uintptr_t base, std::size_t size) {
    SrwExclusiveGuard guard(as_srw(srw_lock_));
    if (reserved_) {
        return Status::Error(ErrorCode::AlreadyExists, "VmSpace already reserved");
    }
    if (size == 0 || (base % kGuestPageSize) != 0 || (size % kGuestPageSize) != 0) {
        return Status::Error(ErrorCode::InvalidArgument, "Guest space must be 16 KiB aligned and non-empty");
    }

    void* ptr = VirtualAlloc2(
        GetCurrentProcess(),
        reinterpret_cast<void*>(base),
        size,
        MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
        PAGE_NOACCESS,
        nullptr,
        0);
    if (ptr == nullptr) {
        return Status::Error(ErrorCode::OsError, "VirtualAlloc2 placeholder reserve failed", GetLastError());
    }

    base_ = reinterpret_cast<std::uintptr_t>(ptr);
    size_ = size;
    reserved_ = true;
    WINXNU_LOG(LogChannel::Vm, "Reserved guest VA placeholder [0x%llx, 0x%llx)",
               static_cast<unsigned long long>(base_),
               static_cast<unsigned long long>(base_ + size_));
    return Status::Ok();
}

void VmSpace::release_all() noexcept {
    SrwExclusiveGuard guard(as_srw(srw_lock_));

    for (const auto& vma : vmas_) {
        if (vma.kind == VmaKind::Anonymous) {
            VirtualFree(reinterpret_cast<void*>(vma.base), vma.size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER);
        } else if (vma.kind == VmaKind::Section || vma.kind == VmaKind::CommPage) {
            UnmapViewOfFile2(GetCurrentProcess(), reinterpret_cast<void*>(vma.base), MEM_PRESERVE_PLACEHOLDER);
        }
    }
    vmas_.clear();

    if (commpages_mapped_) {
        UnmapViewOfFile2(GetCurrentProcess(), reinterpret_cast<void*>(kCommPageRoBase), MEM_PRESERVE_PLACEHOLDER);
        UnmapViewOfFile2(GetCurrentProcess(), reinterpret_cast<void*>(kCommPageAliasBase), MEM_PRESERVE_PLACEHOLDER);
        (void)VirtualFree(reinterpret_cast<void*>(kCommPageRegionBase), kCommPageRegionSize, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS);
        VirtualFree(reinterpret_cast<void*>(kCommPageRegionBase), 0, MEM_RELEASE);
        commpages_mapped_ = false;
    }
    if (commpage_kernel_rw_ != nullptr) {
        UnmapViewOfFile(commpage_kernel_rw_);
        commpage_kernel_rw_ = nullptr;
    }
    if (commpage_ro_section_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(commpage_ro_section_));
        commpage_ro_section_ = nullptr;
    }
    if (commpage_alias_section_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(commpage_alias_section_));
        commpage_alias_section_ = nullptr;
    }

    if (reserved_) {
        (void)VirtualFree(reinterpret_cast<void*>(base_), size_, MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS);
        VirtualFree(reinterpret_cast<void*>(base_), 0, MEM_RELEASE);
        base_ = 0;
        size_ = 0;
        reserved_ = false;
    }
}

std::uintptr_t VmSpace::find_free_gap_locked(std::uintptr_t hint, std::size_t size) const noexcept {
    std::uintptr_t cursor = (hint >= base_ && hint < base_ + size_) ? align_down_16k(hint) : base_;
    const std::uintptr_t limit = base_ + size_;

    for (const auto& vma : vmas_) {
        if (vma.base + vma.size <= cursor) {
            continue;
        }
        if (cursor + size <= vma.base) {
            return cursor;
        }
        cursor = vma.base + vma.size;
        if (cursor > limit || size > limit - cursor) {
            return 0;
        }
    }

    if (cursor <= limit && size <= limit - cursor) {
        return cursor;
    }
    return 0;
}

void VmSpace::insert_vma_locked(const VmaEntry& entry) {
    auto it = std::lower_bound(
        vmas_.begin(), vmas_.end(), entry.base,
        [](const VmaEntry& a, std::uintptr_t b) { return a.base < b; });
    vmas_.insert(it, entry);
}

void VmSpace::remove_vma_locked(std::uintptr_t addr, std::size_t size) {
    const std::uintptr_t end = addr + size;
    vmas_.erase(
        std::remove_if(vmas_.begin(), vmas_.end(), [addr, end](const VmaEntry& v) {
            return v.base >= addr && (v.base + v.size) <= end;
        }),
        vmas_.end());
}

Result<std::uintptr_t> VmSpace::alloc_anon(std::uintptr_t hint,
                                           std::size_t size,
                                           std::uint32_t prot) {
    if (size == 0) {
        return Status::Error(ErrorCode::InvalidArgument, "alloc_anon size must be non-zero");
    }
    const std::size_t aligned_size = align_up_16k(size);

    SrwExclusiveGuard guard(as_srw(srw_lock_));
    if (!reserved_) {
        return Status::Error(ErrorCode::InvalidArgument, "VmSpace not reserved");
    }

    const std::uintptr_t target = find_free_gap_locked(hint, aligned_size);
    if (target == 0) {
        return Status::Error(ErrorCode::OutOfMemory, "No free guest VA gap for alloc_anon");
    }

    // Find enclosing placeholder bounds.
    std::uintptr_t ph_base = 0;
    std::uintptr_t ph_end = 0;
    find_enclosing_placeholder_bounds(base_, size_, vmas_, target, aligned_size, ph_base, ph_end);

    if (!split_placeholder_range(ph_base, ph_end - ph_base, target, aligned_size)) {
        return Status::Error(ErrorCode::OsError, "Failed to split placeholder for alloc_anon", GetLastError());
    }

    const DWORD win_prot = static_cast<DWORD>(vm_prot_to_win32(prot));
    void* mem = VirtualAlloc2(
        GetCurrentProcess(),
        reinterpret_cast<void*>(target),
        aligned_size,
        MEM_RESERVE | MEM_COMMIT | MEM_REPLACE_PLACEHOLDER,
        win_prot,
        nullptr,
        0);
    if (mem == nullptr) {
        const DWORD err = GetLastError();
        coalesce_placeholder_neighbors(ph_base, ph_end - ph_base, aligned_size);
        return Status::Error(ErrorCode::OsError, "VirtualAlloc2 MEM_REPLACE_PLACEHOLDER failed", err);
    }

    VmaEntry entry{};
    entry.base = target;
    entry.size = aligned_size;
    entry.prot = prot;
    entry.kind = VmaKind::Anonymous;
    insert_vma_locked(entry);
    return target;
}

Result<std::uintptr_t> VmSpace::map_section(std::uintptr_t hint,
                                            std::size_t size,
                                            void* section_handle,
                                            std::uint64_t section_offset,
                                            std::uint32_t prot) {
    if (size == 0 || section_handle == nullptr) {
        return Status::Error(ErrorCode::InvalidArgument, "Invalid map_section arguments");
    }
    const std::size_t aligned_size = align_up_16k(size);

    SrwExclusiveGuard guard(as_srw(srw_lock_));
    if (!reserved_) {
        return Status::Error(ErrorCode::InvalidArgument, "VmSpace not reserved");
    }

    const std::uintptr_t target = find_free_gap_locked(hint, aligned_size);
    if (target == 0) {
        return Status::Error(ErrorCode::OutOfMemory, "No free guest VA gap for map_section");
    }

    std::uintptr_t ph_base = 0;
    std::uintptr_t ph_end = 0;
    find_enclosing_placeholder_bounds(base_, size_, vmas_, target, aligned_size, ph_base, ph_end);

    if (!split_placeholder_range(ph_base, ph_end - ph_base, target, aligned_size)) {
        return Status::Error(ErrorCode::OsError, "Failed to split placeholder for map_section", GetLastError());
    }

    const ULONG win_prot = static_cast<ULONG>(vm_prot_to_win32(prot));
    void* view = MapViewOfFile3(
        static_cast<HANDLE>(section_handle),
        GetCurrentProcess(),
        reinterpret_cast<void*>(target),
        section_offset,
        aligned_size,
        MEM_REPLACE_PLACEHOLDER,
        win_prot,
        nullptr,
        0);
    if (view == nullptr) {
        const DWORD err = GetLastError();
        coalesce_placeholder_neighbors(ph_base, ph_end - ph_base, aligned_size);
        return Status::Error(ErrorCode::OsError, "MapViewOfFile3 MEM_REPLACE_PLACEHOLDER failed", err);
    }

    VmaEntry entry{};
    entry.base = target;
    entry.size = aligned_size;
    entry.prot = prot;
    entry.kind = VmaKind::Section;
    entry.section_handle = section_handle;
    entry.section_offset = section_offset;
    insert_vma_locked(entry);
    return target;
}

Status VmSpace::protect(std::uintptr_t addr, std::size_t size, std::uint32_t prot) {
    if (size == 0) {
        return Status::Error(ErrorCode::InvalidArgument, "protect size must be non-zero");
    }
    const std::uintptr_t aligned_addr = align_down_16k(addr);
    const std::size_t aligned_size = align_up_16k((addr - aligned_addr) + size);

    SrwExclusiveGuard guard(as_srw(srw_lock_));
    DWORD old_prot = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(aligned_addr),
                        aligned_size,
                        static_cast<DWORD>(vm_prot_to_win32(prot)),
                        &old_prot)) {
        return Status::Error(ErrorCode::OsError, "VirtualProtect failed", GetLastError());
    }

    for (auto& vma : vmas_) {
        if (vma.base <= aligned_addr && (vma.base + vma.size) >= (aligned_addr + aligned_size)) {
            vma.prot = prot;
        }
    }
    return Status::Ok();
}

Status VmSpace::unmap(std::uintptr_t addr, std::size_t size) {
    if (size == 0) {
        return Status::Error(ErrorCode::InvalidArgument, "unmap size must be non-zero");
    }
    const std::uintptr_t aligned_addr = align_down_16k(addr);
    const std::size_t aligned_size = align_up_16k((addr - aligned_addr) + size);

    SrwExclusiveGuard guard(as_srw(srw_lock_));
    auto it = std::find_if(vmas_.begin(), vmas_.end(), [aligned_addr](const VmaEntry& v) {
        return v.base == aligned_addr;
    });
    if (it == vmas_.end()) {
        return Status::Error(ErrorCode::NotFound, "VMA not found for unmap");
    }

    const VmaKind kind = it->kind;
    if (kind == VmaKind::Anonymous) {
        if (!VirtualFree(reinterpret_cast<void*>(aligned_addr), it->size, MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
            return Status::Error(ErrorCode::OsError, "VirtualFree MEM_PRESERVE_PLACEHOLDER failed", GetLastError());
        }
    } else {
        if (!UnmapViewOfFile2(GetCurrentProcess(),
                              reinterpret_cast<void*>(aligned_addr),
                              MEM_PRESERVE_PLACEHOLDER)) {
            return Status::Error(ErrorCode::OsError, "UnmapViewOfFile2 MEM_PRESERVE_PLACEHOLDER failed", GetLastError());
        }
    }

    const std::size_t vma_size = it->size;
    remove_vma_locked(aligned_addr, aligned_size);
    std::uintptr_t ph_base = 0;
    std::uintptr_t ph_end = 0;
    find_enclosing_placeholder_bounds(base_, size_, vmas_, aligned_addr, vma_size, ph_base, ph_end);
    coalesce_placeholder_neighbors(ph_base, ph_end - ph_base, vma_size);
    return Status::Ok();
}

Status VmSpace::map_commpages(void** kernel_rw_out) {
    if (kernel_rw_out == nullptr) {
        return Status::Error(ErrorCode::InvalidArgument, "kernel_rw_out must not be null");
    }

    SrwExclusiveGuard guard(as_srw(srw_lock_));
    if (commpages_mapped_) {
        *kernel_rw_out = commpage_kernel_rw_;
        return Status::Ok();
    }

    // Reserve the 64 KiB placeholder region covering 0xFFFFF4000 and 0xFFFFFC000.
    void* region = VirtualAlloc2(
        GetCurrentProcess(),
        reinterpret_cast<void*>(kCommPageRegionBase),
        kCommPageRegionSize,
        MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
        PAGE_NOACCESS,
        nullptr,
        0);
    if (region == nullptr) {
        return Status::Error(ErrorCode::OsError, "VirtualAlloc2 commpage region failed", GetLastError());
    }

    // Split out 0xFFFFF4000 (16 KiB) and 0xFFFFFC000 (16 KiB).
    if (!VirtualFree(reinterpret_cast<void*>(kCommPageRoBase),
                     kGuestPageSize,
                     MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER) ||
        !VirtualFree(reinterpret_cast<void*>(kCommPageAliasBase),
                     kGuestPageSize,
                     MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
        const DWORD err = GetLastError();
        VirtualFree(region, 0, MEM_RELEASE);
        return Status::Error(ErrorCode::OsError, "Failed to split commpage placeholders", err);
    }

    HANDLE ro_sec = CreateFileMappingW(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, static_cast<DWORD>(kGuestPageSize), nullptr);
    HANDLE alias_sec = CreateFileMappingW(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, static_cast<DWORD>(kGuestPageSize), nullptr);
    if (ro_sec == nullptr || alias_sec == nullptr) {
        const DWORD err = GetLastError();
        if (ro_sec) CloseHandle(ro_sec);
        if (alias_sec) CloseHandle(alias_sec);
        VirtualFree(region, 0, MEM_RELEASE);
        return Status::Error(ErrorCode::OsError, "CreateFileMappingW for commpages failed", err);
    }

    void* ro_view = MapViewOfFile3(
        ro_sec, GetCurrentProcess(), reinterpret_cast<void*>(kCommPageRoBase),
        0, kGuestPageSize, MEM_REPLACE_PLACEHOLDER, PAGE_READONLY, nullptr, 0);
    void* alias_ro_view = MapViewOfFile3(
        alias_sec, GetCurrentProcess(), reinterpret_cast<void*>(kCommPageAliasBase),
        0, kGuestPageSize, MEM_REPLACE_PLACEHOLDER, PAGE_READONLY, nullptr, 0);
    void* kernel_rw = MapViewOfFile(alias_sec, FILE_MAP_ALL_ACCESS, 0, 0, kGuestPageSize);

    if (ro_view == nullptr || alias_ro_view == nullptr || kernel_rw == nullptr) {
        const DWORD err = GetLastError();
        if (ro_view) UnmapViewOfFile(ro_view);
        if (alias_ro_view) UnmapViewOfFile(alias_ro_view);
        if (kernel_rw) UnmapViewOfFile(kernel_rw);
        CloseHandle(ro_sec);
        CloseHandle(alias_sec);
        VirtualFree(region, 0, MEM_RELEASE);
        return Status::Error(ErrorCode::OsError, "MapViewOfFile3 for commpages failed", err);
    }

    commpage_ro_section_ = ro_sec;
    commpage_alias_section_ = alias_sec;
    commpage_kernel_rw_ = kernel_rw;
    commpages_mapped_ = true;

    *kernel_rw_out = kernel_rw;
    return Status::Ok();
}

Result<VmaEntry> VmSpace::query_vma(std::uintptr_t addr) const {
    SrwSharedGuard guard(as_srw(srw_lock_));
    for (const auto& vma : vmas_) {
        if (addr >= vma.base && addr < vma.base + vma.size) {
            return vma;
        }
    }
    return Status::Error(ErrorCode::NotFound, "No VMA covers requested address");
}

std::vector<VmaEntry> VmSpace::snapshot_vmas() const {
    SrwSharedGuard guard(as_srw(srw_lock_));
    return vmas_;
}

} // namespace winxnu::pal
