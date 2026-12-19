// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "wm/wm_protocol.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace winxnu::wm {

struct WindowRecord {
    CGWindowID window_id = kInvalidWindowId;
    std::uint32_t owner_pid = 0;
    std::wstring title;
    RectF bounds{};
    WindowLevel level = WindowLevel::Normal;
    WindowChromeStyle chrome_style = WindowChromeStyle::MacAuthentic;
    WindowAppearance appearance = WindowAppearance::AquaLight;
    float alpha = 1.0f;
    bool visible = true;
    bool focused = false;
    std::uint64_t z_order = 0;
};

class WindowTable {
public:
    WindowTable() = default;

    CGWindowID create_window(
        std::uint32_t owner_pid,
        const std::wstring& title,
        const RectF& bounds,
        WindowLevel level = WindowLevel::Normal,
        WindowChromeStyle chrome_style = WindowChromeStyle::MacAuthentic,
        WindowAppearance appearance = WindowAppearance::AquaLight);

    bool destroy_window(CGWindowID id);
    bool set_bounds(CGWindowID id, const RectF& bounds);
    bool set_title(CGWindowID id, const std::wstring& title);
    bool set_level(CGWindowID id, WindowLevel level);
    bool set_alpha(CGWindowID id, float alpha);
    bool set_appearance(CGWindowID id, WindowAppearance appearance);
    bool set_visible(CGWindowID id, bool visible);
    bool order_front(CGWindowID id);
    bool focus_window(CGWindowID id);

    [[nodiscard]] CGWindowID focused_window() const;
    [[nodiscard]] std::optional<WindowRecord> get_window(CGWindowID id) const;
    [[nodiscard]] std::vector<WindowRecord> list_windows_sorted() const;
    [[nodiscard]] CGWindowID hit_test(float x, float y) const;
    [[nodiscard]] std::vector<WmShmWindowSlot> export_shm_slots() const;
    [[nodiscard]] std::size_t size() const;

private:
    mutable std::mutex mutex_;
    std::unordered_map<CGWindowID, WindowRecord> windows_;
    CGWindowID next_id_ = 1;
    std::uint64_t next_z_order_ = 1;
    CGWindowID focused_id_ = kInvalidWindowId;
};

} // namespace winxnu::wm
