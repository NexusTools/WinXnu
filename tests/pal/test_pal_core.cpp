#define WINXNU_TEST_NO_MAIN
#include "test_harness.h"

#include "broker/broker_client.h"
#include "broker/broker_server.h"
#include "pal/proc_win.h"
#include "pal/shm_win.h"
#include "pal/sync_win.h"
#include "pal/time_win.h"
#include "pal/vm_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <thread>

namespace {

constexpr std::uint32_t kIncrementsPerProc = 50000;

struct SharedTestBlock {
    winxnu::pal::ShmLockState lock;
    std::uint64_t counter;
    std::atomic<std::uint32_t> futex_word;
    std::atomic<std::uint32_t> ready_flag;
};

std::string unique_session_name(const char* tag) {
    return std::string(tag) + "_" + std::to_string(GetCurrentProcessId()) + "_" +
           std::to_string(GetTickCount64());
}

std::string self_exe_path() {
    wchar_t buf[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0) {
        return {};
    }
    const int utf8_len = WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(utf8_len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, buf, static_cast<int>(n), out.data(), utf8_len, nullptr, nullptr);
    return out;
}

int run_child_mode(std::string_view mode, std::string_view session) {
    winxnu::pal::ShmArena arena;
    if (!arena.open(session).ok()) {
        return 10;
    }
    auto* blk = reinterpret_cast<SharedTestBlock*>(arena.base() + winxnu::pal::kShmHeaderReserve);

    if (mode == "lock_inc") {
        winxnu::pal::ShmLock mtx;
        for (std::uint32_t i = 0; i < kIncrementsPerProc; ++i) {
            if (!mtx.lock(arena, blk->lock)) {
                return 11;
            }
            ++blk->counter;
            mtx.unlock(arena, blk->lock);
        }
        // Signal futex waiter in parent when done.
        blk->futex_word.store(1, std::memory_order_release);
        (void)winxnu::pal::ShmFutex::wake_all(arena, &blk->futex_word);
        return 0;
    }

    if (mode == "dead_owner") {
        winxnu::pal::ShmLock mtx;
        if (!mtx.lock(arena, blk->lock)) {
            return 12;
        }
        blk->ready_flag.store(1, std::memory_order_release);
        (void)winxnu::pal::ShmFutex::wake_all(arena, &blk->ready_flag);
        // Intentionally exit without unlocking to test dead-owner recovery.
        ExitProcess(0);
    }

    return 13;
}

} // namespace

WINXNU_TEST(TimeWinMonotonicAndWall) {
    CHECK(winxnu::pal::qpc_frequency_hz() > 0);

    const std::uint64_t ns0 = winxnu::pal::mach_absolute_time_ns();
    const std::uint64_t tk0 = winxnu::pal::mach_absolute_ticks_24mhz();
    Sleep(15);
    const std::uint64_t ns1 = winxnu::pal::mach_absolute_time_ns();
    const std::uint64_t tk1 = winxnu::pal::mach_absolute_ticks_24mhz();

    CHECK(ns1 > ns0);
    CHECK(tk1 > tk0);

    const std::uint64_t dns = ns1 - ns0;
    const std::uint64_t dtk = tk1 - tk0;
    // 24 MHz ticks ~= ns * 0.024
    const double ratio = static_cast<double>(dtk) / static_cast<double>(dns);
    CHECK(ratio > 0.015 && ratio < 0.035);

    const auto wc = winxnu::pal::wall_clock_timespec();
    CHECK(wc.tv_sec > 1700000000LL);
    CHECK(wc.tv_nsec >= 0 && wc.tv_nsec < 1000000000LL);
}

WINXNU_TEST(ShmArenaSizeClassesAndLargeRun) {
    const std::string sess = unique_session_name("shm_alloc");
    winxnu::pal::ShmArena arena;
    REQUIRE(arena.create(sess).ok());
    CHECK_EQ(arena.base(), winxnu::pal::kShmBase);

    // Exercise all 16 power-of-two size classes (32 B .. 1 MiB).
    for (std::size_t cls = 0; cls < winxnu::pal::kShmSizeClasses; ++cls) {
        const std::size_t sz = winxnu::pal::kShmMinAllocSize << cls;
        void* p = arena.alloc(sz);
        REQUIRE(p != nullptr);
        std::memset(p, static_cast<int>(0xA0 + cls), sz);
        arena.free(p, sz);
    }

    // Exercise large page-run allocator (> 1 MiB).
    constexpr std::size_t kLargeSize = 2ULL * 1024ULL * 1024ULL;
    void* big = arena.alloc(kLargeSize);
    REQUIRE(big != nullptr);
    std::memset(big, 0x5A, 4096);
    arena.free(big, kLargeSize);
}

WINXNU_TEST(ShmCrossProcessLockAndDeadOwner) {
    const std::string sess = unique_session_name("shm_xproc");
    winxnu::pal::ShmArena arena;
    REQUIRE(arena.create(sess).ok());
    REQUIRE(arena.ensure_committed(winxnu::pal::kShmHeaderReserve, winxnu::pal::kShmPageSize).ok());

    auto* blk = reinterpret_cast<SharedTestBlock*>(arena.base() + winxnu::pal::kShmHeaderReserve);
    std::memset(blk, 0, sizeof(SharedTestBlock));

    const std::string exe = self_exe_path();
    REQUIRE(!exe.empty());

    // 1. Cross-process 100k increments (50k parent + 50k child) + ShmFutex wakeup.
    winxnu::pal::SpawnProcessOptions opts;
    opts.executable_path = exe;
    opts.args = {"--child=lock_inc", "--session=" + sess};
    auto spawned = winxnu::pal::spawn_process(opts);
    REQUIRE(spawned.ok());

    winxnu::pal::ShmLock mtx;
    for (std::uint32_t i = 0; i < kIncrementsPerProc; ++i) {
        REQUIRE(mtx.lock(arena, blk->lock));
        ++blk->counter;
        mtx.unlock(arena, blk->lock);
    }

    const DWORD wait_rc = WaitForSingleObject(static_cast<HANDLE>(spawned->process_handle), 15000);
    spawned->close();
    REQUIRE_EQ(wait_rc, static_cast<DWORD>(WAIT_OBJECT_0));
    CHECK_EQ(blk->counter, static_cast<std::uint64_t>(2ULL * kIncrementsPerProc));
    CHECK(winxnu::pal::ShmFutex::wait(arena, &blk->futex_word, 0, 1000).ok());

    // 2. Dead-owner lock steal test.
    blk->lock.owner_pid.store(0, std::memory_order_release);
    blk->ready_flag.store(0, std::memory_order_release);

    opts.args = {"--child=dead_owner", "--session=" + sess};
    auto dead_child = winxnu::pal::spawn_process(opts);
    REQUIRE(dead_child.ok());

    REQUIRE(winxnu::pal::ShmFutex::wait(arena, &blk->ready_flag, 0, 5000).ok());
    const DWORD dead_rc = WaitForSingleObject(static_cast<HANDLE>(dead_child->process_handle), 5000);
    dead_child->close();
    REQUIRE_EQ(dead_rc, static_cast<DWORD>(WAIT_OBJECT_0));

    // Lock must be recoverable by parent within dead-owner poll window.
    CHECK(mtx.lock(arena, blk->lock, 2000));
    mtx.unlock(arena, blk->lock);
}

WINXNU_TEST(VmSpaceAnonSectionAndCommpages) {
    winxnu::pal::VmSpace vm;
    constexpr std::size_t kTestReserve = 64ULL * 1024ULL * 1024ULL; // 64 MiB
    REQUIRE(vm.reserve_guest_space(winxnu::pal::kGuestVaBase, kTestReserve).ok());

    // Anon 16 KiB alloc, write, protect to RO, query, unmap.
    auto addr = vm.alloc_anon(0, winxnu::pal::kGuestPageSize, winxnu::pal::kVmProtRW);
    REQUIRE(addr.ok());
    auto* ptr = reinterpret_cast<std::uint32_t*>(*addr);
    *ptr = 0x12345678u;

    REQUIRE(vm.protect(*addr, winxnu::pal::kGuestPageSize, winxnu::pal::kVmProtRead).ok());
    auto q = vm.query_vma(*addr);
    REQUIRE(q.ok());
    CHECK_EQ(q->prot, static_cast<std::uint32_t>(winxnu::pal::kVmProtRead));
    CHECK_EQ(*ptr, 0x12345678u);

    auto snap = vm.snapshot_vmas();
    CHECK_EQ(snap.size(), std::size_t{1});

    REQUIRE(vm.unmap(*addr, winxnu::pal::kGuestPageSize).ok());
    CHECK(!vm.query_vma(*addr).ok());

    // Section map + unmap.
    HANDLE sec = CreateFileMappingW(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
        static_cast<DWORD>(winxnu::pal::kGuestPageSize), nullptr);
    REQUIRE(sec != nullptr);
    auto sec_addr = vm.map_section(0, winxnu::pal::kGuestPageSize, sec, 0, winxnu::pal::kVmProtRW);
    REQUIRE(sec_addr.ok());
    *reinterpret_cast<std::uint64_t*>(*sec_addr) = 0xCAFEBABE11223344ULL;
    CHECK(vm.unmap(*sec_addr, winxnu::pal::kGuestPageSize).ok());
    CloseHandle(sec);

    // Commpages at exact 0xFFFFF4000 (RO) and 0xFFFFFC000 (RO guest / RW kernel alias).
    void* kernel_rw = nullptr;
    REQUIRE(vm.map_commpages(&kernel_rw).ok());
    REQUIRE(kernel_rw != nullptr);
    auto* kw = static_cast<std::uint32_t*>(kernel_rw);
    *kw = 0xDEADBEEFu;
    const auto* guest_alias = reinterpret_cast<const std::uint32_t*>(winxnu::pal::kCommPageAliasBase);
    CHECK_EQ(*guest_alias, 0xDEADBEEFu);
}

WINXNU_TEST(SyncWinUlockAndTimer) {
    std::atomic<std::uint32_t> word{0};
    std::thread waker([&word]() {
        Sleep(15);
        word.store(42, std::memory_order_release);
        winxnu::pal::ulock_wake_one(&word);
    });
    CHECK(winxnu::pal::ulock_wait(&word, 0, 2000).ok());
    waker.join();
    CHECK_EQ(word.load(), 42u);

    winxnu::pal::HighResTimer timer;
    REQUIRE(timer.create().ok());
    const std::uint64_t t0 = winxnu::pal::mach_absolute_time_ns();
    REQUIRE(timer.sleep_ns(5'000'000ULL).ok());
    const std::uint64_t t1 = winxnu::pal::mach_absolute_time_ns();
    CHECK(t1 > t0);
}

WINXNU_TEST(BrokerNamedPipeRoundTrip) {
    const std::string sess = unique_session_name("broker_rt");
    winxnu::broker::BrokerServer server;
    REQUIRE(server.start(sess).ok());

    winxnu::broker::BrokerClient client;
    REQUIRE(client.connect(sess, 3000).ok());
    CHECK(client.ping().ok());

    auto gpid = client.register_process(GetCurrentProcessId(), 1, 0, "test_app");
    REQUIRE(gpid.ok());
    auto procs = client.list_processes();
    REQUIRE(procs.ok());
    CHECK_EQ(procs->size(), std::size_t{1});
    CHECK_EQ((*procs)[0].guest_pid, *gpid);

    auto mid = client.register_dmg_mount(GetCurrentProcessId(), 0, "app.dmg", "V:\\app");
    REQUIRE(mid.ok());
    auto mounts = client.list_dmg_mounts();
    REQUIRE(mounts.ok());
    CHECK_EQ(mounts->size(), std::size_t{1});
    CHECK_EQ((*mounts)[0].mount_id, *mid);

    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    REQUIRE(ev != nullptr);
    auto dup = client.duplicate_handle(
        GetCurrentProcessId(),
        GetCurrentProcessId(),
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(ev)));
    REQUIRE(dup.ok());
    CloseHandle(reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(*dup)));
    CloseHandle(ev);

    CHECK(client.unregister_dmg_mount(*mid).ok());
    CHECK(client.unregister_process(*gpid).ok());

    client.disconnect();
    server.stop();
}

int main(int argc, char** argv) {
    std::string_view child_mode;
    std::string_view session;
    for (int i = 1; i < argc; ++i) {
        if (argv[i] == nullptr) {
            continue;
        }
        std::string_view arg(argv[i]);
        constexpr std::string_view kChildPrefix = "--child=";
        constexpr std::string_view kSessPrefix = "--session=";
        if (arg.starts_with(kChildPrefix)) {
            child_mode = arg.substr(kChildPrefix.size());
        } else if (arg.starts_with(kSessPrefix)) {
            session = arg.substr(kSessPrefix.size());
        }
    }
    if (!child_mode.empty()) {
        return run_child_mode(child_mode, session);
    }
    return winxnu::test::run_all(argc, argv);
}
