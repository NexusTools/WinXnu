// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "wm/window_table.h"
#include "wm/wm_protocol.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>

namespace winxnu::wm {

class SkylightMigServer {
public:
    static constexpr const char* kServiceName = "com.apple.windowserver.active";

    explicit SkylightMigServer(WindowTable& window_table) noexcept;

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
    bool order_front(CGWindowID id);
    bool focus_window(CGWindowID id);

    void post_event(const SLSEventRecord& ev);
    [[nodiscard]] bool poll_event(SLSEventRecord& out);
    [[nodiscard]] std::size_t pending_event_count() const;

    [[nodiscard]] WindowTable& window_table() noexcept;
    [[nodiscard]] const WindowTable& window_table() const noexcept;

private:
    WindowTable& window_table_;
    mutable std::mutex event_mutex_;
    std::deque<SLSEventRecord> events_;
};

} // namespace winxnu::wm
