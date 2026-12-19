// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "jit/code_cache.h"
#include "jit/cpu_state.h"
#include "jit/interp.h"
#include "jit/x64_emit.h"

#include <cstddef>
#include <cstdint>
#include <vector>

namespace winxnu::jit {

class Tier1Jit {
public:
    static constexpr std::size_t kMaxBlockInsns = 128;

    explicit Tier1Jit(InterpMemory mem,
                      SvcCallback svc_cb = nullptr,
                      void* svc_ctx = nullptr,
                      std::size_t slab_size = kDefaultSlabSize);
    ~Tier1Jit();

    Tier1Jit(const Tier1Jit&) = delete;
    Tier1Jit& operator=(const Tier1Jit&) = delete;

    // Compiles (or returns cached) basic block starting at guest_pc.
    TranslatedBlock* compile_block(std::uint64_t guest_pc);

    // Executes guest code starting at state.pc for up to max_blocks dispatches.
    // Returns the number of block entries executed.
    std::uint64_t run(Arm64CpuState& state, std::uint64_t max_blocks = 100000);

    // Executes a single basic block starting at state.pc.
    ExitReason run_one_block(Arm64CpuState& state);

    // Invalidates compiled blocks overlapping [start, start + length) (SMC support).
    std::size_t invalidate_range(std::uint64_t start, std::uint64_t length) noexcept;

    CodeCache& code_cache() noexcept { return cache_; }
    const CodeCache& code_cache() const noexcept { return cache_; }

    const HostCpuFeatures& features() const noexcept { return features_; }

    // Internal runtime context stored in state.helper_ctx during JIT execution.
    struct RuntimeCtx {
        InterpMemory mem{};
        SvcCallback svc_cb = nullptr;
        void* svc_ctx = nullptr;
    };

private:
    RuntimeCtx rt_ctx_{};
    HostCpuFeatures features_{};
    CodeCache cache_;
    IbtcEntry* ibtc_ = nullptr;
    std::uint8_t* last_patch_site_ = nullptr;
    std::uint64_t last_branch_from_pc_ = 0;

    void emit_exit_trampoline(X64Assembler& as, ExitReason reason);
    void emit_ibtc_dispatch(X64Assembler& as);
    void emit_ras_return_dispatch(X64Assembler& as);
    static void exec_exact_helper(Arm64CpuState* state,
                                  std::uint32_t raw_insn,
                                  std::uint64_t guest_pc);
    static std::uint32_t exec_svc_helper(Arm64CpuState* state,
                                         std::uint32_t imm,
                                         std::uint64_t next_pc);
};

} // namespace winxnu::jit
