#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr uint64_t kFixedShmVa = 0x0000010000000000ULL;
constexpr uint64_t kShmSize = 64ULL * 1024ULL * 1024ULL;      // 64 MiB
constexpr uint64_t kCommitSize = 1ULL * 1024ULL * 1024ULL;    // 1 MiB
constexpr uint32_t kThreadsPerProcess = 4;
constexpr uint32_t kItersPerThread = 25000;
constexpr uint64_t kExpectedCounter = 2ULL * kThreadsPerProcess * kItersPerThread;

struct ShmLayout {
    std::atomic<uint32_t> lockOwnerPid;
    std::atomic<uint32_t> waiters;
    std::atomic<uint64_t> counter;
};

static_assert(sizeof(ShmLayout) <= kCommitSize, "ShmLayout must fit in committed prefix");

void PrintError(const char* step, DWORD err) {
    std::fprintf(stderr, "[FAIL] %s (GetLastError=%lu)\n", step, static_cast<unsigned long>(err));
}

bool IsProcessDead(DWORD pid) {
    if (pid == 0) {
        return false;
    }
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) {
        const DWORD err = GetLastError();
        return err == ERROR_INVALID_PARAMETER;
    }
    DWORD exitCode = 0;
    const BOOL ok = GetExitCodeProcess(hProc, &exitCode);
    CloseHandle(hProc);
    if (!ok) {
        return false;
    }
    return exitCode != STILL_ACTIVE;
}

void AcquireLock(ShmLayout* shm, HANDLE hEvent, DWORD myPid) {
    for (;;) {
        uint32_t expected = 0;
        if (shm->lockOwnerPid.compare_exchange_strong(
                expected, myPid, std::memory_order_acquire, std::memory_order_relaxed)) {
            return;
        }
        if (expected != 0 && expected != myPid && IsProcessDead(expected)) {
            uint32_t deadOwner = expected;
            if (shm->lockOwnerPid.compare_exchange_strong(
                    deadOwner, myPid, std::memory_order_acquire, std::memory_order_relaxed)) {
                return;
            }
            continue;
        }
        shm->waiters.fetch_add(1, std::memory_order_relaxed);
        // Re-check before blocking to avoid lost wakeups
        expected = 0;
        if (shm->lockOwnerPid.compare_exchange_strong(
                expected, myPid, std::memory_order_acquire, std::memory_order_relaxed)) {
            shm->waiters.fetch_sub(1, std::memory_order_relaxed);
            return;
        }
        WaitForSingleObject(hEvent, 20);
        shm->waiters.fetch_sub(1, std::memory_order_relaxed);
    }
}

void ReleaseLock(ShmLayout* shm, HANDLE hEvent) {
    shm->lockOwnerPid.store(0, std::memory_order_release);
    if (shm->waiters.load(std::memory_order_relaxed) > 0) {
        SetEvent(hEvent);
    }
}

void RunStressWorkers(ShmLayout* shm, HANDLE hEvent) {
    const DWORD myPid = GetCurrentProcessId();
    std::vector<std::thread> threads;
    threads.reserve(kThreadsPerProcess);
    for (uint32_t t = 0; t < kThreadsPerProcess; ++t) {
        threads.emplace_back([shm, hEvent, myPid]() {
            for (uint32_t i = 0; i < kItersPerThread; ++i) {
                AcquireLock(shm, hEvent, myPid);
                const uint64_t val = shm->counter.load(std::memory_order_relaxed);
                shm->counter.store(val + 1, std::memory_order_relaxed);
                ReleaseLock(shm, hEvent);
            }
        });
    }
    for (auto& th : threads) {
        th.join();
    }
}

bool SpawnChild(const wchar_t* sectionName, const wchar_t* eventPrefix, const wchar_t* mode, PROCESS_INFORMATION* outPi) {
    wchar_t exePath[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, exePath, MAX_PATH) == 0) {
        PrintError("GetModuleFileNameW", GetLastError());
        return false;
    }

    std::wstring cmdLine = L"\"";
    cmdLine += exePath;
    cmdLine += L"\" --child ";
    cmdLine += sectionName;
    cmdLine += L" ";
    cmdLine += eventPrefix;
    cmdLine += L" ";
    cmdLine += mode;

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    ZeroMemory(outPi, sizeof(*outPi));

    if (!CreateProcessW(
            exePath,
            cmdLine.data(),
            nullptr,
            nullptr,
            FALSE,
            0,
            nullptr,
            nullptr,
            &si,
            outPi)) {
        PrintError("CreateProcessW child", GetLastError());
        return false;
    }
    return true;
}

PVOID MapShmAtFixedVa(HANDLE hSection, bool commitPrefix) {
    PVOID reserved = VirtualAlloc2(
        nullptr,
        reinterpret_cast<PVOID>(kFixedShmVa),
        static_cast<SIZE_T>(kShmSize),
        MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
        PAGE_NOACCESS,
        nullptr,
        0);
    if (reserved != reinterpret_cast<PVOID>(kFixedShmVa)) {
        PrintError("VirtualAlloc2 SHM placeholder", GetLastError());
        return nullptr;
    }

    PVOID view = MapViewOfFile3(
        hSection,
        GetCurrentProcess(),
        reinterpret_cast<PVOID>(kFixedShmVa),
        0,
        static_cast<SIZE_T>(kShmSize),
        MEM_REPLACE_PLACEHOLDER,
        PAGE_READWRITE,
        nullptr,
        0);
    if (view != reinterpret_cast<PVOID>(kFixedShmVa)) {
        PrintError("MapViewOfFile3 SHM fixed VA", GetLastError());
        VirtualFree(reserved, 0, MEM_RELEASE);
        return nullptr;
    }

    if (commitPrefix) {
        if (!VirtualAlloc(view, static_cast<SIZE_T>(kCommitSize), MEM_COMMIT, PAGE_READWRITE)) {
            PrintError("VirtualAlloc commit SHM prefix", GetLastError());
            UnmapViewOfFile(view);
            return nullptr;
        }
    }
    return view;
}

int RunChild(const wchar_t* sectionName, const wchar_t* eventPrefix, const wchar_t* mode) {
    HANDLE hSection = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, sectionName);
    if (!hSection) {
        PrintError("child OpenFileMappingW", GetLastError());
        return 10;
    }

    PVOID view = MapShmAtFixedVa(hSection, false);
    if (!view || view != reinterpret_cast<PVOID>(kFixedShmVa)) {
        CloseHandle(hSection);
        return 11;
    }

    std::wstring lockEventName = std::wstring(eventPrefix) + L"_lock";
    HANDLE hLockEvent = OpenEventW(EVENT_ALL_ACCESS, FALSE, lockEventName.c_str());
    if (!hLockEvent) {
        PrintError("child OpenEventW lock", GetLastError());
        UnmapViewOfFile(view);
        CloseHandle(hSection);
        return 12;
    }

    auto* shm = static_cast<ShmLayout*>(view);

    if (std::wcscmp(mode, L"stress") == 0) {
        RunStressWorkers(shm, hLockEvent);
        CloseHandle(hLockEvent);
        UnmapViewOfFile(view);
        CloseHandle(hSection);
        return 0;
    }

    if (std::wcscmp(mode, L"die_holding_lock") == 0) {
        std::wstring heldEventName = std::wstring(eventPrefix) + L"_held";
        HANDLE hHeldEvent = OpenEventW(EVENT_ALL_ACCESS, FALSE, heldEventName.c_str());
        if (!hHeldEvent) {
            PrintError("child OpenEventW held", GetLastError());
            CloseHandle(hLockEvent);
            UnmapViewOfFile(view);
            CloseHandle(hSection);
            return 13;
        }

        AcquireLock(shm, hLockEvent, GetCurrentProcessId());
        SetEvent(hHeldEvent);
        TerminateProcess(GetCurrentProcess(), 42);
        return 14;  // unreachable
    }

    std::fprintf(stderr, "[FAIL] Unknown child mode\n");
    CloseHandle(hLockEvent);
    UnmapViewOfFile(view);
    CloseHandle(hSection);
    return 15;
}

}  // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc == 5 && std::wcscmp(argv[1], L"--child") == 0) {
        return RunChild(argv[2], argv[3], argv[4]);
    }

    const DWORD pid = GetCurrentProcessId();
    const uint64_t tick = GetTickCount64();
    const std::wstring sectionName =
        L"Local\\WinXNUProbeShm_" + std::to_wstring(pid) + L"_" + std::to_wstring(tick);
    const std::wstring eventPrefix =
        L"Local\\WinXNUProbeEvt_" + std::to_wstring(pid) + L"_" + std::to_wstring(tick);
    const std::wstring lockEventName = eventPrefix + L"_lock";
    const std::wstring heldEventName = eventPrefix + L"_held";

    HANDLE hSection = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE | SEC_RESERVE,
        0,
        static_cast<DWORD>(kShmSize),
        sectionName.c_str());
    if (!hSection) {
        PrintError("CreateFileMappingW SEC_RESERVE 64 MiB", GetLastError());
        return 1;
    }

    PVOID view = MapShmAtFixedVa(hSection, true);
    if (!view) {
        CloseHandle(hSection);
        return 2;
    }
    std::printf("[OK] Mapped 64 MiB SEC_RESERVE SHM at fixed VA 0x%llX\n",
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(view)));

    HANDLE hLockEvent = CreateEventW(nullptr, FALSE, FALSE, lockEventName.c_str());
    HANDLE hHeldEvent = CreateEventW(nullptr, TRUE, FALSE, heldEventName.c_str());
    if (!hLockEvent || !hHeldEvent) {
        PrintError("CreateEventW", GetLastError());
        if (hLockEvent) CloseHandle(hLockEvent);
        if (hHeldEvent) CloseHandle(hHeldEvent);
        UnmapViewOfFile(view);
        CloseHandle(hSection);
        return 3;
    }

    auto* shm = static_cast<ShmLayout*>(view);
    shm->lockOwnerPid.store(0, std::memory_order_relaxed);
    shm->waiters.store(0, std::memory_order_relaxed);
    shm->counter.store(0, std::memory_order_relaxed);

    // Test 1: Cross-process futex stress test
    PROCESS_INFORMATION pi{};
    if (!SpawnChild(sectionName.c_str(), eventPrefix.c_str(), L"stress", &pi)) {
        CloseHandle(hLockEvent);
        CloseHandle(hHeldEvent);
        UnmapViewOfFile(view);
        CloseHandle(hSection);
        return 4;
    }
    RunStressWorkers(shm, hLockEvent);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD childExit = 0;
    GetExitCodeProcess(pi.hProcess, &childExit);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (childExit != 0) {
        std::fprintf(stderr, "[FAIL] stress child exited with %lu\n",
                     static_cast<unsigned long>(childExit));
        CloseHandle(hLockEvent);
        CloseHandle(hHeldEvent);
        UnmapViewOfFile(view);
        CloseHandle(hSection);
        return 5;
    }

    const uint64_t finalCounter = shm->counter.load(std::memory_order_relaxed);
    if (finalCounter != kExpectedCounter) {
        std::fprintf(stderr, "[FAIL] counter mismatch: expected=%llu got=%llu\n",
                     static_cast<unsigned long long>(kExpectedCounter),
                     static_cast<unsigned long long>(finalCounter));
        CloseHandle(hLockEvent);
        CloseHandle(hHeldEvent);
        UnmapViewOfFile(view);
        CloseHandle(hSection);
        return 6;
    }
    std::printf("[OK] Cross-process futex stress counter=%llu\n",
                static_cast<unsigned long long>(finalCounter));

    // Test 2: Dead-owner recovery
    shm->lockOwnerPid.store(0, std::memory_order_relaxed);
    shm->waiters.store(0, std::memory_order_relaxed);
    ResetEvent(hHeldEvent);

    if (!SpawnChild(sectionName.c_str(), eventPrefix.c_str(), L"die_holding_lock", &pi)) {
        CloseHandle(hLockEvent);
        CloseHandle(hHeldEvent);
        UnmapViewOfFile(view);
        CloseHandle(hSection);
        return 7;
    }

    if (WaitForSingleObject(hHeldEvent, 5000) != WAIT_OBJECT_0) {
        PrintError("WaitForSingleObject hHeldEvent", GetLastError());
        TerminateProcess(pi.hProcess, 1);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        CloseHandle(hLockEvent);
        CloseHandle(hHeldEvent);
        UnmapViewOfFile(view);
        CloseHandle(hSection);
        return 8;
    }

    const uint64_t startMs = GetTickCount64();
    AcquireLock(shm, hLockEvent, pid);
    const uint64_t elapsedMs = GetTickCount64() - startMs;
    ReleaseLock(shm, hLockEvent);

    WaitForSingleObject(pi.hProcess, 5000);
    DWORD dieExit = 0;
    GetExitCodeProcess(pi.hProcess, &dieExit);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    if (dieExit != 42) {
        std::fprintf(stderr, "[FAIL] die_holding_lock child expected exit 42, got %lu\n",
                     static_cast<unsigned long>(dieExit));
        CloseHandle(hLockEvent);
        CloseHandle(hHeldEvent);
        UnmapViewOfFile(view);
        CloseHandle(hSection);
        return 9;
    }

    std::printf("[OK] Dead-owner lock recovered in %llu ms (child exit=%lu)\n",
                static_cast<unsigned long long>(elapsedMs),
                static_cast<unsigned long>(dieExit));

    CloseHandle(hLockEvent);
    CloseHandle(hHeldEvent);
    UnmapViewOfFile(view);
    CloseHandle(hSection);
    std::printf("[PASS] probe_shm_futex\n");
    return 0;
}
