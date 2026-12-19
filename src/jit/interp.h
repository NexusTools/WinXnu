// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "jit/cpu_state.h"

#include <cstddef>
#include <cstdint>

namespace winxnu::jit {

struct InterpMemory {
    using ReadFn = bool (*)(std::uint64_t addr, void* out, std::size_t size, void* ctx);
    using WriteFn = bool (*)(std::uint64_t addr, const void* in, std::size_t size, void* ctx);

    ReadFn read_fn = nullptr;
    WriteFn write_fn = nullptr;
    void* ctx = nullptr;

    [[nodiscard]] bool read(std::uint64_t addr, void* out, std::size_t size) const noexcept;
    [[nodiscard]] bool write(std::uint64_t addr, const void* in, std::size_t size) const noexcept;
};

using SvcCallback = bool (*)(Arm64CpuState& state, std::uint32_t imm, void* ctx);

class Tier0Interp {
public:
    explicit Tier0Interp(InterpMemory mem = {},
                         SvcCallback svc_cb = nullptr,
                         void* svc_ctx = nullptr) noexcept
        : mem_(mem), svc_cb_(svc_cb), svc_ctx_(svc_ctx) {}

    // Execute a single ARM64 instruction at state.pc.
    // Returns true if execution may continue, false on exit/fault/stop.
    bool step(Arm64CpuState& state) const noexcept;

    // Execute up to max_insns instructions. Returns count executed.
    std::uint64_t run(Arm64CpuState& state, std::uint64_t max_insns) const noexcept;

private:
    InterpMemory mem_;
    SvcCallback svc_cb_;
    void* svc_ctx_;
};

} // namespace winxnu::jit
