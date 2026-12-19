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
#include <string>
#include <vector>

namespace winxnu::wm {

struct PopupItemHit {
    int item_index = -1;
    RectF rect{};
    bool has_submenu = false;
};

class MenuBarPopup {
public:
    using ItemSelectedCallback = std::function<void(std::uint32_t command_id)>;
    using DismissCallback = std::function<void()>;

    MenuBarPopup();
    ~MenuBarPopup();

    MenuBarPopup(const MenuBarPopup&) = delete;
    MenuBarPopup& operator=(const MenuBarPopup&) = delete;

    // Show a rounded frosted macOS dropdown menu anchored at screen coords (x, y).
    bool show(
        int screen_x,
        int screen_y,
        const std::vector<MenuItemDesc>& items,
        WindowAppearance appearance,
        int hovered_item_idx = -1);

    void hide();
    [[nodiscard]] bool is_visible() const noexcept { return visible_; }
    [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
    [[nodiscard]] int hovered_index() const noexcept { return hovered_index_; }

    void set_hovered_index(int index);
    void set_on_selected(ItemSelectedCallback cb);
    void set_on_dismiss(DismissCallback cb);

    // Deterministic offline rendering combining MenuBar + open dropdown into
    // a single 32-bit BMP file for crisp visual verification.
    static bool render_menubar_and_popup_to_bmp(
        const std::string& path,
        int width,
        int height,
        const MenuBarModel& model,
        WindowAppearance appearance,
        int open_menu_idx,
        int hovered_item_idx = -1);

    // Shared internal helper to compute popup dimensions for a menu item list.
    static void measure_popup(
        const std::vector<MenuItemDesc>& items,
        int& out_width,
        int& out_height);

    // Shared internal helper to draw the rounded frosted dropdown at (ox, oy).
    static std::vector<PopupItemHit> paint_popup_surface(
        void* gdiplus_graphics,
        int ox,
        int oy,
        int popup_w,
        int popup_h,
        const std::vector<MenuItemDesc>& items,
        WindowAppearance appearance,
        int hovered_item_idx);

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT handle_message(UINT msg, WPARAM wp, LPARAM lp);
    void repaint();
    void update_submenu_for_hover(int item_idx);

    HWND hwnd_ = nullptr;
    ULONG_PTR gdiplus_token_ = 0;
    std::vector<MenuItemDesc> items_;
    std::vector<PopupItemHit> item_hits_;
    WindowAppearance appearance_ = WindowAppearance::AquaDark;
    int hovered_index_ = -1;
    int popup_w_ = 220;
    int popup_h_ = 120;
    bool visible_ = false;
    ItemSelectedCallback on_selected_;
    DismissCallback on_dismiss_;
    MenuBarPopup* submenu_ = nullptr;
};

} // namespace winxnu::wm
