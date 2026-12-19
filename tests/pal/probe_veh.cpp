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
#include <cstring>

namespace {

struct VehState {
    PVOID guardAddr = nullptr;
    PVOID readStubAddr = nullptr;
    PVOID writeStubAddr = nullptr;
    PVOID ud2StubAddr = nullptr;
    PVOID int3StubAddr = nullptr;

    bool readAvCaught = false;
    bool readAvIsWrite = false;
    uint64_t readAvAddr = 0;
    uint64_t readAvRip = 0;

    bool writeAvCaught = false;
    bool writeAvIsWrite = false;
    uint64_t writeAvAddr = 0;
    uint64_t writeAvRip = 0;

    bool ud2Caught = false;
    uint64_t ud2Rip = 0;

    bool int3Caught = false;
    uint64_t int3Rip = 0;
};

VehState g_state;

LONG CALLBACK ProbeVehHandler(PEXCEPTION_POINTERS info) {
    const DWORD code = info->ExceptionRecord->ExceptionCode;
    PCONTEXT ctx = info->ContextRecord;

    if (code == EXCEPTION_ACCESS_VIOLATION) {
        const ULONG_PTR accessType = info->ExceptionRecord->ExceptionInformation[0];
        const ULONG_PTR faultAddr = info->ExceptionRecord->ExceptionInformation[1];
        if (faultAddr != reinterpret_cast<ULONG_PTR>(g_state.guardAddr)) {
            return EXCEPTION_CONTINUE_SEARCH;
        }
        if (ctx->Rip == reinterpret_cast<DWORD64>(g_state.readStubAddr)) {
            g_state.readAvCaught = true;
            g_state.readAvIsWrite = (accessType == 1);
            g_state.readAvAddr = static_cast<uint64_t>(faultAddr);
            g_state.readAvRip = static_cast<uint64_t>(ctx->Rip);
            // Skip `mov rax, [rcx]` (3 bytes) to land on `ret`
            ctx->Rip += 3;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        if (ctx->Rip == reinterpret_cast<DWORD64>(g_state.writeStubAddr)) {
            g_state.writeAvCaught = true;
            g_state.writeAvIsWrite = (accessType == 1);
            g_state.writeAvAddr = static_cast<uint64_t>(faultAddr);
            g_state.writeAvRip = static_cast<uint64_t>(ctx->Rip);
            // Skip `mov [rcx], rdx` (3 bytes) to land on `ret`
            ctx->Rip += 3;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }

    if (code == EXCEPTION_ILLEGAL_INSTRUCTION &&
        ctx->Rip == reinterpret_cast<DWORD64>(g_state.ud2StubAddr)) {
        g_state.ud2Caught = true;
        g_state.ud2Rip = static_cast<uint64_t>(ctx->Rip);
        // Skip `ud2` (2 bytes: 0F 0B) to land on `ret`
        ctx->Rip += 2;
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    if (code == EXCEPTION_BREAKPOINT &&
        ctx->Rip == reinterpret_cast<DWORD64>(g_state.int3StubAddr)) {
        g_state.int3Caught = true;
        g_state.int3Rip = static_cast<uint64_t>(ctx->Rip);
        // Skip `int3` (1 byte: CC) to land on `ret`
        ctx->Rip += 1;
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    return EXCEPTION_CONTINUE_SEARCH;
}

using ReadFn = uint64_t (*)(const void*);
using WriteFn = void (*)(void*, uint64_t);
using VoidFn = void (*)();

}  // namespace

int main() {
    PVOID guard = VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
    if (!guard) {
        std::fprintf(stderr, "[FAIL] VirtualAlloc guard page (err=%lu)\n",
                     static_cast<unsigned long>(GetLastError()));
        return 1;
    }

    uint8_t* codeBuf = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!codeBuf) {
        std::fprintf(stderr, "[FAIL] VirtualAlloc code buffer (err=%lu)\n",
                     static_cast<unsigned long>(GetLastError()));
        VirtualFree(guard, 0, MEM_RELEASE);
        return 2;
    }

    // Emit tiny x64 stubs with clean `ret` landing pads
    constexpr uint8_t kReadStub[] = {0x48, 0x8B, 0x01, 0xC3};   // mov rax, [rcx]; ret
    constexpr uint8_t kWriteStub[] = {0x48, 0x89, 0x11, 0xC3};  // mov [rcx], rdx; ret
    constexpr uint8_t kUd2Stub[] = {0x0F, 0x0B, 0xC3};          // ud2; ret
    constexpr uint8_t kInt3Stub[] = {0xCC, 0xC3};               // int3; ret

    uint8_t* pRead = codeBuf + 0;
    uint8_t* pWrite = codeBuf + 16;
    uint8_t* pUd2 = codeBuf + 32;
    uint8_t* pInt3 = codeBuf + 48;

    std::memcpy(pRead, kReadStub, sizeof(kReadStub));
    std::memcpy(pWrite, kWriteStub, sizeof(kWriteStub));
    std::memcpy(pUd2, kUd2Stub, sizeof(kUd2Stub));
    std::memcpy(pInt3, kInt3Stub, sizeof(kInt3Stub));

    DWORD oldProt = 0;
    if (!VirtualProtect(codeBuf, 4096, PAGE_EXECUTE_READ, &oldProt)) {
        std::fprintf(stderr, "[FAIL] VirtualProtect RX (err=%lu)\n",
                     static_cast<unsigned long>(GetLastError()));
        VirtualFree(codeBuf, 0, MEM_RELEASE);
        VirtualFree(guard, 0, MEM_RELEASE);
        return 3;
    }
    FlushInstructionCache(GetCurrentProcess(), codeBuf, 4096);

    g_state = {};
    g_state.guardAddr = guard;
    g_state.readStubAddr = pRead;
    g_state.writeStubAddr = pWrite;
    g_state.ud2StubAddr = pUd2;
    g_state.int3StubAddr = pInt3;

    PVOID veh = AddVectoredExceptionHandler(1, ProbeVehHandler);
    if (!veh) {
        std::fprintf(stderr, "[FAIL] AddVectoredExceptionHandler\n");
        VirtualFree(codeBuf, 0, MEM_RELEASE);
        VirtualFree(guard, 0, MEM_RELEASE);
        return 4;
    }

    const auto readFn = reinterpret_cast<ReadFn>(pRead);
    const auto writeFn = reinterpret_cast<WriteFn>(pWrite);
    const auto ud2Fn = reinterpret_cast<VoidFn>(pUd2);
    const auto int3Fn = reinterpret_cast<VoidFn>(pInt3);

    (void)readFn(guard);
    writeFn(guard, 0x123456789ABCDEF0ULL);
    ud2Fn();
    int3Fn();

    RemoveVectoredExceptionHandler(veh);
    VirtualFree(codeBuf, 0, MEM_RELEASE);
    VirtualFree(guard, 0, MEM_RELEASE);

    bool ok = true;
    if (!g_state.readAvCaught || g_state.readAvIsWrite ||
        g_state.readAvAddr != reinterpret_cast<uint64_t>(guard)) {
        std::fprintf(stderr, "[FAIL] Read AV check failed\n");
        ok = false;
    } else {
        std::printf("[OK] Caught READ AV at 0x%llX (rip=0x%llX)\n",
                    static_cast<unsigned long long>(g_state.readAvAddr),
                    static_cast<unsigned long long>(g_state.readAvRip));
    }

    if (!g_state.writeAvCaught || !g_state.writeAvIsWrite ||
        g_state.writeAvAddr != reinterpret_cast<uint64_t>(guard)) {
        std::fprintf(stderr, "[FAIL] Write AV check failed\n");
        ok = false;
    } else {
        std::printf("[OK] Caught WRITE AV at 0x%llX (rip=0x%llX)\n",
                    static_cast<unsigned long long>(g_state.writeAvAddr),
                    static_cast<unsigned long long>(g_state.writeAvRip));
    }

    if (!g_state.ud2Caught) {
        std::fprintf(stderr, "[FAIL] UD2 check failed\n");
        ok = false;
    } else {
        std::printf("[OK] Caught UD2 (rip=0x%llX)\n",
                    static_cast<unsigned long long>(g_state.ud2Rip));
    }

    if (!g_state.int3Caught) {
        std::fprintf(stderr, "[FAIL] INT3 check failed\n");
        ok = false;
    } else {
        std::printf("[OK] Caught INT3 (rip=0x%llX)\n",
                    static_cast<unsigned long long>(g_state.int3Rip));
    }

    if (!ok) {
        return 5;
    }

    std::printf("[PASS] probe_veh\n");
    return 0;
}
