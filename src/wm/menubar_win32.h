// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "wm/wm_protocol.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace winxnu::wm {

inline constexpr int kMenuBarHeightDip = 28;

struct MenuBarItemHit {
    int menu_index = -1;
    RectF rect{};
};

class MenuBarWin32 {
public:
    using MenuActionCallback = std::function<void(std::uint32_t command_id)>;

    MenuBarWin32();
    ~MenuBarWin32();

    MenuBarWin32(const MenuBarWin32&) = delete;
    MenuBarWin32& operator=(const MenuBarWin32&) = delete;

    // Lifecycle: creates the borderless topmost non-activating layered popup
    // window at the top of the primary monitor and installs the foreground
    // WinEventHook for strict focus-gating.
    bool create();
    void destroy();

    // Strict focus-gating registry: MenuBar is visible ONLY when a registered
    // WinXNU macOS HWND holds foreground focus.
    void register_app_hwnd(HWND hwnd);
    void unregister_app_hwnd(HWND hwnd);
    [[nodiscard]] bool is_app_hwnd_registered(HWND hwnd) const;
    [[nodiscard]] bool is_visible() const noexcept { return visible_; }

    // Model & appearance state.
    void set_model(const MenuBarModel& model);
    [[nodiscard]] const MenuBarModel& model() const noexcept { return model_; }

    void set_appearance(WindowAppearance appearance);
    [[nodiscard]] WindowAppearance appearance() const noexcept { return appearance_; }

    void set_active_menu_index(int index);
    [[nodiscard]] int active_menu_index() const noexcept { return active_menu_index_; }

    void set_action_callback(MenuActionCallback cb);

    // Explicitly re-evaluate foreground focus and update visibility.
    void sync_visibility_to_foreground();

    // Positioning & hit-testing.
    void reposition_to_monitor(HMONITOR monitor);
    [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
    [[nodiscard]] const std::vector<MenuBarItemHit>& item_hits() const noexcept { return item_hits_; }
    [[nodiscard]] int hit_test_menu(float x, float y) const noexcept;

    // Trigger redraw of the layered surface.
    void repaint();

    // Deterministic offline rendering for visual verification tests.
    // Returns true on success and writes a 32-bit BGRA BMP file to `path`.
    static bool render_menubar_to_bmp(
        const std::string& path,
        int width,
        int height,
        const MenuBarModel& model,
        WindowAppearance appearance,
        int active_menu_idx = -1);

    // Shared internal helper used by menubar_popup.cpp to paint the bar into
    // an existing 32-bit PARGB DIB bitmap context without duplicating styling.
    static std::vector<MenuBarItemHit> paint_menubar_surface(
        void* gdiplus_graphics,
        int width,
        int height,
        const MenuBarModel& model,
        WindowAppearance appearance,
        int active_menu_idx);

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    static void CALLBACK win_event_proc(
        HWINEVENTHOOK hook,
        DWORD event,
        HWND hwnd,
        LONG id_object,
        LONG id_child,
        DWORD event_thread,
        DWORD event_time);

    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);
    void on_foreground_changed(HWND fg_hwnd);
    void handle_click(int x, int y);

    HWND hwnd_ = nullptr;
    HWINEVENTHOOK focus_hook_ = nullptr;
    ULONG_PTR gdiplus_token_ = 0;

    mutable std::mutex mutex_;
    std::unordered_set<HWND> registered_hwnds_;

    MenuBarModel model_;
    WindowAppearance appearance_ = WindowAppearance::AquaDark;
    int active_menu_index_ = -1;
    bool visible_ = false;
    int width_ = 1280;
    int height_ = kMenuBarHeightDip;
    std::vector<MenuBarItemHit> item_hits_;
    MenuActionCallback action_callback_;
};

} // namespace winxnu::wm
