// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "jit/x64_emit.h"

#include <cstdint>

namespace winxnu::jit {

// Captures ARM64 NZCV flags into [rbp + offsetof(Arm64CpuState, nzcv)]
// immediately after an x86-64 addition instruction (C = CF).
void emit_capture_nzcv_add(X64Assembler& as, Reg64 scratch1, Reg64 scratch2);

// Captures ARM64 NZCV flags into [rbp + offsetof(Arm64CpuState, nzcv)]
// immediately after an x86-64 subtraction/compare instruction (C = !CF).
void emit_capture_nzcv_sub(X64Assembler& as, Reg64 scratch1, Reg64 scratch2);

// Captures ARM64 NZCV flags into [rbp + offsetof(Arm64CpuState, nzcv)]
// immediately after an x86-64 logical/test instruction (C = 0, V = 0).
void emit_capture_nzcv_logic(X64Assembler& as, Reg64 scratch1);

// Emits a conditional branch to `taken` if ARM64 condition code `arm_cond`
// (bits 3:0) holds according to [rbp + offsetof(Arm64CpuState, nzcv)].
void emit_branch_if_arm64_cond(X64Assembler& as,
                               std::uint8_t arm_cond,
                               Label& taken,
                               Reg64 scratch);

// Evaluates ARM64 condition code `arm_cond` (0..15) into `dst` (0 or 1).
void emit_eval_arm64_cond(X64Assembler& as,
                          std::uint8_t arm_cond,
                          Reg64 dst,
                          Reg64 scratch);

} // namespace winxnu::jit
