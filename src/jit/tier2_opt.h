// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "jit/ir.h"

#include <cstdint>

namespace winxnu::jit {

struct OptStats {
    std::uint32_t dead_flags_eliminated = 0;
    std::uint32_t cmp_branch_fused = 0;
    std::uint32_t cmp_csel_fused = 0;
    std::uint32_t adrp_add_folded = 0;
    std::uint32_t llsc_cas_fused = 0;
    std::uint32_t cse_eliminated = 0;
    std::uint32_t dce_eliminated = 0;
    std::uint32_t constants_folded = 0;
};

[[nodiscard]] OptStats optimize_ir(IrFunction& fn);

} // namespace winxnu::jit
