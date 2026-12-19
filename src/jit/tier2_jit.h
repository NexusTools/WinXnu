// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "jit/code_cache.h"
#include "jit/cpu_state.h"
#include "jit/interp.h"
#include "jit/ir.h"
#include "jit/regalloc.h"
#include "jit/tier1_jit.h"
#include "jit/tier2_opt.h"
#include "jit/x64_emit.h"

#include <cstddef>
#include <cstdint>
#include <unordered_map>

namespace winxnu::jit {

class Tier2Jit {
public:
    static constexpr std::uint64_t kHotThreshold = 256;

    explicit Tier2Jit(InterpMemory mem,
                      SvcCallback svc_cb = nullptr,
                      void* svc_ctx = nullptr,
                      std::size_t slab_size = kDefaultSlabSize);
    ~Tier2Jit();

    Tier2Jit(const Tier2Jit&) = delete;
    Tier2Jit& operator=(const Tier2Jit&) = delete;

    TranslatedBlock* compile_region(std::uint64_t guest_pc, OptStats* out_stats = nullptr);

    std::uint64_t run_tier2(Arm64CpuState& state, std::uint64_t max_blocks = 100000);

    // Starts in Tier 1 and promotes hot blocks at kHotThreshold hits to Tier 2.
    std::uint64_t run_tiered(Arm64CpuState& state, std::uint64_t max_blocks = 100000);

    std::size_t invalidate_range(std::uint64_t start, std::uint64_t length) noexcept;

    CodeCache& code_cache() noexcept { return cache_; }
    const CodeCache& code_cache() const noexcept { return cache_; }

    const OptStats& last_opt_stats() const noexcept { return last_stats_; }
    std::uint64_t promoted_count() const noexcept { return promoted_count_; }

private:
    Tier1Jit::RuntimeCtx rt_ctx_{};
    CodeCache cache_;
    Tier1Jit tier1_;
    IbtcEntry* ibtc_ = nullptr;
    OptStats last_stats_{};
    std::uint64_t promoted_count_ = 0;
    std::unordered_map<std::uint64_t, std::uint64_t> tier1_hits_;

    static void exec_exact_helper(Arm64CpuState* state,
                                  std::uint32_t raw_insn,
                                  std::uint64_t guest_pc);
    static std::uint32_t exec_svc_helper(Arm64CpuState* state,
                                         std::uint32_t imm,
                                         std::uint64_t next_pc);
    static bool exec_load_mem_helper(Arm64CpuState* state,
                                     std::uint64_t addr,
                                     std::uint64_t size,
                                     std::uint64_t* out_val);
    static bool exec_store_mem_helper(Arm64CpuState* state,
                                      std::uint64_t addr,
                                      std::uint64_t size,
                                      std::uint64_t val);
};

} // namespace winxnu::jit
