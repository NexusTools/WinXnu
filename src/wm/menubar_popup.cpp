// SPDX-License-Identifier: GPL-3.0-or-later
#include "wm/menubar_popup.h"
#include "wm/menubar_win32.h"

#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <cstring>
#include <fstream>
#include <vector>

namespace winxnu::wm {

namespace {

constexpr wchar_t kPopupClassName[] = L"WinXNU_MenuBar_Popup";
constexpr int kItemHeight = 22;
constexpr int kSepHeight = 9;
constexpr int kPopupPadY = 5;
constexpr int kPopupMinWidth = 220;
constexpr int kPopupPadX = 12;

struct GdiPlusScopePopup {
    ULONG_PTR token = 0;
    bool ok = false;
    GdiPlusScopePopup() {
        Gdiplus::GdiplusStartupInput input;
        ok = (Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok);
    }
    ~GdiPlusScopePopup() {
        if (ok && token != 0) {
            Gdiplus::GdiplusShutdown(token);
        }
    }
};

void add_rounded_rect_popup(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r) {
    const float d = r * 2.0f;
    path.Reset();
    if (d <= 0.0f) {
        path.AddRectangle(Gdiplus::RectF(x, y, w, h));
        return;
    }
    path.AddArc(x, y, d, d, 180.0f, 90.0f);
    path.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    path.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    path.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
}

bool write_popup_bgra_bmp(const std::string& path, int width, int height, const std::uint8_t* pixels, int stride) {
    if (width <= 0 || height <= 0 || pixels == nullptr) {
        return false;
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        return false;
    }
    const std::uint32_t row_bytes = static_cast<std::uint32_t>(width * 4);
    const std::uint32_t data_size = row_bytes * static_cast<std::uint32_t>(height);

    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + data_size;

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = width;
    bih.biHeight = -height;
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = data_size;

    out.write(reinterpret_cast<const char*>(&bfh), sizeof(bfh));
    out.write(reinterpret_cast<const char*>(&bih), sizeof(bih));
    for (int y = 0; y < height; ++y) {
        out.write(reinterpret_cast<const char*>(pixels + static_cast<std::ptrdiff_t>(y) * stride), row_bytes);
    }
    return out.good();
}

} // namespace

MenuBarPopup::MenuBarPopup() = default;

MenuBarPopup::~MenuBarPopup() {
    hide();
    delete submenu_;
    submenu_ = nullptr;
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (gdiplus_token_ != 0) {
        Gdiplus::GdiplusShutdown(gdiplus_token_);
        gdiplus_token_ = 0;
    }
}

void MenuBarPopup::measure_popup(
    const std::vector<MenuItemDesc>& items,
    int& out_width,
    int& out_height) {
    int h = kPopupPadY * 2;
    int max_chars = 16;
    for (const auto& item : items) {
        if (item.is_separator) {
            h += kSepHeight;
        } else {
            h += kItemHeight;
            const int len = static_cast<int>(item.title.size() + item.shortcut.size() + 6);
            max_chars = std::max(max_chars, len);
        }
    }
    out_width = std::max(kPopupMinWidth, max_chars * 7 + kPopupPadX * 2 + 24);
    out_height = h;
}

std::vector<PopupItemHit> MenuBarPopup::paint_popup_surface(
    void* gdiplus_graphics,
    int ox,
    int oy,
    int popup_w,
    int popup_h,
    const std::vector<MenuItemDesc>& items,
    WindowAppearance appearance,
    int hovered_item_idx) {
    std::vector<PopupItemHit> hits;
    auto* g = static_cast<Gdiplus::Graphics*>(gdiplus_graphics);
    if (g == nullptr || popup_w <= 0 || popup_h <= 0) {
        return hits;
    }

    const bool dark = (appearance == WindowAppearance::AquaDark);
    g->SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g->SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

    const float fx = static_cast<float>(ox);
    const float fy = static_cast<float>(oy);
    const float fw = static_cast<float>(popup_w);
    const float fh = static_cast<float>(popup_h);

    // Subtle macOS drop shadow
    for (int s = 3; s >= 1; --s) {
        const float pad = static_cast<float>(s) * 2.0f;
        Gdiplus::GraphicsPath shadow_path;
        add_rounded_rect_popup(shadow_path, fx - pad * 0.5f, fy + static_cast<float>(s), fw + pad, fh + pad, 9.0f);
        Gdiplus::SolidBrush shadow_brush(Gdiplus::Color(static_cast<BYTE>(28 - s * 6), 0, 0, 0));
        g->FillPath(&shadow_brush, &shadow_path);
    }

    // Rounded frosted menu surface
    Gdiplus::GraphicsPath bg_path;
    add_rounded_rect_popup(bg_path, fx, fy, fw, fh, 8.0f);
    Gdiplus::SolidBrush bg_brush(dark
        ? Gdiplus::Color(242, 42, 42, 46)
        : Gdiplus::Color(244, 248, 248, 250));
    g->FillPath(&bg_brush, &bg_path);

    Gdiplus::Pen border_pen(dark
        ? Gdiplus::Color(110, 255, 255, 255)
        : Gdiplus::Color(55, 0, 0, 0), 1.0f);
    g->DrawPath(&border_pen, &bg_path);

    Gdiplus::FontFamily family(L"Segoe UI");
    Gdiplus::Font item_font(&family, 12.5f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::Font shortcut_font(&family, 12.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);

    Gdiplus::StringFormat sf_left;
    sf_left.SetAlignment(Gdiplus::StringAlignmentNear);
    sf_left.SetLineAlignment(Gdiplus::StringAlignmentCenter);

    Gdiplus::StringFormat sf_right;
    sf_right.SetAlignment(Gdiplus::StringAlignmentFar);
    sf_right.SetLineAlignment(Gdiplus::StringAlignmentCenter);

    const Gdiplus::Color fg_normal = dark
        ? Gdiplus::Color(248, 244, 244, 248)
        : Gdiplus::Color(242, 24, 24, 28);
    const Gdiplus::Color fg_disabled = dark
        ? Gdiplus::Color(135, 180, 180, 190)
        : Gdiplus::Color(125, 110, 110, 120);
    const Gdiplus::Color fg_shortcut = dark
        ? Gdiplus::Color(165, 210, 210, 220)
        : Gdiplus::Color(150, 90, 90, 100);
    const Gdiplus::Color sep_color = dark
        ? Gdiplus::Color(65, 255, 255, 255)
        : Gdiplus::Color(40, 0, 0, 0);

    Gdiplus::SolidBrush hover_brush(Gdiplus::Color(255, 0, 122, 255)); // #007AFF
    Gdiplus::SolidBrush white_brush(Gdiplus::Color(255, 255, 255, 255));
    Gdiplus::SolidBrush normal_brush(fg_normal);
    Gdiplus::SolidBrush disabled_brush(fg_disabled);
    Gdiplus::SolidBrush shortcut_brush(fg_shortcut);
    Gdiplus::Pen sep_pen(sep_color, 1.0f);

    float cy = fy + static_cast<float>(kPopupPadY);
    for (std::size_t i = 0; i < items.size(); ++i) {
        const auto& item = items[i];
        if (item.is_separator) {
            const float sy = cy + static_cast<float>(kSepHeight) * 0.5f;
            g->DrawLine(&sep_pen, fx + 12.0f, sy, fx + fw - 12.0f, sy);
            cy += static_cast<float>(kSepHeight);
            continue;
        }

        const bool is_hovered = (static_cast<int>(i) == hovered_item_idx) && item.enabled;
        if (is_hovered) {
            Gdiplus::GraphicsPath pill;
            add_rounded_rect_popup(pill, fx + 5.0f, cy, fw - 10.0f, static_cast<float>(kItemHeight), 4.5f);
            g->FillPath(&hover_brush, &pill);
        }

        Gdiplus::Brush* text_br = is_hovered
            ? static_cast<Gdiplus::Brush*>(&white_brush)
            : (item.enabled ? static_cast<Gdiplus::Brush*>(&normal_brush) : static_cast<Gdiplus::Brush*>(&disabled_brush));
        Gdiplus::Brush* sc_br = is_hovered
            ? static_cast<Gdiplus::Brush*>(&white_brush)
            : (item.enabled ? static_cast<Gdiplus::Brush*>(&shortcut_brush) : static_cast<Gdiplus::Brush*>(&disabled_brush));

        if (item.checked) {
            Gdiplus::RectF chk_rect(fx + 9.0f, cy, 14.0f, static_cast<float>(kItemHeight));
            g->DrawString(L"\u2713", 1, &item_font, chk_rect, &sf_left, text_br);
        }

        Gdiplus::RectF title_rect(fx + 24.0f, cy, fw - 92.0f, static_cast<float>(kItemHeight));
        g->DrawString(item.title.c_str(), static_cast<int>(item.title.size()), &item_font, title_rect, &sf_left, text_br);

        if (!item.submenu.empty()) {
            Gdiplus::RectF arrow_rect(fx + fw - 26.0f, cy, 14.0f, static_cast<float>(kItemHeight));
            g->DrawString(L"\u203A", 1, &item_font, arrow_rect, &sf_right, text_br);
        } else if (!item.shortcut.empty()) {
            Gdiplus::RectF sc_rect(fx + fw - 84.0f, cy, 70.0f, static_cast<float>(kItemHeight));
            g->DrawString(item.shortcut.c_str(), static_cast<int>(item.shortcut.size()), &shortcut_font, sc_rect, &sf_right, sc_br);
        }

        hits.push_back(PopupItemHit{
            static_cast<int>(i),
            RectF{fx, cy, fw, static_cast<float>(kItemHeight)},
            !item.submenu.empty(),
        });
        cy += static_cast<float>(kItemHeight);
    }

    return hits;
}

bool MenuBarPopup::show(
    int screen_x,
    int screen_y,
    const std::vector<MenuItemDesc>& items,
    WindowAppearance appearance,
    int hovered_item_idx) {
    if (gdiplus_token_ == 0) {
        Gdiplus::GdiplusStartupInput input;
        Gdiplus::GdiplusStartup(&gdiplus_token_, &input, nullptr);
    }

    items_ = items;
    appearance_ = appearance;
    hovered_index_ = hovered_item_idx;
    measure_popup(items_, popup_w_, popup_h_);

    if (hwnd_ == nullptr) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = &MenuBarPopup::wnd_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        wc.lpszClassName = kPopupClassName;
        RegisterClassExW(&wc);

        hwnd_ = CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
            kPopupClassName,
            L"WinXNU MenuBar Popup",
            WS_POPUP,
            screen_x,
            screen_y,
            popup_w_,
            popup_h_,
            nullptr,
            nullptr,
            GetModuleHandleW(nullptr),
            this);
        if (hwnd_ == nullptr) {
            return false;
        }
    } else {
        SetWindowPos(hwnd_, HWND_TOPMOST, screen_x, screen_y, popup_w_, popup_h_, SWP_NOACTIVATE);
    }

    visible_ = true;
    repaint();
    ShowWindow(hwnd_, SW_SHOWNA);
    return true;
}

void MenuBarPopup::hide() {
    visible_ = false;
    if (submenu_ != nullptr) {
        submenu_->hide();
    }
    if (hwnd_ != nullptr) {
        ShowWindow(hwnd_, SW_HIDE);
    }
}

void MenuBarPopup::set_hovered_index(int index) {
    if (hovered_index_ == index) {
        return;
    }
    hovered_index_ = index;
    repaint();
    update_submenu_for_hover(index);
}

void MenuBarPopup::update_submenu_for_hover(int item_idx) {
    if (item_idx < 0 || item_idx >= static_cast<int>(items_.size())) {
        if (submenu_ != nullptr) {
            submenu_->hide();
        }
        return;
    }
    const auto& item = items_[static_cast<std::size_t>(item_idx)];
    if (item.submenu.empty() || !item.enabled) {
        if (submenu_ != nullptr) {
            submenu_->hide();
        }
        return;
    }
    if (submenu_ == nullptr) {
        submenu_ = new MenuBarPopup();
        submenu_->set_on_selected(on_selected_);
    }
    RECT rc{};
    if (hwnd_ != nullptr) {
        GetWindowRect(hwnd_, &rc);
    }
    int sub_y = rc.top;
    for (const auto& hit : item_hits_) {
        if (hit.item_index == item_idx) {
            sub_y = rc.top + static_cast<int>(hit.rect.y) - kPopupPadY;
            break;
        }
    }
    submenu_->show(rc.right - 2, sub_y, item.submenu, appearance_, -1);
}

void MenuBarPopup::set_on_selected(ItemSelectedCallback cb) {
    on_selected_ = std::move(cb);
}

void MenuBarPopup::set_on_dismiss(DismissCallback cb) {
    on_dismiss_ = std::move(cb);
}

void MenuBarPopup::repaint() {
    if (hwnd_ == nullptr) {
        return;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = popup_w_;
    bmi.bmiHeader.biHeight = -popup_h_;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screen_dc = GetDC(nullptr);
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    HBITMAP bmp = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp != nullptr && bits != nullptr) {
        HGDIOBJ old_bmp = SelectObject(mem_dc, bmp);
        std::memset(bits, 0, static_cast<std::size_t>(popup_w_) * static_cast<std::size_t>(popup_h_) * 4U);

        {
            Gdiplus::Graphics g(mem_dc);
            item_hits_ = paint_popup_surface(&g, 0, 0, popup_w_, popup_h_, items_, appearance_, hovered_index_);
        }

        RECT rc{};
        GetWindowRect(hwnd_, &rc);
        POINT dst{rc.left, rc.top};
        SIZE sz{popup_w_, popup_h_};
        POINT src{0, 0};
        BLENDFUNCTION bf{};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = 255;
        bf.AlphaFormat = AC_SRC_ALPHA;
        UpdateLayeredWindow(hwnd_, screen_dc, &dst, &sz, mem_dc, &src, 0, &bf, ULW_ALPHA);

        SelectObject(mem_dc, old_bmp);
        DeleteObject(bmp);
    }
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, screen_dc);
}

bool MenuBarPopup::render_menubar_and_popup_to_bmp(
    const std::string& path,
    int width,
    int height,
    const MenuBarModel& model,
    WindowAppearance appearance,
    int open_menu_idx,
    int hovered_item_idx) {
    if (width <= 0 || height <= 0) {
        return false;
    }
    GdiPlusScopePopup gdi;
    if (!gdi.ok) {
        return false;
    }

    Gdiplus::Bitmap bitmap(width, height, PixelFormat32bppARGB);
    Gdiplus::Graphics g(&bitmap);
    const bool dark = (appearance == WindowAppearance::AquaDark);

    // Rich macOS wallpaper-style gradient background behind the bar + dropdown
    Gdiplus::LinearGradientBrush wall(
        Gdiplus::PointF(0.0f, 0.0f),
        Gdiplus::PointF(static_cast<float>(width), static_cast<float>(height)),
        dark ? Gdiplus::Color(255, 24, 30, 52) : Gdiplus::Color(255, 198, 218, 244),
        dark ? Gdiplus::Color(255, 42, 24, 48) : Gdiplus::Color(255, 224, 212, 238));
    g.FillRectangle(&wall, 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height));

    const auto hits = MenuBarWin32::paint_menubar_surface(
        &g, width, kMenuBarHeightDip, model, appearance, open_menu_idx);

    if (open_menu_idx >= 0 && open_menu_idx < static_cast<int>(model.menus.size())) {
        int anchor_x = 12;
        for (const auto& h : hits) {
            if (h.menu_index == open_menu_idx) {
                anchor_x = static_cast<int>(h.rect.x);
                break;
            }
        }
        const auto& items = model.menus[static_cast<std::size_t>(open_menu_idx)].items;
        int pw = 0;
        int ph = 0;
        measure_popup(items, pw, ph);
        paint_popup_surface(&g, anchor_x, kMenuBarHeightDip + 2, pw, ph, items, appearance, hovered_item_idx);
    }

    Gdiplus::BitmapData data{};
    Gdiplus::Rect rect(0, 0, width, height);
    if (bitmap.LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &data) != Gdiplus::Ok) {
        return false;
    }
    const bool ok = write_popup_bgra_bmp(path, width, height, static_cast<const std::uint8_t*>(data.Scan0), data.Stride);
    bitmap.UnlockBits(&data);
    return ok;
}

LRESULT CALLBACK MenuBarPopup::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    auto* self = reinterpret_cast<MenuBarPopup*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self != nullptr) {
        return self->handle_message(msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT MenuBarPopup::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_MOUSEMOVE: {
        const float y = static_cast<float>(static_cast<int>(static_cast<short>(HIWORD(lp))));
        int found = -1;
        for (const auto& hit : item_hits_) {
            if (y >= hit.rect.y && y < (hit.rect.y + hit.rect.h)) {
                found = hit.item_index;
                break;
            }
        }
        set_hovered_index(found);
        return 0;
    }
    case WM_LBUTTONUP: {
        if (hovered_index_ >= 0 && hovered_index_ < static_cast<int>(items_.size())) {
            const auto& item = items_[static_cast<std::size_t>(hovered_index_)];
            if (item.enabled && item.submenu.empty()) {
                const auto cmd = item.command_id;
                hide();
                if (on_selected_) {
                    on_selected_(cmd);
                }
                if (on_dismiss_) {
                    on_dismiss_();
                }
            }
        }
        return 0;
    }
    default:
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }
}

} // namespace winxnu::wm
