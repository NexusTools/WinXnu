// SPDX-License-Identifier: GPL-3.0-or-later
#include "jit/regalloc.h"

#include "jit/cpu_state.h"

#include <algorithm>
#include <cstddef>

namespace winxnu::jit {

std::int32_t LocalRegCache::guest_reg_offset(std::uint8_t guest_reg) noexcept {
    if (guest_reg < 31) {
        return static_cast<std::int32_t>(offsetof(Arm64CpuState, x) +
                                         static_cast<std::size_t>(guest_reg) * 8u);
    }
    return static_cast<std::int32_t>(offsetof(Arm64CpuState, sp));
}

int LocalRegCache::find_guest(std::uint8_t guest_reg) const noexcept {
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        if (slots_[i].valid && slots_[i].guest == guest_reg) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

int LocalRegCache::pick_slot() {
    // Prefer an empty slot first.
    for (std::size_t i = 0; i < slots_.size(); ++i) {
        if (!slots_[i].valid) {
            slots_[i].host = kPool[i];
            return static_cast<int>(i);
        }
    }

    // LRU eviction.
    std::size_t victim = 0;
    std::uint64_t oldest = slots_[0].last_use;
    for (std::size_t i = 1; i < slots_.size(); ++i) {
        if (slots_[i].last_use < oldest) {
            oldest = slots_[i].last_use;
            victim = i;
        }
    }

    if (slots_[victim].dirty) {
        emit_store(slots_[victim].guest, slots_[victim].host);
        slots_[victim].dirty = false;
    }
    slots_[victim].valid = false;
    slots_[victim].guest = 0xFF;
    return static_cast<int>(victim);
}

void LocalRegCache::emit_load(Reg64 host, std::uint8_t guest_reg) {
    as_.mov(host, MemOp::base_disp(Reg64::Rbp, guest_reg_offset(guest_reg)));
}

void LocalRegCache::emit_store(std::uint8_t guest_reg, Reg64 host) {
    as_.mov(MemOp::base_disp(Reg64::Rbp, guest_reg_offset(guest_reg)), host);
}

Reg64 LocalRegCache::acquire_read(std::uint8_t guest_reg) {
    ++tick_;
    int idx = find_guest(guest_reg);
    if (idx >= 0) {
        slots_[static_cast<std::size_t>(idx)].last_use = tick_;
        return slots_[static_cast<std::size_t>(idx)].host;
    }
    idx = pick_slot();
    auto& slot = slots_[static_cast<std::size_t>(idx)];
    slot.guest = guest_reg;
    slot.valid = true;
    slot.dirty = false;
    slot.last_use = tick_;
    emit_load(slot.host, guest_reg);
    return slot.host;
}

Reg64 LocalRegCache::acquire_write(std::uint8_t guest_reg) {
    ++tick_;
    int idx = find_guest(guest_reg);
    if (idx >= 0) {
        auto& slot = slots_[static_cast<std::size_t>(idx)];
        slot.dirty = true;
        slot.last_use = tick_;
        return slot.host;
    }
    idx = pick_slot();
    auto& slot = slots_[static_cast<std::size_t>(idx)];
    slot.guest = guest_reg;
    slot.valid = true;
    slot.dirty = true;
    slot.last_use = tick_;
    return slot.host;
}

Reg64 LocalRegCache::acquire_rw(std::uint8_t guest_reg) {
    ++tick_;
    int idx = find_guest(guest_reg);
    if (idx >= 0) {
        auto& slot = slots_[static_cast<std::size_t>(idx)];
        slot.dirty = true;
        slot.last_use = tick_;
        return slot.host;
    }
    idx = pick_slot();
    auto& slot = slots_[static_cast<std::size_t>(idx)];
    slot.guest = guest_reg;
    slot.valid = true;
    slot.dirty = true;
    slot.last_use = tick_;
    emit_load(slot.host, guest_reg);
    return slot.host;
}

void LocalRegCache::flush_reg(std::uint8_t guest_reg) {
    const int idx = find_guest(guest_reg);
    if (idx < 0) {
        return;
    }
    auto& slot = slots_[static_cast<std::size_t>(idx)];
    if (slot.dirty) {
        emit_store(slot.guest, slot.host);
        slot.dirty = false;
    }
}

void LocalRegCache::flush_all() {
    for (auto& slot : slots_) {
        if (slot.valid && slot.dirty) {
            emit_store(slot.guest, slot.host);
            slot.dirty = false;
        }
    }
}

void LocalRegCache::invalidate_all() {
    flush_all();
    reset_no_flush();
}

void LocalRegCache::reset_no_flush() noexcept {
    for (auto& slot : slots_) {
        slot.valid = false;
        slot.dirty = false;
        slot.guest = 0xFF;
        slot.last_use = 0;
    }
    tick_ = 0;
}

Reg64 RegAllocPlan::reg_for(std::uint32_t value_id) const noexcept {
    for (const LiveInterval& iv : intervals) {
        if (iv.value_id == value_id) {
            return iv.assigned;
        }
    }
    return Reg64::None;
}

std::int32_t RegAllocPlan::spill_for(std::uint32_t value_id) const noexcept {
    for (const LiveInterval& iv : intervals) {
        if (iv.value_id == value_id) {
            return iv.spill_slot;
        }
    }
    return -1;
}

RegAllocPlan run_linear_scan(const std::vector<LiveInterval>& intervals) {
    static constexpr std::array<Reg64, kAllocatableGprCount> kPool = {
        Reg64::Rbx, Reg64::Rsi, Reg64::Rdi,
        Reg64::R8,  Reg64::R9,  Reg64::R10, Reg64::R11,
        Reg64::R12, Reg64::R13, Reg64::R14, Reg64::R15,
    };

    RegAllocPlan plan;
    plan.intervals = intervals;
    plan.spill_slots_used = 0;

    // Reset any prior assignments.
    for (LiveInterval& iv : plan.intervals) {
        iv.assigned = Reg64::None;
        iv.spill_slot = -1;
    }

    // Sort indices by increasing start point (tie-break by end, then value_id).
    std::vector<std::size_t> order(plan.intervals.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const LiveInterval& ia = plan.intervals[a];
        const LiveInterval& ib = plan.intervals[b];
        if (ia.start != ib.start) {
            return ia.start < ib.start;
        }
        if (ia.end != ib.end) {
            return ia.end < ib.end;
        }
        return ia.value_id < ib.value_id;
    });

    std::vector<Reg64> free_regs(kPool.rbegin(), kPool.rend());
    std::vector<std::int32_t> free_spills;
    // Active holds indices into plan.intervals, kept sorted by increasing end point.
    std::vector<std::size_t> active;
    // Active spilled holds indices into plan.intervals whose spill slot is currently occupied.
    std::vector<std::size_t> active_spills;

    auto acquire_spill = [&]() -> std::int32_t {
        if (!free_spills.empty()) {
            const std::int32_t slot = free_spills.back();
            free_spills.pop_back();
            return slot;
        }
        const auto slot = static_cast<std::int32_t>(plan.spill_slots_used);
        ++plan.spill_slots_used;
        return slot;
    };

    auto insert_active = [&](std::size_t idx) {
        const std::uint32_t end = plan.intervals[idx].end;
        auto it = active.begin();
        while (it != active.end() && plan.intervals[*it].end <= end) {
            ++it;
        }
        active.insert(it, idx);
    };

    for (const std::size_t idx : order) {
        LiveInterval& cur = plan.intervals[idx];

        // Expire old register intervals that end strictly before cur.start (or <= cur.start).
        auto it = active.begin();
        while (it != active.end()) {
            if (plan.intervals[*it].end < cur.start) {
                free_regs.push_back(plan.intervals[*it].assigned);
                it = active.erase(it);
            } else {
                break;
            }
        }

        // Expire old spilled intervals so their spill slots can be reused.
        auto sit = active_spills.begin();
        while (sit != active_spills.end()) {
            if (plan.intervals[*sit].end < cur.start) {
                free_spills.push_back(plan.intervals[*sit].spill_slot);
                sit = active_spills.erase(sit);
            } else {
                ++sit;
            }
        }

        if (!free_regs.empty()) {
            cur.assigned = free_regs.back();
            free_regs.pop_back();
            insert_active(idx);
        } else {
            // Spill at interval (Poletto & Sarkar): compare against the longest-lived active interval.
            const std::size_t spill_idx = active.back();
            LiveInterval& spill = plan.intervals[spill_idx];
            if (spill.end > cur.end) {
                cur.assigned = spill.assigned;
                spill.assigned = Reg64::None;
                spill.spill_slot = acquire_spill();
                active.pop_back();
                active_spills.push_back(spill_idx);
                insert_active(idx);
            } else {
                cur.assigned = Reg64::None;
                cur.spill_slot = acquire_spill();
                active_spills.push_back(idx);
            }
        }
    }

    return plan;
}

} // namespace winxnu::jit
