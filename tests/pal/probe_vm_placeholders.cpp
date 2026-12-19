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

#include <cstdint>
#include <cstdio>

namespace {

constexpr uint64_t kGuestBase = 0x0000000100000000ULL;
constexpr uint64_t kGuestEnd = 0x0000003000000000ULL;
constexpr uint64_t kGuestSize = kGuestEnd - kGuestBase;  // 188 GiB

constexpr uint64_t kCommpageBlockBase = 0x0000000FFFFF0000ULL;
constexpr uint64_t kCommpageBlockSize = 0x10000ULL;  // 64 KiB
constexpr uint64_t kCommpageRoAddr = 0x0000000FFFFF4000ULL;
constexpr uint64_t kCommpageRwAddr = 0x0000000FFFFFC000ULL;
constexpr uint64_t kCommpageSubSize = 0x4000ULL;  // 16 KiB
constexpr uint64_t kCommpageMagic = 0x57494E584E554350ULL;  // "WINXNUCP"

constexpr uint64_t kCommpageBlockOffset = kCommpageBlockBase - kGuestBase;
constexpr uint64_t kCommpageRoOffset = kCommpageRoAddr - kGuestBase;
constexpr uint64_t kCommpageRwOffset = kCommpageRwAddr - kGuestBase;

void PrintError(const char* step, DWORD err) {
    std::fprintf(stderr, "[FAIL] %s (GetLastError=%lu)\n", step, static_cast<unsigned long>(err));
}

}  // namespace

int main() {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    std::printf("dwPageSize=%lu\n", static_cast<unsigned long>(si.dwPageSize));
    std::printf("dwAllocationGranularity=%lu\n", static_cast<unsigned long>(si.dwAllocationGranularity));

    // 1. Reserve full 188 GiB macOS guest VA range [0x100000000, 0x3000000000)
    PVOID guestBase = VirtualAlloc2(
        nullptr,
        reinterpret_cast<PVOID>(kGuestBase),
        static_cast<SIZE_T>(kGuestSize),
        MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
        PAGE_NOACCESS,
        nullptr,
        0);
    if (guestBase == nullptr && GetLastError() == ERROR_INVALID_ADDRESS) {
        std::printf("[INFO] Fixed guest base 0x%llX collided (ERROR_INVALID_ADDRESS); retrying with OS-chosen base\n",
                    static_cast<unsigned long long>(kGuestBase));
        guestBase = VirtualAlloc2(
            nullptr,
            nullptr,
            static_cast<SIZE_T>(kGuestSize),
            MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
            PAGE_NOACCESS,
            nullptr,
            0);
    }
    if (guestBase == nullptr) {
        PrintError("VirtualAlloc2 reserve 188 GiB placeholder", GetLastError());
        return 1;
    }

    const uint64_t actualBase = reinterpret_cast<uint64_t>(guestBase);
    const uint64_t commpageBlockBase = actualBase + kCommpageBlockOffset;
    const uint64_t commpageRoAddr = actualBase + kCommpageRoOffset;
    const uint64_t commpageRwAddr = actualBase + kCommpageRwOffset;

    std::printf("[OK] Reserved 188 GiB placeholder at 0x%llX (size=0x%llX)\n",
                static_cast<unsigned long long>(actualBase),
                static_cast<unsigned long long>(kGuestSize));

    // 2. Split placeholder at 64 KiB boundary for [commpageBlockBase, +64 KiB)
    if (!VirtualFree(reinterpret_cast<PVOID>(commpageBlockBase),
                     static_cast<SIZE_T>(kCommpageBlockSize),
                     MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
        PrintError("VirtualFree split 64 KiB placeholder", GetLastError());
        VirtualFree(guestBase, 0, MEM_RELEASE);
        return 2;
    }
    std::printf("[OK] Split 64 KiB placeholder at 0x%llX\n",
                static_cast<unsigned long long>(commpageBlockBase));

    // 3. Empirically probe 16 KiB placeholder splitting
    bool supports16kSplit = false;
    if (VirtualFree(reinterpret_cast<PVOID>(commpageRoAddr),
                    static_cast<SIZE_T>(kCommpageSubSize),
                    MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
        supports16kSplit = true;
    } else {
        const DWORD splitErr = GetLastError();
        std::printf("[INFO] 16 KiB split returned GetLastError=%lu\n",
                    static_cast<unsigned long>(splitErr));
    }
    std::printf("SUPPORTS_16K_PLACEHOLDER_SPLIT=%s\n", supports16kSplit ? "true" : "false");

    // 4. Create 64 KiB pagefile-backed section for commpage
    HANDLE hSection = CreateFileMappingW(
        INVALID_HANDLE_VALUE,
        nullptr,
        PAGE_READWRITE,
        0,
        static_cast<DWORD>(kCommpageBlockSize),
        nullptr);
    if (!hSection) {
        PrintError("CreateFileMappingW commpage section", GetLastError());
        VirtualFree(guestBase, 0, MEM_RELEASE);
        return 3;
    }

    PVOID mappedRo = nullptr;
    PVOID mappedRw = nullptr;
    PVOID mapped64k = nullptr;

    if (supports16kSplit) {
        // Also split the RW 16 KiB placeholder
        if (!VirtualFree(reinterpret_cast<PVOID>(commpageRwAddr),
                         static_cast<SIZE_T>(kCommpageSubSize),
                         MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
            PrintError("VirtualFree split 16 KiB RW placeholder", GetLastError());
            CloseHandle(hSection);
            return 4;
        }
        mappedRo = MapViewOfFile3(
            hSection,
            GetCurrentProcess(),
            reinterpret_cast<PVOID>(commpageRoAddr),
            0x4000ULL,
            static_cast<SIZE_T>(kCommpageSubSize),
            MEM_REPLACE_PLACEHOLDER,
            PAGE_READONLY,
            nullptr,
            0);
        if (mappedRo != reinterpret_cast<PVOID>(commpageRoAddr)) {
            PrintError("MapViewOfFile3 commpage RO 16 KiB", GetLastError());
            CloseHandle(hSection);
            return 5;
        }
        mappedRw = MapViewOfFile3(
            hSection,
            GetCurrentProcess(),
            reinterpret_cast<PVOID>(commpageRwAddr),
            0xC000ULL,
            static_cast<SIZE_T>(kCommpageSubSize),
            MEM_REPLACE_PLACEHOLDER,
            PAGE_READONLY,
            nullptr,
            0);
        if (mappedRw != reinterpret_cast<PVOID>(commpageRwAddr)) {
            PrintError("MapViewOfFile3 commpage RW 16 KiB", GetLastError());
            UnmapViewOfFile2(GetCurrentProcess(), mappedRo, MEM_PRESERVE_PLACEHOLDER);
            CloseHandle(hSection);
            return 6;
        }
    } else {
        // Map full 64 KiB view and apply sub-page protections
        mapped64k = MapViewOfFile3(
            hSection,
            GetCurrentProcess(),
            reinterpret_cast<PVOID>(commpageBlockBase),
            0,
            static_cast<SIZE_T>(kCommpageBlockSize),
            MEM_REPLACE_PLACEHOLDER,
            PAGE_READWRITE,
            nullptr,
            0);
        if (mapped64k != reinterpret_cast<PVOID>(commpageBlockBase)) {
            PrintError("MapViewOfFile3 commpage 64 KiB view", GetLastError());
            CloseHandle(hSection);
            return 7;
        }

        DWORD oldProt = 0;
        const struct Range {
            uint64_t addr;
            DWORD prot;
            const char* name;
        } ranges[] = {
            {commpageBlockBase, PAGE_NOACCESS, "guard0"},
            {commpageRoAddr, PAGE_READONLY, "commpage_ro"},
            {commpageBlockBase + 0x8000ULL, PAGE_NOACCESS, "guard1"},
            {commpageRwAddr, PAGE_READONLY, "commpage_rw_guest"},
        };
        for (const auto& r : ranges) {
            if (!VirtualProtect(reinterpret_cast<PVOID>(r.addr),
                                static_cast<SIZE_T>(kCommpageSubSize),
                                r.prot,
                                &oldProt)) {
                PrintError(r.name, GetLastError());
                UnmapViewOfFile2(GetCurrentProcess(), mapped64k, MEM_PRESERVE_PLACEHOLDER);
                CloseHandle(hSection);
                return 8;
            }
        }
        std::printf("[OK] Mapped 64 KiB commpage view with 16 KiB sub-page protections\n");
    }

    // 5. Map separate RW kernel alias of the same Section
    PVOID kernelAlias = MapViewOfFile3(
        hSection,
        GetCurrentProcess(),
        nullptr,
        0,
        static_cast<SIZE_T>(kCommpageBlockSize),
        0,
        PAGE_READWRITE,
        nullptr,
        0);
    if (!kernelAlias) {
        PrintError("MapViewOfFile3 kernel RW alias", GetLastError());
        if (mapped64k) {
            UnmapViewOfFile2(GetCurrentProcess(), mapped64k, MEM_PRESERVE_PLACEHOLDER);
        }
        if (mappedRo) {
            UnmapViewOfFile2(GetCurrentProcess(), mappedRo, MEM_PRESERVE_PLACEHOLDER);
        }
        if (mappedRw) {
            UnmapViewOfFile2(GetCurrentProcess(), mappedRw, MEM_PRESERVE_PLACEHOLDER);
        }
        CloseHandle(hSection);
        return 9;
    }

    auto* kernelMagicPtr = reinterpret_cast<volatile uint64_t*>(
        static_cast<uint8_t*>(kernelAlias) + 0xC000);
    *kernelMagicPtr = kCommpageMagic;

    const uint64_t guestRead = *reinterpret_cast<const volatile uint64_t*>(commpageRwAddr);
    if (guestRead != kCommpageMagic) {
        std::fprintf(stderr, "[FAIL] Commpage magic mismatch: expected=0x%llX got=0x%llX\n",
                     static_cast<unsigned long long>(kCommpageMagic),
                     static_cast<unsigned long long>(guestRead));
        UnmapViewOfFile(kernelAlias);
        CloseHandle(hSection);
        return 10;
    }
    std::printf("[OK] Commpage kernel alias write visible at 0x%llX (0x%llX)\n",
                static_cast<unsigned long long>(commpageRwAddr),
                static_cast<unsigned long long>(guestRead));

    // 6. Unmap views preserving placeholders, then coalesce and release cleanly
    UnmapViewOfFile(kernelAlias);
    if (mapped64k) {
        if (!UnmapViewOfFile2(GetCurrentProcess(), mapped64k, MEM_PRESERVE_PLACEHOLDER)) {
            PrintError("UnmapViewOfFile2 64 KiB view", GetLastError());
            CloseHandle(hSection);
            return 11;
        }
    }
    if (mappedRo) {
        if (!UnmapViewOfFile2(GetCurrentProcess(), mappedRo, MEM_PRESERVE_PLACEHOLDER)) {
            PrintError("UnmapViewOfFile2 RO view", GetLastError());
            CloseHandle(hSection);
            return 12;
        }
    }
    if (mappedRw) {
        if (!UnmapViewOfFile2(GetCurrentProcess(), mappedRw, MEM_PRESERVE_PLACEHOLDER)) {
            PrintError("UnmapViewOfFile2 RW view", GetLastError());
            CloseHandle(hSection);
            return 13;
        }
    }

    if (!VirtualFree(guestBase,
                     static_cast<SIZE_T>(kGuestSize),
                     MEM_RELEASE | MEM_COALESCE_PLACEHOLDERS)) {
        PrintError("VirtualFree MEM_COALESCE_PLACEHOLDERS", GetLastError());
        CloseHandle(hSection);
        return 14;
    }
    std::printf("[OK] Coalesced placeholders back to full 188 GiB region\n");

    if (!VirtualFree(guestBase, 0, MEM_RELEASE)) {
        PrintError("VirtualFree final release", GetLastError());
        CloseHandle(hSection);
        return 15;
    }

    CloseHandle(hSection);
    std::printf("[PASS] probe_vm_placeholders\n");
    return 0;
}
