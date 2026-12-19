#include "pal/shm_win.h"

#include "common/log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cstring>
#include <utility>

namespace winxnu::pal {
namespace {

constexpr std::uint32_t kInvalidIndex = 0xFFFFFFFFu;
constexpr std::uint64_t kLargeRunMagic = 0x4C52474552554E31ULL; // "LRGERUN1"
constexpr std::uint32_t kDeadOwnerPollMs = 100u;

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::uint64_t align_up(std::uint64_t val, std::uint64_t align) noexcept {
    return (val + align - 1ULL) & ~(align - 1ULL);
}

std::size_t size_to_class(std::size_t size) noexcept {
    if (size <= kShmMinAllocSize) {
        return 0;
    }
    std::size_t cls = 0;
    std::size_t block = kShmMinAllocSize;
    while (block < size && cls + 1 < kShmSizeClasses) {
        block <<= 1;
        ++cls;
    }
    return cls;
}

std::size_t class_block_size(std::size_t cls) noexcept {
    return kShmMinAllocSize << cls;
}

std::uint32_t hash_addr(std::uint64_t addr) noexcept {
    addr ^= addr >> 33;
    addr *= 0xff51afd7ed558ccdULL;
    addr ^= addr >> 33;
    return static_cast<std::uint32_t>(addr % kShmWaiterBuckets);
}

bool is_process_alive(std::uint32_t pid) noexcept {
    if (pid == 0) {
        return false;
    }
    if (pid == GetCurrentProcessId()) {
        return true;
    }
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (h == nullptr) {
        return GetLastError() == ERROR_ACCESS_DENIED;
    }
    DWORD exit_code = 0;
    const BOOL ok = GetExitCodeProcess(h, &exit_code);
    CloseHandle(h);
    return ok && exit_code == STILL_ACTIVE;
}

void raw_spin_lock(ShmLockState& lock) noexcept {
    const std::uint32_t me = GetCurrentProcessId();
    for (;;) {
        std::uint32_t expected = 0;
        if (lock.owner_pid.compare_exchange_weak(
                expected, me, std::memory_order_acquire, std::memory_order_relaxed)) {
            return;
        }
        if (expected != me && !is_process_alive(expected)) {
            if (lock.owner_pid.compare_exchange_strong(
                    expected, me, std::memory_order_acquire, std::memory_order_relaxed)) {
                return;
            }
        }
        SwitchToThread();
    }
}

void raw_spin_unlock(ShmLockState& lock) noexcept {
    lock.owner_pid.store(0, std::memory_order_release);
}

struct ThreadEventCache {
    HANDLE handle = nullptr;
    std::uint32_t slot = kInvalidIndex;
    std::string session;

    ~ThreadEventCache() {
        if (handle != nullptr) {
            CloseHandle(handle);
            handle = nullptr;
        }
    }
};

thread_local ThreadEventCache t_event_cache;

HANDLE open_or_create_event(const std::string& name) noexcept {
    const std::wstring wname = utf8_to_wide(name);
    return CreateEventW(nullptr, FALSE /* auto-reset */, FALSE /* initial */, wname.c_str());
}

void signal_waiter_slot(ShmArena& arena, std::uint32_t slot) noexcept {
    const std::string name = shm_event_name(arena.session_name(), slot);
    const std::wstring wname = utf8_to_wide(name);
    HANDLE h = OpenEventW(EVENT_MODIFY_STATE, FALSE, wname.c_str());
    if (h == nullptr) {
        h = CreateEventW(nullptr, FALSE, FALSE, wname.c_str());
    }
    if (h != nullptr) {
        SetEvent(h);
        CloseHandle(h);
    }
}

void waiter_list_insert(ShmArena& arena, std::uint32_t slot, std::uint64_t target_addr) noexcept {
    ShmHeader* hdr = arena.header();
    const std::uint32_t bucket = hash_addr(target_addr);
    raw_spin_lock(hdr->waiter_table_lock);
    ShmWaiterNode& node = hdr->waiters[slot];
    node.owner_pid = GetCurrentProcessId();
    node.owner_tid = GetCurrentThreadId();
    node.target_addr = target_addr;
    node.signaled.store(0, std::memory_order_relaxed);
    node.in_use.store(1, std::memory_order_relaxed);
    node.next = hdr->waiter_bucket_heads[bucket];
    hdr->waiter_bucket_heads[bucket] = slot;
    raw_spin_unlock(hdr->waiter_table_lock);
}

void waiter_list_remove(ShmArena& arena, std::uint32_t slot, std::uint64_t target_addr) noexcept {
    ShmHeader* hdr = arena.header();
    const std::uint32_t bucket = hash_addr(target_addr);
    raw_spin_lock(hdr->waiter_table_lock);
    std::uint32_t* cur = &hdr->waiter_bucket_heads[bucket];
    while (*cur != kInvalidIndex) {
        if (*cur == slot) {
            *cur = hdr->waiters[slot].next;
            break;
        }
        cur = &hdr->waiters[*cur].next;
    }
    hdr->waiters[slot].next = kInvalidIndex;
    hdr->waiters[slot].in_use.store(0, std::memory_order_relaxed);
    raw_spin_unlock(hdr->waiter_table_lock);
}

std::uint32_t waiter_list_wake(ShmArena& arena, std::uint64_t target_addr, bool wake_all) noexcept {
    ShmHeader* hdr = arena.header();
    const std::uint32_t bucket = hash_addr(target_addr);
    std::uint32_t woken = 0;

    raw_spin_lock(hdr->waiter_table_lock);
    std::uint32_t idx = hdr->waiter_bucket_heads[bucket];
    while (idx != kInvalidIndex) {
        ShmWaiterNode& node = hdr->waiters[idx];
        const std::uint32_t next = node.next;
        if (node.in_use.load(std::memory_order_relaxed) != 0 && node.target_addr == target_addr) {
            if (node.signaled.exchange(1, std::memory_order_release) == 0) {
                signal_waiter_slot(arena, idx);
                ++woken;
                if (!wake_all) {
                    break;
                }
            }
        }
        idx = next;
    }
    raw_spin_unlock(hdr->waiter_table_lock);
    return woken;
}

} // namespace

std::string shm_section_name(std::string_view session_name) {
    return std::string("Local\\WinXNU_SHM_") + std::string(session_name);
}

std::string shm_event_name(std::string_view session_name, std::uint32_t slot) {
    return std::string("Local\\WinXNU_") + std::string(session_name) + "_E" + std::to_string(slot);
}

ShmArena::~ShmArena() {
    close();
}

ShmArena::ShmArena(ShmArena&& other) noexcept
    : section_handle_(std::exchange(other.section_handle_, nullptr)),
      header_(std::exchange(other.header_, nullptr)),
      session_name_(std::move(other.session_name_)) {}

ShmArena& ShmArena::operator=(ShmArena&& other) noexcept {
    if (this != &other) {
        close();
        section_handle_ = std::exchange(other.section_handle_, nullptr);
        header_ = std::exchange(other.header_, nullptr);
        session_name_ = std::move(other.session_name_);
    }
    return *this;
}

Status ShmArena::create(std::string_view session_name) {
    close();
    if (session_name.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "session_name must not be empty");
    }

    const std::string sec_name = shm_section_name(session_name);
    const std::wstring wsec = utf8_to_wide(sec_name);

    const DWORD size_high = static_cast<DWORD>(kShmSize >> 32);
    const DWORD size_low = static_cast<DWORD>(kShmSize & 0xFFFFFFFFULL);

    HANDLE sec = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE | SEC_RESERVE,
        size_high,
        size_low,
        wsec.c_str());
    if (sec == nullptr) {
        return Status::Error(ErrorCode::OsError, "CreateFileMappingW SEC_RESERVE failed", GetLastError());
    }

    void* view = MapViewOfFileEx(
        sec,
        FILE_MAP_ALL_ACCESS,
        0,
        0,
        static_cast<SIZE_T>(kShmSize),
        reinterpret_cast<void*>(kShmBase));
    if (view == nullptr) {
        const DWORD err = GetLastError();
        CloseHandle(sec);
        return Status::Error(ErrorCode::OsError, "MapViewOfFileEx at kShmBase failed", err);
    }

    // Commit header region.
    if (VirtualAlloc(view, kShmHeaderReserve, MEM_COMMIT, PAGE_READWRITE) == nullptr) {
        const DWORD err = GetLastError();
        UnmapViewOfFile(view);
        CloseHandle(sec);
        return Status::Error(ErrorCode::OutOfMemory, "VirtualAlloc header commit failed", err);
    }

    section_handle_ = sec;
    header_ = static_cast<ShmHeader*>(view);
    session_name_ = std::string(session_name);

    std::memset(header_, 0, sizeof(ShmHeader));
    header_->magic = kShmMagic;
    header_->version = kShmVersion;
    header_->total_size = kShmSize;
    header_->base_address = static_cast<std::uint64_t>(kShmBase);
    header_->bump_offset.store(kShmHeaderReserve, std::memory_order_relaxed);
    header_->committed_end_offset.store(kShmHeaderReserve, std::memory_order_relaxed);
    header_->next_event_slot.store(0, std::memory_order_relaxed);
    header_->next_guest_pid.store(100, std::memory_order_relaxed);
    header_->next_mount_id.store(1, std::memory_order_relaxed);

    const std::size_t copy_len = std::min(session_name.size(), sizeof(header_->session_name) - 1);
    std::memcpy(header_->session_name, session_name.data(), copy_len);
    header_->session_name[copy_len] = '\0';

    for (std::size_t i = 0; i < kShmSizeClasses; ++i) {
        header_->size_classes[i].free_head_offset.store(0, std::memory_order_relaxed);
        header_->size_classes[i].block_size = static_cast<std::uint32_t>(class_block_size(i));
        header_->size_classes[i].slab_alloc_count = 0;
    }
    for (std::size_t i = 0; i < kShmWaiterBuckets; ++i) {
        header_->waiter_bucket_heads[i] = kInvalidIndex;
    }
    for (std::size_t i = 0; i < kShmMaxWaiters; ++i) {
        header_->waiters[i].next = kInvalidIndex;
    }

    WINXNU_LOG(LogChannel::Shm, "Created SHM arena '%s' at 0x%llx (%llu GiB)",
               session_name_.c_str(),
               static_cast<unsigned long long>(kShmBase),
               static_cast<unsigned long long>(kShmSize / (1024ULL * 1024ULL * 1024ULL)));
    return Status::Ok();
}

Status ShmArena::open(std::string_view session_name) {
    close();
    if (session_name.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "session_name must not be empty");
    }

    const std::string sec_name = shm_section_name(session_name);
    const std::wstring wsec = utf8_to_wide(sec_name);

    HANDLE sec = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, wsec.c_str());
    if (sec == nullptr) {
        return Status::Error(ErrorCode::NotFound, "OpenFileMappingW failed", GetLastError());
    }

    void* view = MapViewOfFileEx(
        sec,
        FILE_MAP_ALL_ACCESS,
        0,
        0,
        static_cast<SIZE_T>(kShmSize),
        reinterpret_cast<void*>(kShmBase));
    if (view == nullptr) {
        const DWORD err = GetLastError();
        CloseHandle(sec);
        return Status::Error(ErrorCode::OsError, "MapViewOfFileEx at kShmBase failed", err);
    }

    auto* hdr = static_cast<ShmHeader*>(view);
    if (hdr->magic != kShmMagic || hdr->version != kShmVersion) {
        UnmapViewOfFile(view);
        CloseHandle(sec);
        return Status::Error(ErrorCode::ProtocolError, "SHM header magic/version mismatch");
    }

    section_handle_ = sec;
    header_ = hdr;
    session_name_ = std::string(session_name);
    return Status::Ok();
}

void ShmArena::close() noexcept {
    if (header_ != nullptr) {
        UnmapViewOfFile(header_);
        header_ = nullptr;
    }
    if (section_handle_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(section_handle_));
        section_handle_ = nullptr;
    }
    session_name_.clear();
}

Status ShmArena::ensure_committed(std::uint64_t offset, std::uint64_t len) {
    if (header_ == nullptr) {
        return Status::Error(ErrorCode::InvalidArgument, "SHM arena is not open");
    }
    if (offset > kShmSize || len > kShmSize - offset) {
        return Status::Error(ErrorCode::OutOfMemory, "SHM commit range out of bounds");
    }
    const std::uint64_t start = offset & ~(kShmPageSize - 1ULL);
    const std::uint64_t end = align_up(offset + len, kShmPageSize);
    if (end <= start) {
        return Status::Ok();
    }
    void* addr = reinterpret_cast<void*>(base() + start);
    if (VirtualAlloc(addr, static_cast<SIZE_T>(end - start), MEM_COMMIT, PAGE_READWRITE) == nullptr) {
        return Status::Error(ErrorCode::OutOfMemory, "VirtualAlloc MEM_COMMIT failed", GetLastError());
    }

    std::uint64_t cur = header_->committed_end_offset.load(std::memory_order_relaxed);
    while (end > cur &&
           !header_->committed_end_offset.compare_exchange_weak(
               cur, end, std::memory_order_release, std::memory_order_relaxed)) {
    }
    return Status::Ok();
}

Status ShmArena::decommit_range(std::uint64_t offset, std::uint64_t len) {
    if (header_ == nullptr) {
        return Status::Error(ErrorCode::InvalidArgument, "SHM arena is not open");
    }
    if (offset < kShmHeaderReserve || offset > kShmSize || len > kShmSize - offset) {
        return Status::Error(ErrorCode::InvalidArgument, "Invalid SHM decommit range");
    }
    const std::uint64_t start = align_up(offset, kShmPageSize);
    const std::uint64_t end = (offset + len) & ~(kShmPageSize - 1ULL);
    if (end <= start) {
        return Status::Ok();
    }
    void* addr = reinterpret_cast<void*>(base() + start);
    if (!VirtualFree(addr, static_cast<SIZE_T>(end - start), MEM_DECOMMIT)) {
        return Status::Error(ErrorCode::OsError, "VirtualFree MEM_DECOMMIT failed", GetLastError());
    }
    return Status::Ok();
}

void* ShmArena::alloc(std::size_t size) {
    if (header_ == nullptr || size == 0) {
        return nullptr;
    }

    ShmLock guard;
    if (!guard.lock(*this, header_->alloc_lock)) {
        return nullptr;
    }

    void* result = nullptr;
    if (size <= kShmMaxSmallAllocSize) {
        const std::size_t cls = size_to_class(size);
        ShmSizeClassHead& head = header_->size_classes[cls];
        const std::uint64_t free_off = head.free_head_offset.load(std::memory_order_relaxed);
        if (free_off != 0) {
            void* ptr = reinterpret_cast<void*>(base() + free_off);
            std::uint64_t next_off = 0;
            std::memcpy(&next_off, ptr, sizeof(next_off));
            head.free_head_offset.store(next_off, std::memory_order_relaxed);
            result = ptr;
        } else {
            const std::uint64_t block_size = class_block_size(cls);
            const std::uint64_t cur = header_->bump_offset.load(std::memory_order_relaxed);
            const std::uint64_t aligned = align_up(cur, std::min<std::uint64_t>(block_size, kShmPageSize));
            if (aligned + block_size <= kShmSize && ensure_committed(aligned, block_size).ok()) {
                header_->bump_offset.store(aligned + block_size, std::memory_order_relaxed);
                ++head.slab_alloc_count;
                result = reinterpret_cast<void*>(base() + aligned);
            }
        }
    } else {
        // Large page-run allocator.
        const std::uint64_t total = align_up(sizeof(ShmLargeRunHeader) + size, kShmPageSize);
        const std::uint64_t cur = align_up(header_->bump_offset.load(std::memory_order_relaxed), kShmPageSize);
        if (cur + total <= kShmSize && ensure_committed(cur, total).ok()) {
            header_->bump_offset.store(cur + total, std::memory_order_relaxed);
            auto* run = reinterpret_cast<ShmLargeRunHeader*>(base() + cur);
            run->size_bytes = total;
            run->magic = kLargeRunMagic;
            result = reinterpret_cast<void*>(base() + cur + sizeof(ShmLargeRunHeader));
        }
    }

    guard.unlock(*this, header_->alloc_lock);
    return result;
}

void ShmArena::free(void* ptr, std::size_t size) noexcept {
    if (header_ == nullptr || ptr == nullptr || size == 0) {
        return;
    }
    const std::uintptr_t addr = reinterpret_cast<std::uintptr_t>(ptr);
    if (addr < base() + kShmHeaderReserve || addr >= base() + kShmSize) {
        return;
    }

    ShmLock guard;
    if (!guard.lock(*this, header_->alloc_lock)) {
        return;
    }

    if (size <= kShmMaxSmallAllocSize) {
        const std::size_t cls = size_to_class(size);
        ShmSizeClassHead& head = header_->size_classes[cls];
        const std::uint64_t prev_off = head.free_head_offset.load(std::memory_order_relaxed);
        std::memcpy(ptr, &prev_off, sizeof(prev_off));
        head.free_head_offset.store(addr - base(), std::memory_order_relaxed);
    } else {
        const std::uintptr_t run_addr = addr - sizeof(ShmLargeRunHeader);
        auto* run = reinterpret_cast<ShmLargeRunHeader*>(run_addr);
        if (run->magic == kLargeRunMagic && run->size_bytes >= kShmPageSize) {
            run->magic = 0;
            (void)decommit_range(run_addr - base(), run->size_bytes);
        }
    }

    guard.unlock(*this, header_->alloc_lock);
}

Status ShmArena::acquire_thread_event(void** out_event, std::uint32_t* out_slot) {
    if (header_ == nullptr || out_event == nullptr || out_slot == nullptr) {
        return Status::Error(ErrorCode::InvalidArgument, "Invalid acquire_thread_event argument");
    }

    if (t_event_cache.handle != nullptr && t_event_cache.session == session_name_) {
        *out_event = t_event_cache.handle;
        *out_slot = t_event_cache.slot;
        return Status::Ok();
    }

    if (t_event_cache.handle != nullptr) {
        CloseHandle(t_event_cache.handle);
        t_event_cache.handle = nullptr;
    }

    const std::uint32_t slot = header_->next_event_slot.fetch_add(1, std::memory_order_relaxed) % kShmMaxWaiters;
    const std::string ev_name = shm_event_name(session_name_, slot);
    HANDLE h = open_or_create_event(ev_name);
    if (h == nullptr) {
        return Status::Error(ErrorCode::OsError, "CreateEventW for SHM waiter failed", GetLastError());
    }

    t_event_cache.handle = h;
    t_event_cache.slot = slot;
    t_event_cache.session = session_name_;
    *out_event = h;
    *out_slot = slot;
    return Status::Ok();
}

bool ShmLock::try_lock(ShmLockState& state) noexcept {
    const std::uint32_t me = GetCurrentProcessId();
    std::uint32_t expected = 0;
    return state.owner_pid.compare_exchange_strong(
        expected, me, std::memory_order_acquire, std::memory_order_relaxed);
}

bool ShmLock::lock(ShmArena& arena, ShmLockState& state, std::uint32_t timeout_ms) noexcept {
    const std::uint32_t me = GetCurrentProcessId();
    const ULONGLONG start_tick = GetTickCount64();

    // Fast path: uncontended CAS.
    std::uint32_t expected = 0;
    if (state.owner_pid.compare_exchange_strong(
            expected, me, std::memory_order_acquire, std::memory_order_relaxed)) {
        return true;
    }

    void* ev_void = nullptr;
    std::uint32_t slot = kInvalidIndex;
    if (!arena.acquire_thread_event(&ev_void, &slot).ok()) {
        return false;
    }
    HANDLE ev = static_cast<HANDLE>(ev_void);
    const std::uint64_t target_addr = reinterpret_cast<std::uint64_t>(&state.owner_pid);

    for (;;) {
        expected = state.owner_pid.load(std::memory_order_relaxed);
        if (expected == 0) {
            if (state.owner_pid.compare_exchange_strong(
                    expected, me, std::memory_order_acquire, std::memory_order_relaxed)) {
                return true;
            }
            continue;
        }

        // Dead-owner recovery check.
        if (expected != me && !is_process_alive(expected)) {
            if (state.owner_pid.compare_exchange_strong(
                    expected, me, std::memory_order_acquire, std::memory_order_relaxed)) {
                return true;
            }
            continue;
        }

        if (timeout_ms != INFINITE) {
            const ULONGLONG elapsed = GetTickCount64() - start_tick;
            if (elapsed >= timeout_ms) {
                return false;
            }
        }

        state.waiter_hint.fetch_add(1, std::memory_order_relaxed);
        waiter_list_insert(arena, slot, target_addr);

        // Re-check before blocking to avoid lost wakeups.
        std::uint32_t cur_owner = state.owner_pid.load(std::memory_order_acquire);
        if (cur_owner == 0 || (cur_owner != me && !is_process_alive(cur_owner))) {
            waiter_list_remove(arena, slot, target_addr);
            state.waiter_hint.fetch_sub(1, std::memory_order_relaxed);
            continue;
        }

        DWORD wait_ms = kDeadOwnerPollMs;
        if (timeout_ms != INFINITE) {
            const ULONGLONG elapsed = GetTickCount64() - start_tick;
            if (elapsed >= timeout_ms) {
                waiter_list_remove(arena, slot, target_addr);
                state.waiter_hint.fetch_sub(1, std::memory_order_relaxed);
                return false;
            }
            const ULONGLONG remaining = timeout_ms - elapsed;
            if (remaining < wait_ms) {
                wait_ms = static_cast<DWORD>(remaining);
            }
        }

        (void)WaitForSingleObject(ev, wait_ms);
        waiter_list_remove(arena, slot, target_addr);
        state.waiter_hint.fetch_sub(1, std::memory_order_relaxed);
    }
}

void ShmLock::unlock(ShmArena& arena, ShmLockState& state) noexcept {
    state.owner_pid.store(0, std::memory_order_release);
    if (state.waiter_hint.load(std::memory_order_acquire) != 0) {
        const std::uint64_t target_addr = reinterpret_cast<std::uint64_t>(&state.owner_pid);
        (void)waiter_list_wake(arena, target_addr, false);
    }
}

namespace ShmFutex {

Status wait(ShmArena& arena,
            std::atomic<std::uint32_t>* addr,
            std::uint32_t expected,
            std::uint32_t timeout_ms) noexcept {
    if (addr == nullptr || !arena.is_open()) {
        return Status::Error(ErrorCode::InvalidArgument, "Invalid ShmFutex::wait argument");
    }
    if (addr->load(std::memory_order_acquire) != expected) {
        return Status::Ok();
    }

    void* ev_void = nullptr;
    std::uint32_t slot = kInvalidIndex;
    Status st = arena.acquire_thread_event(&ev_void, &slot);
    if (!st.ok()) {
        return st;
    }
    HANDLE ev = static_cast<HANDLE>(ev_void);
    const std::uint64_t target_addr = reinterpret_cast<std::uint64_t>(addr);

    waiter_list_insert(arena, slot, target_addr);

    if (addr->load(std::memory_order_acquire) != expected) {
        waiter_list_remove(arena, slot, target_addr);
        return Status::Ok();
    }

    const DWORD res = WaitForSingleObject(ev, timeout_ms);
    waiter_list_remove(arena, slot, target_addr);

    if (res == WAIT_TIMEOUT) {
        return Status::Error(ErrorCode::Timeout, "ShmFutex::wait timed out");
    }
    return Status::Ok();
}

std::uint32_t wake_one(ShmArena& arena, std::atomic<std::uint32_t>* addr) noexcept {
    if (addr == nullptr || !arena.is_open()) {
        return 0;
    }
    return waiter_list_wake(arena, reinterpret_cast<std::uint64_t>(addr), false);
}

std::uint32_t wake_all(ShmArena& arena, std::atomic<std::uint32_t>* addr) noexcept {
    if (addr == nullptr || !arena.is_open()) {
        return 0;
    }
    return waiter_list_wake(arena, reinterpret_cast<std::uint64_t>(addr), true);
}

} // namespace ShmFutex

} // namespace winxnu::pal
