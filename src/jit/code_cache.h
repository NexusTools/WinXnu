// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "cpu_state.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace winxnu::jit {

inline constexpr std::size_t kDefaultSlabSize = 4u * 1024u * 1024u; // 4 MiB
inline constexpr std::uint64_t kGuestPageSize = 16u * 1024u;       // 16 KiB
inline constexpr std::uint64_t kGuestPageMask = ~(kGuestPageSize - 1u);

struct PcMapEntry {
    std::uint32_t host_offset = 0;
    std::uint64_t guest_pc = 0;
};

struct IncomingJumpSite {
    std::uint8_t* site = nullptr;
    const void* fallback_target = nullptr;
};

struct TranslatedBlock {
    std::uint64_t guest_pc = 0;
    std::uint32_t guest_size = 0;
    std::uint8_t* host_code = nullptr;
    std::uint32_t host_size = 0;
    std::uint64_t hit_count = 0;
    std::uint8_t tier = 0;
    std::uint32_t epoch = 0;
    std::size_t slab_index = 0;
    bool valid = true;
    std::vector<PcMapEntry> pc_map;
    std::vector<IncomingJumpSite> incoming_jumps;
};

class CodeSlab {
public:
    explicit CodeSlab(std::size_t capacity = kDefaultSlabSize);
    ~CodeSlab();

    CodeSlab(const CodeSlab&) = delete;
    CodeSlab& operator=(const CodeSlab&) = delete;
    CodeSlab(CodeSlab&& other) noexcept;
    CodeSlab& operator=(CodeSlab&& other) noexcept;

    bool is_valid() const noexcept { return base_ != nullptr; }
    bool is_sealed() const noexcept { return sealed_; }
    std::uint8_t* base() const noexcept { return base_; }
    std::size_t capacity() const noexcept { return capacity_; }
    std::size_t used() const noexcept { return used_; }
    std::size_t remaining() const noexcept { return capacity_ - used_; }

    // Allocates aligned space while writable (RW). Returns nullptr if full or sealed.
    std::uint8_t* alloc(std::size_t bytes, std::size_t alignment = 16) noexcept;

    // Transitions slab from RW -> RX and flushes instruction cache.
    bool seal_rx() noexcept;

    // Temporarily transitions the touched page RW -> writes -> RX + FlushInstructionCache.
    static bool patch_code_bytes(std::uint8_t* addr, const void* bytes, std::size_t len) noexcept;

private:
    std::uint8_t* base_ = nullptr;
    std::size_t capacity_ = 0;
    std::size_t used_ = 0;
    bool sealed_ = false;
};

class CodeCache {
public:
    explicit CodeCache(std::size_t slab_size = kDefaultSlabSize);
    ~CodeCache() = default;

    CodeCache(const CodeCache&) = delete;
    CodeCache& operator=(const CodeCache&) = delete;

    // Allocates a W^X slab, copies emitted machine code, seals RX, and registers the block.
    TranslatedBlock* publish_block(
        std::uint64_t guest_pc,
        std::uint32_t guest_size,
        const std::uint8_t* code,
        std::size_t code_size,
        std::vector<PcMapEntry> pc_map = {},
        std::uint8_t tier = 0);

    TranslatedBlock* lookup_block(std::uint64_t guest_pc) noexcept;
    const TranslatedBlock* lookup_block(std::uint64_t guest_pc) const noexcept;

    // Maps a host RIP inside any valid TranslatedBlock back to its guest PC.
    bool lookup_guest_pc(const void* host_rip, std::uint64_t& out_guest_pc) const noexcept;

    // Links a patchable E9 rel32 jump site to target_guest_pc and tracks it for SMC unlinking.
    bool link_direct_jump(
        std::uint8_t* patch_site,
        std::uint64_t target_guest_pc,
        const void* fallback_target = nullptr) noexcept;

    // Invalidates all blocks overlapping [start, start + length) at 16 KiB page granularity.
    // Unlinks incoming direct jumps to invalidated blocks.
    std::size_t invalidate_guest_range(std::uint64_t start, std::uint64_t length) noexcept;

    std::uint32_t epoch() const noexcept { return epoch_; }
    std::size_t block_count() const noexcept { return blocks_.size(); }
    std::size_t slab_count() const noexcept { return slabs_.size(); }

    // Per-thread 8192-entry IBTC helpers.
    static IbtcEntry* allocate_ibtc();
    static void free_ibtc(IbtcEntry* table) noexcept;
    static void clear_ibtc(IbtcEntry* table) noexcept;
    static void ibtc_insert(IbtcEntry* table, std::uint64_t guest_pc, void* host_code) noexcept;
    static void* ibtc_lookup(const IbtcEntry* table, std::uint64_t guest_pc) noexcept;

private:
    std::size_t slab_size_;
    std::uint32_t epoch_ = 1;
    std::vector<std::unique_ptr<CodeSlab>> slabs_;
    std::unordered_map<std::uint64_t, std::unique_ptr<TranslatedBlock>> blocks_;
    std::unordered_map<std::uint64_t, std::vector<TranslatedBlock*>> page_map_;
    std::vector<TranslatedBlock*> all_blocks_;
};

} // namespace winxnu::jit
