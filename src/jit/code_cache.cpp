// SPDX-License-Identifier: GPL-3.0-or-later
#include "code_cache.h"
#include "x64_emit.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstring>

namespace winxnu::jit {

namespace {

inline std::size_t align_up(std::size_t value, std::size_t alignment) noexcept {
    return (value + alignment - 1u) & ~(alignment - 1u);
}

inline std::uint64_t ibtc_hash(std::uint64_t guest_pc) noexcept {
    // Mix PC bits (ARM64 instructions are 4-byte aligned).
    const std::uint64_t h = (guest_pc >> 2) ^ (guest_pc >> 15);
    return h & static_cast<std::uint64_t>(kIbtcMask);
}

} // namespace

// ============================================================================
// CodeSlab
// ============================================================================

CodeSlab::CodeSlab(std::size_t capacity)
    : capacity_(align_up(capacity == 0 ? kDefaultSlabSize : capacity, 4096u)) {
    void* ptr = ::VirtualAlloc(nullptr, capacity_, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    base_ = static_cast<std::uint8_t*>(ptr);
}

CodeSlab::~CodeSlab() {
    if (base_ != nullptr) {
        ::VirtualFree(base_, 0, MEM_RELEASE);
        base_ = nullptr;
    }
}

CodeSlab::CodeSlab(CodeSlab&& other) noexcept
    : base_(other.base_),
      capacity_(other.capacity_),
      used_(other.used_),
      sealed_(other.sealed_) {
    other.base_ = nullptr;
    other.capacity_ = 0;
    other.used_ = 0;
    other.sealed_ = false;
}

CodeSlab& CodeSlab::operator=(CodeSlab&& other) noexcept {
    if (this != &other) {
        if (base_ != nullptr) {
            ::VirtualFree(base_, 0, MEM_RELEASE);
        }
        base_ = other.base_;
        capacity_ = other.capacity_;
        used_ = other.used_;
        sealed_ = other.sealed_;
        other.base_ = nullptr;
        other.capacity_ = 0;
        other.used_ = 0;
        other.sealed_ = false;
    }
    return *this;
}

std::uint8_t* CodeSlab::alloc(std::size_t bytes, std::size_t alignment) noexcept {
    if (base_ == nullptr || sealed_ || bytes == 0) {
        return nullptr;
    }
    const std::size_t start = align_up(used_, alignment == 0 ? 1u : alignment);
    if (start > capacity_ || bytes > capacity_ - start) {
        return nullptr;
    }
    used_ = start + bytes;
    return base_ + start;
}

bool CodeSlab::seal_rx() noexcept {
    if (base_ == nullptr) {
        return false;
    }
    if (sealed_) {
        return true;
    }
    DWORD old_protect = 0;
    if (!::VirtualProtect(base_, capacity_, PAGE_EXECUTE_READ, &old_protect)) {
        return false;
    }
    ::FlushInstructionCache(::GetCurrentProcess(), base_, used_);
    sealed_ = true;
    return true;
}

bool CodeSlab::patch_code_bytes(std::uint8_t* addr, const void* bytes, std::size_t len) noexcept {
    if (addr == nullptr || bytes == nullptr || len == 0) {
        return false;
    }
    DWORD old_protect = 0;
    if (!::VirtualProtect(addr, len, PAGE_READWRITE, &old_protect)) {
        return false;
    }
    std::memcpy(addr, bytes, len);
    DWORD unused = 0;
    const bool restored = ::VirtualProtect(addr, len, old_protect, &unused) != 0;
    ::FlushInstructionCache(::GetCurrentProcess(), addr, len);
    return restored;
}

// ============================================================================
// CodeCache
// ============================================================================

CodeCache::CodeCache(std::size_t slab_size)
    : slab_size_(slab_size == 0 ? kDefaultSlabSize : slab_size) {}

TranslatedBlock* CodeCache::publish_block(
    std::uint64_t guest_pc,
    std::uint32_t guest_size,
    const std::uint8_t* code,
    std::size_t code_size,
    std::vector<PcMapEntry> pc_map,
    std::uint8_t tier) {
    if (code == nullptr || code_size == 0) {
        return nullptr;
    }

    // Strict W^X: allocate a fresh RW slab (sized to hold the block), write, and seal RX.
    // Zero permanent RWX mappings are ever created.
    const std::size_t alloc_size = std::max(slab_size_, align_up(code_size, 4096u));
    auto slab = std::make_unique<CodeSlab>(alloc_size);
    if (!slab->is_valid()) {
        return nullptr;
    }

    std::uint8_t* dst = slab->alloc(code_size, 16);
    if (dst == nullptr) {
        return nullptr;
    }
    std::memcpy(dst, code, code_size);
    if (!slab->seal_rx()) {
        return nullptr;
    }

    const std::size_t slab_idx = slabs_.size();
    slabs_.push_back(std::move(slab));

    auto block = std::make_unique<TranslatedBlock>();
    block->guest_pc = guest_pc;
    block->guest_size = guest_size;
    block->host_code = dst;
    block->host_size = static_cast<std::uint32_t>(code_size);
    block->hit_count = 0;
    block->tier = tier;
    block->epoch = epoch_;
    block->slab_index = slab_idx;
    block->valid = true;
    block->pc_map = std::move(pc_map);

    TranslatedBlock* raw = block.get();
    blocks_[guest_pc] = std::move(block);
    all_blocks_.push_back(raw);

    const std::uint64_t first_page = guest_pc & kGuestPageMask;
    const std::uint64_t end_addr = (guest_size > 0) ? (guest_pc + guest_size - 1u) : guest_pc;
    const std::uint64_t last_page = end_addr & kGuestPageMask;
    for (std::uint64_t page = first_page; page <= last_page; page += kGuestPageSize) {
        page_map_[page].push_back(raw);
    }

    return raw;
}

TranslatedBlock* CodeCache::lookup_block(std::uint64_t guest_pc) noexcept {
    const auto it = blocks_.find(guest_pc);
    if (it == blocks_.end() || !it->second->valid) {
        return nullptr;
    }
    return it->second.get();
}

const TranslatedBlock* CodeCache::lookup_block(std::uint64_t guest_pc) const noexcept {
    const auto it = blocks_.find(guest_pc);
    if (it == blocks_.end() || !it->second->valid) {
        return nullptr;
    }
    return it->second.get();
}

bool CodeCache::lookup_guest_pc(const void* host_rip, std::uint64_t& out_guest_pc) const noexcept {
    const auto rip = reinterpret_cast<std::uintptr_t>(host_rip);
    for (const TranslatedBlock* blk : all_blocks_) {
        if (!blk->valid || blk->host_code == nullptr) {
            continue;
        }
        const auto start = reinterpret_cast<std::uintptr_t>(blk->host_code);
        const auto end = start + blk->host_size;
        if (rip < start || rip >= end) {
            continue;
        }
        const auto offset = static_cast<std::uint32_t>(rip - start);
        if (blk->pc_map.empty()) {
            out_guest_pc = blk->guest_pc;
            return true;
        }
        std::uint64_t best_pc = blk->guest_pc;
        std::uint32_t best_off = 0;
        for (const PcMapEntry& entry : blk->pc_map) {
            if (entry.host_offset <= offset && entry.host_offset >= best_off) {
                best_off = entry.host_offset;
                best_pc = entry.guest_pc;
            }
        }
        out_guest_pc = best_pc;
        return true;
    }
    return false;
}

bool CodeCache::link_direct_jump(
    std::uint8_t* patch_site,
    std::uint64_t target_guest_pc,
    const void* fallback_target) noexcept {
    if (patch_site == nullptr) {
        return false;
    }
    TranslatedBlock* target = lookup_block(target_guest_pc);
    if (target == nullptr || target->host_code == nullptr) {
        return false;
    }
    const auto next_ip = reinterpret_cast<std::uintptr_t>(patch_site) + 5u;
    const auto dst_ip = reinterpret_cast<std::uintptr_t>(target->host_code);
    const auto diff = static_cast<std::int64_t>(dst_ip) - static_cast<std::int64_t>(next_ip);
    if (diff < INT32_MIN || diff > INT32_MAX) {
        return false;
    }
    std::uint8_t patch[5]{};
    patch[0] = 0xE9u;
    const auto rel = static_cast<std::int32_t>(diff);
    std::memcpy(patch + 1, &rel, 4);
    if (!CodeSlab::patch_code_bytes(patch_site, patch, sizeof(patch))) {
        return false;
    }
    target->incoming_jumps.push_back(IncomingJumpSite{patch_site, fallback_target});
    return true;
}

std::size_t CodeCache::invalidate_guest_range(std::uint64_t start, std::uint64_t length) noexcept {
    if (length == 0) {
        return 0;
    }
    const std::uint64_t first_page = start & kGuestPageMask;
    const std::uint64_t last_page = (start + length - 1u) & kGuestPageMask;

    std::vector<TranslatedBlock*> to_invalidate;
    for (std::uint64_t page = first_page; page <= last_page; page += kGuestPageSize) {
        const auto it = page_map_.find(page);
        if (it == page_map_.end()) {
            continue;
        }
        for (TranslatedBlock* blk : it->second) {
            if (blk->valid) {
                to_invalidate.push_back(blk);
            }
        }
        page_map_.erase(it);
    }

    if (to_invalidate.empty()) {
        return 0;
    }

    std::size_t count = 0;
    for (TranslatedBlock* blk : to_invalidate) {
        if (!blk->valid) {
            continue;
        }
        blk->valid = false;
        ++count;

        for (const IncomingJumpSite& jump : blk->incoming_jumps) {
            if (jump.site == nullptr) {
                continue;
            }
            if (jump.fallback_target != nullptr) {
                const auto next_ip = reinterpret_cast<std::uintptr_t>(jump.site) + 5u;
                const auto dst_ip = reinterpret_cast<std::uintptr_t>(jump.fallback_target);
                const auto diff = static_cast<std::int64_t>(dst_ip) - static_cast<std::int64_t>(next_ip);
                if (diff >= INT32_MIN && diff <= INT32_MAX) {
                    std::uint8_t patch[5]{};
                    patch[0] = 0xE9u;
                    const auto rel = static_cast<std::int32_t>(diff);
                    std::memcpy(patch + 1, &rel, 4);
                    (void)CodeSlab::patch_code_bytes(jump.site, patch, sizeof(patch));
                    continue;
                }
            }
            static constexpr std::uint8_t kNop5[5] = {0x0F, 0x1F, 0x44, 0x00, 0x00};
            (void)CodeSlab::patch_code_bytes(jump.site, kNop5, sizeof(kNop5));
        }
        blk->incoming_jumps.clear();
        blocks_.erase(blk->guest_pc);
    }

    ++epoch_;
    return count;
}

// ============================================================================
// IBTC helpers
// ============================================================================

IbtcEntry* CodeCache::allocate_ibtc() {
    auto* table = new IbtcEntry[kIbtcEntries]{};
    return table;
}

void CodeCache::free_ibtc(IbtcEntry* table) noexcept {
    delete[] table;
}

void CodeCache::clear_ibtc(IbtcEntry* table) noexcept {
    if (table == nullptr) {
        return;
    }
    std::memset(table, 0, sizeof(IbtcEntry) * kIbtcEntries);
}

void CodeCache::ibtc_insert(IbtcEntry* table, std::uint64_t guest_pc, void* host_code) noexcept {
    if (table == nullptr) {
        return;
    }
    const std::uint64_t idx = ibtc_hash(guest_pc);
    table[idx].guest_pc = guest_pc;
    table[idx].host_code = host_code;
}

void* CodeCache::ibtc_lookup(const IbtcEntry* table, std::uint64_t guest_pc) noexcept {
    if (table == nullptr) {
        return nullptr;
    }
    const std::uint64_t idx = ibtc_hash(guest_pc);
    if (table[idx].guest_pc == guest_pc) {
        return table[idx].host_code;
    }
    return nullptr;
}

} // namespace winxnu::jit
