// SPDX-License-Identifier: GPL-3.0-or-later
#include "wm/skylight_mig.h"

namespace winxnu::wm {

SkylightMigServer::SkylightMigServer(WindowTable& window_table) noexcept
    : window_table_(window_table) {}

CGWindowID SkylightMigServer::create_window(
    std::uint32_t owner_pid,
    const std::wstring& title,
    const RectF& bounds,
    WindowLevel level,
    WindowChromeStyle chrome_style,
    WindowAppearance appearance) {
    return window_table_.create_window(
        owner_pid,
        title,
        bounds,
        level,
        chrome_style,
        appearance);
}

bool SkylightMigServer::destroy_window(CGWindowID id) {
    return window_table_.destroy_window(id);
}

bool SkylightMigServer::set_bounds(CGWindowID id, const RectF& bounds) {
    return window_table_.set_bounds(id, bounds);
}

bool SkylightMigServer::set_title(CGWindowID id, const std::wstring& title) {
    return window_table_.set_title(id, title);
}

bool SkylightMigServer::set_level(CGWindowID id, WindowLevel level) {
    return window_table_.set_level(id, level);
}

bool SkylightMigServer::set_alpha(CGWindowID id, float alpha) {
    return window_table_.set_alpha(id, alpha);
}

bool SkylightMigServer::set_appearance(CGWindowID id, WindowAppearance appearance) {
    return window_table_.set_appearance(id, appearance);
}

bool SkylightMigServer::order_front(CGWindowID id) {
    return window_table_.order_front(id);
}

bool SkylightMigServer::focus_window(CGWindowID id) {
    const CGWindowID previous = window_table_.focused_window();
    if (!window_table_.focus_window(id)) {
        return false;
    }

    if (previous != kInvalidWindowId && previous != id) {
        SLSEventRecord lost;
        lost.kind = SLSEventKind::WindowFocusLost;
        lost.window_id = previous;
        post_event(lost);
    }
    if (id != kInvalidWindowId && id != previous) {
        SLSEventRecord gained;
        gained.kind = SLSEventKind::WindowFocusGained;
        gained.window_id = id;
        post_event(gained);
    }
    return true;
}

void SkylightMigServer::post_event(const SLSEventRecord& ev) {
    std::lock_guard<std::mutex> lock(event_mutex_);
    events_.push_back(ev);
}

bool SkylightMigServer::poll_event(SLSEventRecord& out) {
    std::lock_guard<std::mutex> lock(event_mutex_);
    if (events_.empty()) {
        return false;
    }
    out = events_.front();
    events_.pop_front();
    return true;
}

std::size_t SkylightMigServer::pending_event_count() const {
    std::lock_guard<std::mutex> lock(event_mutex_);
    return events_.size();
}

WindowTable& SkylightMigServer::window_table() noexcept {
    return window_table_;
}

const WindowTable& SkylightMigServer::window_table() const noexcept {
    return window_table_;
}

} // namespace winxnu::wm
