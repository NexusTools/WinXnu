// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "jit/arm64_decode.h"
#include "jit/cpu_state.h"
#include "jit/x64_emit.h"

#include <cstdint>

namespace winxnu::jit {

// Function pointer signature for the exact Tier 0 single-instruction fallback helper.
// Expects: rcx = Arm64CpuState*, edx = raw ARM64 instruction word, r8 = guest_pc.
using ExactInsnHelperFn = void (*)(Arm64CpuState* state, std::uint32_t raw_insn, std::uint64_t guest_pc);

// Attempts to emit native SSE4.2/AVX2/FMA3/AES-NI/PCLMULQDQ lowering for a scalar FP,
// AdvSIMD/NEON, or Crypto instruction. Falls back cleanly via `winxnu_jit_call_c_helper`
// to `fallback_fn` so every instruction matches Tier0Interp bit-for-bit.
//
// Assumes `rbp = Arm64CpuState*` and that any cached GPRs have been flushed before
// calling this function. Returns true if the instruction was handled (either inline
// or via the C helper fallback).
bool emit_neon_or_fp_insn(X64Assembler& as,
                          const DecodedInsn& insn,
                          std::uint64_t guest_pc,
                          const HostCpuFeatures& features,
                          ExactInsnHelperFn fallback_fn);

// Helper that emits a Win64 call via `winxnu_jit_call_c_helper` to `fallback_fn(rbp, raw, guest_pc)`.
void emit_call_exact_insn_helper(X64Assembler& as,
                                 ExactInsnHelperFn fn,
                                 std::uint32_t raw_insn,
                                 std::uint64_t guest_pc);

} // namespace winxnu::jit
