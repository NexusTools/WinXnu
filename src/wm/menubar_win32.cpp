// SPDX-License-Identifier: GPL-3.0-or-later
#include "wm/menubar_win32.h"

#include <objidl.h>
#include <gdiplus.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <fstream>
#include <vector>

namespace winxnu::wm {

namespace {

constexpr wchar_t kMenuBarClassName[] = L"WinXNU_MenuBar_Window";
MenuBarWin32* g_menubar_instance = nullptr;

struct GdiPlusScope {
    ULONG_PTR token = 0;
    bool ok = false;
    GdiPlusScope() {
        Gdiplus::GdiplusStartupInput input;
        ok = (Gdiplus::GdiplusStartup(&token, &input, nullptr) == Gdiplus::Ok);
    }
    ~GdiPlusScope() {
        if (ok && token != 0) {
            Gdiplus::GdiplusShutdown(token);
        }
    }
};

void add_rounded_rect(Gdiplus::GraphicsPath& path, float x, float y, float w, float h, float r) {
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

std::wstring format_clock_string() {
    const auto now = std::chrono::system_clock::now();
    const std::time_t tt = std::chrono::system_clock::to_time_t(now);
    std::tm local_tm{};
    localtime_s(&local_tm, &tt);
    wchar_t buf[64]{};
    std::wcsftime(buf, sizeof(buf) / sizeof(buf[0]), L"%a %b %e  %I:%M %p", &local_tm);
    return std::wstring(buf);
}

bool write_bgra_bmp(const std::string& path, int width, int height, const std::uint8_t* pixels, int stride) {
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
    bfh.bfType = 0x4D42; // 'BM'
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + data_size;

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = width;
    bih.biHeight = -height; // top-down DIB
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

MenuBarWin32::MenuBarWin32() {
    model_ = MenuBarModel::build_default_app_menubar("Finder", "com.apple.finder");
}

MenuBarWin32::~MenuBarWin32() {
    destroy();
}

bool MenuBarWin32::create() {
    if (hwnd_ != nullptr) {
        return true;
    }

    if (gdiplus_token_ == 0) {
        Gdiplus::GdiplusStartupInput input;
        Gdiplus::GdiplusStartup(&gdiplus_token_, &input, nullptr);
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &MenuBarWin32::wnd_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.lpszClassName = kMenuBarClassName;
    RegisterClassExW(&wc);

    const HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (GetMonitorInfoW(mon, &mi)) {
        width_ = mi.rcMonitor.right - mi.rcMonitor.left;
    } else {
        width_ = GetSystemMetrics(SM_CXSCREEN);
    }
    height_ = kMenuBarHeightDip;

    g_menubar_instance = this;
    hwnd_ = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_LAYERED,
        kMenuBarClassName,
        L"WinXNU MenuBar",
        WS_POPUP,
        mi.rcMonitor.left,
        mi.rcMonitor.top,
        width_,
        height_,
        nullptr,
        nullptr,
        GetModuleHandleW(nullptr),
        this);

    if (hwnd_ == nullptr) {
        g_menubar_instance = nullptr;
        return false;
    }

    focus_hook_ = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND,
        EVENT_SYSTEM_FOREGROUND,
        nullptr,
        &MenuBarWin32::win_event_proc,
        0,
        0,
        WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    repaint();
    sync_visibility_to_foreground();
    return true;
}

void MenuBarWin32::destroy() {
    if (focus_hook_ != nullptr) {
        UnhookWinEvent(focus_hook_);
        focus_hook_ = nullptr;
    }
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (g_menubar_instance == this) {
        g_menubar_instance = nullptr;
    }
    if (gdiplus_token_ != 0) {
        Gdiplus::GdiplusShutdown(gdiplus_token_);
        gdiplus_token_ = 0;
    }
    visible_ = false;
}

void MenuBarWin32::register_app_hwnd(HWND hwnd) {
    if (hwnd == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        registered_hwnds_.insert(hwnd);
    }
    sync_visibility_to_foreground();
}

void MenuBarWin32::unregister_app_hwnd(HWND hwnd) {
    if (hwnd == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        registered_hwnds_.erase(hwnd);
    }
    sync_visibility_to_foreground();
}

bool MenuBarWin32::is_app_hwnd_registered(HWND hwnd) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return registered_hwnds_.find(hwnd) != registered_hwnds_.end();
}

void MenuBarWin32::set_model(const MenuBarModel& model) {
    model_ = model;
    active_menu_index_ = -1;
    repaint();
}

void MenuBarWin32::set_appearance(WindowAppearance appearance) {
    appearance_ = appearance;
    repaint();
}

void MenuBarWin32::set_active_menu_index(int index) {
    active_menu_index_ = index;
    repaint();
}

void MenuBarWin32::set_action_callback(MenuActionCallback cb) {
    action_callback_ = std::move(cb);
}

void MenuBarWin32::sync_visibility_to_foreground() {
    on_foreground_changed(GetForegroundWindow());
}

void MenuBarWin32::on_foreground_changed(HWND fg_hwnd) {
    const bool show = (fg_hwnd != nullptr) && is_app_hwnd_registered(fg_hwnd);
    visible_ = show;
    if (hwnd_ != nullptr) {
        ShowWindow(hwnd_, show ? SW_SHOWNA : SW_HIDE);
        if (show) {
            reposition_to_monitor(MonitorFromWindow(fg_hwnd, MONITOR_DEFAULTTONEAREST));
            repaint();
        }
    }
}

void MenuBarWin32::reposition_to_monitor(HMONITOR monitor) {
    if (hwnd_ == nullptr || monitor == nullptr) {
        return;
    }
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(monitor, &mi)) {
        return;
    }
    width_ = mi.rcMonitor.right - mi.rcMonitor.left;
    height_ = kMenuBarHeightDip;
    SetWindowPos(
        hwnd_,
        HWND_TOPMOST,
        mi.rcMonitor.left,
        mi.rcMonitor.top,
        width_,
        height_,
        SWP_NOACTIVATE);
}

int MenuBarWin32::hit_test_menu(float x, float y) const noexcept {
    for (const auto& hit : item_hits_) {
        if (hit.rect.contains(x, y)) {
            return hit.menu_index;
        }
    }
    return -1;
}

void MenuBarWin32::handle_click(int x, int y) {
    const int idx = hit_test_menu(static_cast<float>(x), static_cast<float>(y));
    if (idx < 0) {
        set_active_menu_index(-1);
        return;
    }
    set_active_menu_index(active_menu_index_ == idx ? -1 : idx);
    if (action_callback_ && idx < static_cast<int>(model_.menus.size())) {
        const auto& menu = model_.menus[static_cast<std::size_t>(idx)];
        if (!menu.items.empty()) {
            action_callback_(menu.items.front().command_id);
        }
    }
}

std::vector<MenuBarItemHit> MenuBarWin32::paint_menubar_surface(
    void* gdiplus_graphics,
    int width,
    int height,
    const MenuBarModel& model,
    WindowAppearance appearance,
    int active_menu_idx) {
    std::vector<MenuBarItemHit> hits;
    auto* g = static_cast<Gdiplus::Graphics*>(gdiplus_graphics);
    if (g == nullptr || width <= 0 || height <= 0) {
        return hits;
    }

    const bool dark = (appearance == WindowAppearance::AquaDark);
    g->SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g->SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

    // Translucent frosted macOS backdrop
    const Gdiplus::Color bg_top = dark
        ? Gdiplus::Color(235, 30, 30, 34)
        : Gdiplus::Color(232, 245, 245, 249);
    const Gdiplus::Color bg_bot = dark
        ? Gdiplus::Color(230, 24, 24, 28)
        : Gdiplus::Color(228, 236, 236, 242);
    Gdiplus::LinearGradientBrush bg_brush(
        Gdiplus::PointF(0.0f, 0.0f),
        Gdiplus::PointF(0.0f, static_cast<float>(height)),
        bg_top,
        bg_bot);
    g->FillRectangle(&bg_brush, 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height));

    // Hairline bottom separator
    const Gdiplus::Color sep_col = dark
        ? Gdiplus::Color(90, 255, 255, 255)
        : Gdiplus::Color(60, 0, 0, 0);
    Gdiplus::Pen sep_pen(sep_col, 1.0f);
    g->DrawLine(&sep_pen, 0.0f, static_cast<float>(height) - 0.5f, static_cast<float>(width), static_cast<float>(height) - 0.5f);

    const Gdiplus::Color fg_col = dark
        ? Gdiplus::Color(245, 245, 245, 248)
        : Gdiplus::Color(242, 22, 22, 26);
    const Gdiplus::Color pill_col = dark
        ? Gdiplus::Color(85, 255, 255, 255)
        : Gdiplus::Color(48, 0, 0, 0);

    Gdiplus::SolidBrush text_brush(fg_col);
    Gdiplus::SolidBrush pill_brush(pill_col);

    Gdiplus::FontFamily font_family(L"Segoe UI");
    Gdiplus::Font regular_font(&font_family, 12.5f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::Font bold_font(&font_family, 12.5f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font badge_font(&font_family, 10.5f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);

    Gdiplus::StringFormat sf;
    sf.SetAlignment(Gdiplus::StringAlignmentCenter);
    sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);

    float cursor_x = 12.0f;
    const float bar_h = static_cast<float>(height);

    for (std::size_t i = 0; i < model.menus.size(); ++i) {
        const auto& menu = model.menus[i];
        const bool is_active = (static_cast<int>(i) == active_menu_idx);
        const std::wstring label = menu.is_apple_menu ? L"\u25C9" : menu.title;
        const Gdiplus::Font& font = (menu.is_bold || menu.is_apple_menu) ? bold_font : regular_font;

        Gdiplus::RectF bounds{};
        g->MeasureString(label.c_str(), static_cast<int>(label.size()), &font, Gdiplus::PointF(0.0f, 0.0f), &bounds);
        const float item_w = std::max(menu.is_apple_menu ? 30.0f : 36.0f, bounds.Width + 18.0f);
        const float item_h = bar_h - 6.0f;
        const float item_y = 3.0f;

        if (is_active) {
            Gdiplus::GraphicsPath pill;
            add_rounded_rect(pill, cursor_x, item_y, item_w, item_h, 5.0f);
            g->FillPath(&pill_brush, &pill);
        }

        if (menu.is_apple_menu) {
            // Crisp stylized Apple/WinXNU glyph mark
            const float cx = cursor_x + item_w * 0.5f;
            const float cy = bar_h * 0.5f + 0.5f;
            g->FillEllipse(&text_brush, cx - 5.5f, cy - 4.5f, 11.0f, 10.5f);
            g->FillEllipse(&text_brush, cx - 0.5f, cy - 8.5f, 4.5f, 4.0f);
            Gdiplus::SolidBrush bite_brush(dark ? Gdiplus::Color(235, 28, 28, 32) : Gdiplus::Color(232, 240, 240, 245));
            g->FillEllipse(&bite_brush, cx + 2.8f, cy - 2.0f, 4.5f, 5.0f);
        } else {
            Gdiplus::RectF text_rect(cursor_x, 0.0f, item_w, bar_h);
            g->DrawString(label.c_str(), static_cast<int>(label.size()), &font, text_rect, &sf, &text_brush);
        }

        hits.push_back(MenuBarItemHit{static_cast<int>(i), RectF{cursor_x, 0.0f, item_w, bar_h}});
        cursor_x += item_w + 2.0f;
    }

    // Right-aligned clock + M6 architecture pill
    const std::wstring clock_str = format_clock_string();
    Gdiplus::RectF clock_bounds{};
    g->MeasureString(clock_str.c_str(), static_cast<int>(clock_str.size()), &regular_font, Gdiplus::PointF(0.0f, 0.0f), &clock_bounds);
    const float clock_w = clock_bounds.Width + 10.0f;
    const float clock_x = static_cast<float>(width) - clock_w - 10.0f;
    Gdiplus::RectF clock_rect(clock_x, 0.0f, clock_w, bar_h);
    g->DrawString(clock_str.c_str(), static_cast<int>(clock_str.size()), &regular_font, clock_rect, &sf, &text_brush);

    const float badge_w = 30.0f;
    const float badge_h = 17.0f;
    const float badge_x = clock_x - badge_w - 8.0f;
    const float badge_y = (bar_h - badge_h) * 0.5f;
    Gdiplus::GraphicsPath badge_path;
    add_rounded_rect(badge_path, badge_x, badge_y, badge_w, badge_h, 4.5f);
    Gdiplus::SolidBrush badge_bg(Gdiplus::Color(255, 0, 122, 255));
    g->FillPath(&badge_bg, &badge_path);
    Gdiplus::SolidBrush white_brush(Gdiplus::Color(255, 255, 255, 255));
    Gdiplus::RectF badge_rect(badge_x, badge_y, badge_w, badge_h);
    g->DrawString(L"M6", 2, &badge_font, badge_rect, &sf, &white_brush);

    return hits;
}

void MenuBarWin32::repaint() {
    if (hwnd_ == nullptr) {
        return;
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width_;
    bmi.bmiHeader.biHeight = -height_;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screen_dc = GetDC(nullptr);
    HDC mem_dc = CreateCompatibleDC(screen_dc);
    HBITMAP bmp = CreateDIBSection(screen_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp != nullptr && bits != nullptr) {
        HGDIOBJ old_bmp = SelectObject(mem_dc, bmp);
        std::memset(bits, 0, static_cast<std::size_t>(width_) * static_cast<std::size_t>(height_) * 4U);

        {
            Gdiplus::Graphics g(mem_dc);
            item_hits_ = paint_menubar_surface(&g, width_, height_, model_, appearance_, active_menu_index_);
        }

        RECT rc{};
        GetWindowRect(hwnd_, &rc);
        POINT dst{rc.left, rc.top};
        SIZE sz{width_, height_};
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

bool MenuBarWin32::render_menubar_to_bmp(
    const std::string& path,
    int width,
    int height,
    const MenuBarModel& model,
    WindowAppearance appearance,
    int active_menu_idx) {
    if (width <= 0 || height <= 0) {
        return false;
    }
    GdiPlusScope gdi;
    if (!gdi.ok) {
        return false;
    }

    Gdiplus::Bitmap bitmap(width, height, PixelFormat32bppARGB);
    Gdiplus::Graphics g(&bitmap);
    const bool dark = (appearance == WindowAppearance::AquaDark);
    g.Clear(dark ? Gdiplus::Color(255, 22, 22, 26) : Gdiplus::Color(255, 228, 232, 240));
    paint_menubar_surface(&g, width, height, model, appearance, active_menu_idx);

    Gdiplus::BitmapData data{};
    Gdiplus::Rect rect(0, 0, width, height);
    if (bitmap.LockBits(&rect, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &data) != Gdiplus::Ok) {
        return false;
    }
    const bool ok = write_bgra_bmp(path, width, height, static_cast<const std::uint8_t*>(data.Scan0), data.Stride);
    bitmap.UnlockBits(&data);
    return ok;
}

LRESULT CALLBACK MenuBarWin32::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    auto* self = reinterpret_cast<MenuBarWin32*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self != nullptr) {
        return self->handle_message(msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT MenuBarWin32::handle_message(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_LBUTTONDOWN: {
        const int x = static_cast<int>(static_cast<short>(LOWORD(lp)));
        const int y = static_cast<int>(static_cast<short>(HIWORD(lp)));
        handle_click(x, y);
        return 0;
    }
    case WM_NCHITTEST:
        return HTCLIENT;
    default:
        return DefWindowProcW(hwnd_, msg, wp, lp);
    }
}

void CALLBACK MenuBarWin32::win_event_proc(
    HWINEVENTHOOK /*hook*/,
    DWORD event,
    HWND hwnd,
    LONG /*id_object*/,
    LONG /*id_child*/,
    DWORD /*event_thread*/,
    DWORD /*event_time*/) {
    if (event == EVENT_SYSTEM_FOREGROUND && g_menubar_instance != nullptr) {
        g_menubar_instance->on_foreground_changed(hwnd);
    }
}

} // namespace winxnu::wm
