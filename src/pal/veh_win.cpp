#include "pal/veh_win.h"

#include "common/log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <vector>

namespace winxnu::pal {

namespace {

struct RangeEntry {
    std::uint64_t id = 0;
    std::uintptr_t base = 0;
    std::size_t size = 0;
    FaultHandler handler;
};

struct VehState {
    SRWLOCK lock = SRWLOCK_INIT;
    PVOID handle = nullptr;
    std::atomic<std::uint64_t> next_id{1};
    std::vector<RangeEntry> ranges;
    FaultHandler default_handler;
};

VehState g_veh_state;

FaultKind classify_exception(const EXCEPTION_RECORD* rec) noexcept {
    switch (rec->ExceptionCode) {
        case EXCEPTION_ACCESS_VIOLATION: {
            if (rec->NumberParameters >= 1) {
                const ULONG_PTR op = rec->ExceptionInformation[0];
                if (op == 0) return FaultKind::AccessViolationRead;
                if (op == 1) return FaultKind::AccessViolationWrite;
                if (op == 8) return FaultKind::AccessViolationExec;
            }
            return FaultKind::AccessViolationRead;
        }
        case EXCEPTION_ILLEGAL_INSTRUCTION:
            return FaultKind::IllegalInstruction;
        case EXCEPTION_BREAKPOINT:
            return FaultKind::Breakpoint;
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
            return FaultKind::IntDivideByZero;
        case EXCEPTION_SINGLE_STEP:
            return FaultKind::SingleStep;
        default:
            return FaultKind::Unknown;
    }
}

LONG CALLBACK veh_dispatch(PEXCEPTION_POINTERS info) {
    if (info == nullptr || info->ExceptionRecord == nullptr) {
        return EXCEPTION_CONTINUE_SEARCH;
    }

    const EXCEPTION_RECORD* rec = info->ExceptionRecord;
    FaultInfo fault{};
    fault.kind = classify_exception(rec);
    fault.nt_exception_code = rec->ExceptionCode;
    fault.fault_ip = reinterpret_cast<std::uintptr_t>(rec->ExceptionAddress);
    if (rec->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && rec->NumberParameters >= 2) {
        fault.fault_address = static_cast<std::uintptr_t>(rec->ExceptionInformation[1]);
    }
    fault.native_context = info->ContextRecord;

    std::vector<FaultHandler> matched;
    FaultHandler fallback;

    AcquireSRWLockShared(&g_veh_state.lock);
    for (const auto& entry : g_veh_state.ranges) {
        const std::uintptr_t end = entry.base + entry.size;
        const bool ip_hit = (fault.fault_ip >= entry.base && fault.fault_ip < end);
        const bool addr_hit = (fault.fault_address >= entry.base && fault.fault_address < end);
        if ((ip_hit || addr_hit) && entry.handler) {
            matched.push_back(entry.handler);
        }
    }
    fallback = g_veh_state.default_handler;
    ReleaseSRWLockShared(&g_veh_state.lock);

    for (const auto& handler : matched) {
        if (handler(fault) == VehAction::ContinueExecution) {
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }

    if (fallback && fallback(fault) == VehAction::ContinueExecution) {
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    return EXCEPTION_CONTINUE_SEARCH;
}

} // namespace

VehManager::~VehManager() {
    if (this == &instance()) {
        uninstall();
    }
}

VehManager& VehManager::instance() noexcept {
    static VehManager inst;
    return inst;
}

Status VehManager::install() {
    AcquireSRWLockExclusive(&g_veh_state.lock);
    if (g_veh_state.handle != nullptr) {
        ReleaseSRWLockExclusive(&g_veh_state.lock);
        return Status::Ok();
    }
    PVOID h = AddVectoredExceptionHandler(1, &veh_dispatch);
    if (h == nullptr) {
        const DWORD err = GetLastError();
        ReleaseSRWLockExclusive(&g_veh_state.lock);
        return Status::Error(ErrorCode::OsError, "AddVectoredExceptionHandler failed", err);
    }
    g_veh_state.handle = h;
    ReleaseSRWLockExclusive(&g_veh_state.lock);
    WINXNU_LOG(LogChannel::Info, "VEH installed");
    return Status::Ok();
}

void VehManager::uninstall() noexcept {
    AcquireSRWLockExclusive(&g_veh_state.lock);
    PVOID h = g_veh_state.handle;
    g_veh_state.handle = nullptr;
    g_veh_state.ranges.clear();
    g_veh_state.default_handler = nullptr;
    ReleaseSRWLockExclusive(&g_veh_state.lock);

    if (h != nullptr) {
        RemoveVectoredExceptionHandler(h);
        WINXNU_LOG(LogChannel::Info, "VEH uninstalled");
    }
}

bool VehManager::is_installed() const noexcept {
    AcquireSRWLockShared(&g_veh_state.lock);
    const bool installed = (g_veh_state.handle != nullptr);
    ReleaseSRWLockShared(&g_veh_state.lock);
    return installed;
}

Result<std::uint64_t> VehManager::register_range(std::uintptr_t base,
                                                 std::size_t size,
                                                 FaultHandler handler) {
    if (size == 0 || !handler) {
        return Status::Error(ErrorCode::InvalidArgument, "VEH range size must be > 0 and handler valid");
    }
    const std::uint64_t id = g_veh_state.next_id.fetch_add(1, std::memory_order_relaxed);
    AcquireSRWLockExclusive(&g_veh_state.lock);
    g_veh_state.ranges.push_back(RangeEntry{id, base, size, std::move(handler)});
    ReleaseSRWLockExclusive(&g_veh_state.lock);
    return id;
}

Status VehManager::unregister_range(std::uint64_t id) {
    AcquireSRWLockExclusive(&g_veh_state.lock);
    bool removed = false;
    for (auto it = g_veh_state.ranges.begin(); it != g_veh_state.ranges.end(); ++it) {
        if (it->id == id) {
            g_veh_state.ranges.erase(it);
            removed = true;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_veh_state.lock);
    if (!removed) {
        return Status::Error(ErrorCode::NotFound, "VEH range id not found");
    }
    return Status::Ok();
}

void VehManager::set_default_handler(FaultHandler handler) {
    AcquireSRWLockExclusive(&g_veh_state.lock);
    g_veh_state.default_handler = std::move(handler);
    ReleaseSRWLockExclusive(&g_veh_state.lock);
}

} // namespace winxnu::pal
