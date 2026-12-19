// SPDX-License-Identifier: GPL-3.0-or-later
#include "wm/window_table.h"

#include <algorithm>

namespace winxnu::wm {

namespace {

bool window_sort_back_to_front(const WindowRecord& a, const WindowRecord& b) noexcept {
    const auto level_a = static_cast<std::int32_t>(a.level);
    const auto level_b = static_cast<std::int32_t>(b.level);
    if (level_a != level_b) {
        return level_a < level_b;
    }
    if (a.z_order != b.z_order) {
        return a.z_order < b.z_order;
    }
    return a.window_id < b.window_id;
}

} // namespace

CGWindowID WindowTable::create_window(
    std::uint32_t owner_pid,
    const std::wstring& title,
    const RectF& bounds,
    WindowLevel level,
    WindowChromeStyle chrome_style,
    WindowAppearance appearance) {
    std::lock_guard<std::mutex> lock(mutex_);
    const CGWindowID id = next_id_++;
    WindowRecord rec;
    rec.window_id = id;
    rec.owner_pid = owner_pid;
    rec.title = title;
    rec.bounds = bounds;
    rec.level = level;
    rec.chrome_style = chrome_style;
    rec.appearance = appearance;
    rec.alpha = 1.0f;
    rec.visible = true;
    rec.focused = false;
    rec.z_order = next_z_order_++;
    windows_.emplace(id, std::move(rec));
    return id;
}

bool WindowTable::destroy_window(CGWindowID id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = windows_.find(id);
    if (it == windows_.end()) {
        return false;
    }
    windows_.erase(it);
    if (focused_id_ == id) {
        focused_id_ = kInvalidWindowId;
    }
    return true;
}

bool WindowTable::set_bounds(CGWindowID id, const RectF& bounds) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = windows_.find(id);
    if (it == windows_.end()) {
        return false;
    }
    it->second.bounds = bounds;
    return true;
}

bool WindowTable::set_title(CGWindowID id, const std::wstring& title) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = windows_.find(id);
    if (it == windows_.end()) {
        return false;
    }
    it->second.title = title;
    return true;
}

bool WindowTable::set_level(CGWindowID id, WindowLevel level) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = windows_.find(id);
    if (it == windows_.end()) {
        return false;
    }
    it->second.level = level;
    return true;
}

bool WindowTable::set_alpha(CGWindowID id, float alpha) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = windows_.find(id);
    if (it == windows_.end()) {
        return false;
    }
    it->second.alpha = std::clamp(alpha, 0.0f, 1.0f);
    return true;
}

bool WindowTable::set_appearance(CGWindowID id, WindowAppearance appearance) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = windows_.find(id);
    if (it == windows_.end()) {
        return false;
    }
    it->second.appearance = appearance;
    return true;
}

bool WindowTable::set_visible(CGWindowID id, bool visible) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = windows_.find(id);
    if (it == windows_.end()) {
        return false;
    }
    it->second.visible = visible;
    if (!visible && focused_id_ == id) {
        it->second.focused = false;
        focused_id_ = kInvalidWindowId;
    }
    return true;
}

bool WindowTable::order_front(CGWindowID id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = windows_.find(id);
    if (it == windows_.end()) {
        return false;
    }
    it->second.z_order = next_z_order_++;
    return true;
}

bool WindowTable::focus_window(CGWindowID id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (id == kInvalidWindowId) {
        if (focused_id_ != kInvalidWindowId) {
            const auto prev = windows_.find(focused_id_);
            if (prev != windows_.end()) {
                prev->second.focused = false;
            }
            focused_id_ = kInvalidWindowId;
        }
        return true;
    }

    const auto it = windows_.find(id);
    if (it == windows_.end()) {
        return false;
    }
    if (focused_id_ != kInvalidWindowId && focused_id_ != id) {
        const auto prev = windows_.find(focused_id_);
        if (prev != windows_.end()) {
            prev->second.focused = false;
        }
    }
    it->second.focused = true;
    it->second.z_order = next_z_order_++;
    focused_id_ = id;
    return true;
}

CGWindowID WindowTable::focused_window() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return focused_id_;
}

std::optional<WindowRecord> WindowTable::get_window(CGWindowID id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = windows_.find(id);
    if (it == windows_.end()) {
        return std::nullopt;
    }
    return it->second;
}

std::vector<WindowRecord> WindowTable::list_windows_sorted() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<WindowRecord> result;
    result.reserve(windows_.size());
    for (const auto& [id, rec] : windows_) {
        (void)id;
        result.push_back(rec);
    }
    std::sort(result.begin(), result.end(), window_sort_back_to_front);
    return result;
}

CGWindowID WindowTable::hit_test(float x, float y) const {
    const auto sorted = list_windows_sorted();
    for (auto it = sorted.rbegin(); it != sorted.rend(); ++it) {
        if (it->visible && it->alpha > 0.0f && it->bounds.contains(x, y)) {
            return it->window_id;
        }
    }
    return kInvalidWindowId;
}

std::vector<WmShmWindowSlot> WindowTable::export_shm_slots() const {
    const auto sorted = list_windows_sorted();
    std::vector<WmShmWindowSlot> slots;
    slots.reserve(sorted.size());
    for (const auto& rec : sorted) {
        WmShmWindowSlot slot;
        slot.window_id = rec.window_id;
        slot.owner_pid = rec.owner_pid;
        slot.level = static_cast<std::uint32_t>(static_cast<std::int32_t>(rec.level));
        slot.x = rec.bounds.x;
        slot.y = rec.bounds.y;
        slot.w = rec.bounds.w;
        slot.h = rec.bounds.h;
        slot.alpha = rec.alpha;
        slot.visible = rec.visible ? 1u : 0u;
        slot.focused = rec.focused ? 1u : 0u;
        slot.appearance = static_cast<std::uint8_t>(rec.appearance);
        slot.reserved = 0u;
        slots.push_back(slot);
    }
    return slots;
}

std::size_t WindowTable::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return windows_.size();
}

} // namespace winxnu::wm
