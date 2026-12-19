#pragma once

#include "common/status.h"

#include <cstdint>
#include <functional>

namespace winxnu::pal {

enum class FaultKind : std::uint8_t {
    Unknown = 0,
    AccessViolationRead = 1,
    AccessViolationWrite = 2,
    AccessViolationExec = 3,
    IllegalInstruction = 4,
    Breakpoint = 5,
    IntDivideByZero = 6,
    SingleStep = 7,
};

enum class VehAction : std::uint8_t {
    ContinueSearch = 0,
    ContinueExecution = 1,
};

struct FaultInfo {
    FaultKind kind = FaultKind::Unknown;
    std::uintptr_t fault_ip = 0;
    std::uintptr_t fault_address = 0;
    std::uint32_t nt_exception_code = 0;
    void* native_context = nullptr; // PCONTEXT on Windows
};

using FaultHandler = std::function<VehAction(const FaultInfo&)>;

class VehManager {
public:
    VehManager() = default;
    ~VehManager();

    VehManager(const VehManager&) = delete;
    VehManager& operator=(const VehManager&) = delete;

    [[nodiscard]] Status install();
    void uninstall() noexcept;
    [[nodiscard]] bool is_installed() const noexcept;

    // Registers a handler for faults where fault_ip or fault_address falls in [base, base + size).
    [[nodiscard]] Result<std::uint64_t> register_range(std::uintptr_t base,
                                                       std::size_t size,
                                                       FaultHandler handler);
    [[nodiscard]] Status unregister_range(std::uint64_t id);

    // Optional fallback handler if no registered range handles the fault.
    void set_default_handler(FaultHandler handler);

    // Singleton accessor for the active process-wide VEH manager.
    static VehManager& instance() noexcept;
};

} // namespace winxnu::pal
