#pragma once

#include "common/status.h"

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace winxnu::pal {

inline constexpr std::uintptr_t kShmBase = 0x0000010000000000ULL;
inline constexpr std::uint64_t kShmSize = 8ULL * 1024ULL * 1024ULL * 1024ULL; // 8 GiB
inline constexpr std::uint32_t kShmMagic = 0x4D485358u; // "XSHM"
inline constexpr std::uint32_t kShmVersion = 1u;
inline constexpr std::size_t kShmPageSize = 64ULL * 1024ULL; // 64 KiB allocation granularity
inline constexpr std::size_t kShmSizeClasses = 16; // 32 B .. 1 MiB (2^5 .. 2^20)
inline constexpr std::size_t kShmMinAllocSize = 32;
inline constexpr std::size_t kShmMaxSmallAllocSize = 1ULL << 20; // 1 MiB
inline constexpr std::size_t kShmMaxProcs = 256;
inline constexpr std::size_t kShmMaxDmgMounts = 64;
inline constexpr std::size_t kShmMaxWaiters = 1024;
inline constexpr std::size_t kShmWaiterBuckets = 256;
inline constexpr std::size_t kShmHeaderReserve = 4ULL * 1024ULL * 1024ULL; // 4 MiB

struct ShmProcessSlot {
    std::atomic<std::uint32_t> state; // 0 = free, 1 = active
    std::uint32_t win_pid;
    std::uint32_t guest_pid;
    std::uint32_t parent_guest_pid;
    std::uint32_t flags;
    std::uint32_t reserved;
    std::uint64_t start_time_ns;
    char name[128];
};

struct ShmDmgMountSlot {
    std::atomic<std::uint32_t> state; // 0 = free, 1 = active
    std::uint32_t mount_id;
    std::uint32_t owner_win_pid;
    std::uint32_t flags;
    char dmg_path[260];
    char volume_path[260];
};

struct ShmWaiterNode {
    std::atomic<std::uint32_t> in_use;   // 0 = free, 1 = waiting
    std::uint32_t next;                  // index into waiters[], or UINT32_MAX
    std::uint32_t owner_pid;
    std::uint32_t owner_tid;
    std::uint64_t target_addr;
    std::atomic<std::uint32_t> signaled;
    std::uint32_t reserved;
};

struct ShmSizeClassHead {
    std::atomic<std::uint64_t> free_head_offset; // 0 = empty
    std::uint32_t block_size;
    std::uint32_t slab_alloc_count;
};

struct ShmLargeRunHeader {
    std::uint64_t size_bytes;
    std::uint64_t magic;
};

struct ShmLockState {
    std::atomic<std::uint32_t> owner_pid;   // 0 = unlocked
    std::atomic<std::uint32_t> waiter_hint; // non-zero if waiters may exist
};

struct ShmHeader {
    std::uint32_t magic;
    std::uint32_t version;
    std::uint64_t total_size;
    std::uint64_t base_address;
    std::atomic<std::uint64_t> bump_offset;
    std::atomic<std::uint64_t> committed_end_offset;
    std::atomic<std::uint32_t> next_event_slot;
    std::atomic<std::uint32_t> next_guest_pid;
    std::atomic<std::uint32_t> next_mount_id;
    std::uint32_t reserved0;

    ShmLockState alloc_lock;
    ShmLockState waiter_table_lock;

    char session_name[64];

    ShmSizeClassHead size_classes[kShmSizeClasses];
    std::uint32_t waiter_bucket_heads[kShmWaiterBuckets];
    ShmWaiterNode waiters[kShmMaxWaiters];

    ShmProcessSlot procs[kShmMaxProcs];
    ShmDmgMountSlot dmg_mounts[kShmMaxDmgMounts];
};

static_assert(sizeof(ShmHeader) <= kShmHeaderReserve, "ShmHeader must fit in kShmHeaderReserve");

class ShmArena {
public:
    ShmArena() = default;
    ~ShmArena();

    ShmArena(const ShmArena&) = delete;
    ShmArena& operator=(const ShmArena&) = delete;
    ShmArena(ShmArena&& other) noexcept;
    ShmArena& operator=(ShmArena&& other) noexcept;

    // Creates a new 8 GiB SEC_RESERVE Windows section mapped at kShmBase.
    [[nodiscard]] Status create(std::string_view session_name);

    // Opens an existing session SHM section and maps it at kShmBase.
    [[nodiscard]] Status open(std::string_view session_name);

    void close() noexcept;

    [[nodiscard]] bool is_open() const noexcept { return header_ != nullptr; }
    [[nodiscard]] ShmHeader* header() noexcept { return header_; }
    [[nodiscard]] const ShmHeader* header() const noexcept { return header_; }
    [[nodiscard]] std::uintptr_t base() const noexcept {
        return reinterpret_cast<std::uintptr_t>(header_);
    }
    [[nodiscard]] const std::string& session_name() const noexcept { return session_name_; }

    // Allocates memory from the 16 power-of-two size classes (32B..1MiB)
    // or the large page-run allocator for sizes > 1 MiB.
    [[nodiscard]] void* alloc(std::size_t size);
    void free(void* ptr, std::size_t size) noexcept;

    // Ensures [offset, offset + len) is committed via VirtualAlloc(MEM_COMMIT).
    [[nodiscard]] Status ensure_committed(std::uint64_t offset, std::uint64_t len);

    // Decommits a page-aligned range via VirtualFree(MEM_DECOMMIT).
    [[nodiscard]] Status decommit_range(std::uint64_t offset, std::uint64_t len);

    // Returns the thread-local auto-reset Win32 event handle and waiter slot
    // for this session (Local\WinXNU_<sess>_E<slot>).
    [[nodiscard]] Status acquire_thread_event(void** out_event, std::uint32_t* out_slot);

private:
    void* section_handle_ = nullptr;
    ShmHeader* header_ = nullptr;
    std::string session_name_;
};

// Cross-process mutex stored in SHM with dead-owner recovery (100 ms GetExitCodeProcess).
class ShmLock {
public:
    ShmLock() = default;

    // Acquires the lock. If the owning process has exited, steals the lock.
    // Returns false only if acquiring the thread waiter event failed.
    bool lock(ShmArena& arena, ShmLockState& state, std::uint32_t timeout_ms = 0xFFFFFFFFu) noexcept;

    bool try_lock(ShmLockState& state) noexcept;

    void unlock(ShmArena& arena, ShmLockState& state) noexcept;
};

// Cross-process futex backed by the SHM waiter hash table and per-thread Win32 events.
namespace ShmFutex {

// Waits while *addr == expected, up to timeout_ms (INFINITE allowed).
// Returns ErrorCode::Ok when woken or value changed, ErrorCode::Timeout on timeout.
[[nodiscard]] Status wait(ShmArena& arena,
                          std::atomic<std::uint32_t>* addr,
                          std::uint32_t expected,
                          std::uint32_t timeout_ms = 0xFFFFFFFFu) noexcept;

// Wakes up to one waiter on addr.
std::uint32_t wake_one(ShmArena& arena, std::atomic<std::uint32_t>* addr) noexcept;

// Wakes all waiters on addr.
std::uint32_t wake_all(ShmArena& arena, std::atomic<std::uint32_t>* addr) noexcept;

} // namespace ShmFutex

// Returns the Win32 section object name for the given session.
[[nodiscard]] std::string shm_section_name(std::string_view session_name);

// Returns the Win32 auto-reset event name for a session and waiter slot.
[[nodiscard]] std::string shm_event_name(std::string_view session_name, std::uint32_t slot);

} // namespace winxnu::pal
