// SPDX-License-Identifier: GPL-3.0-or-later
#include "wm/win32_host.h"

#include <dwmapi.h>
#include <windowsx.h>

#include <cmath>
#include <fstream>
#include <vector>

namespace winxnu::wm {
namespace {

constexpr wchar_t kWindowClassName[] = L"WinXNU_RootlessHostWindow";

// Windows 11 DWM rounded corner constants (safe under WINVER=0x0A00).
constexpr DWORD kDwmwaWindowCornerPreference = 33;
constexpr DWORD kDwmwcpRound = 2;
constexpr DWORD kDwmwaUseImmersiveDarkMode = 20;

ATOM register_host_class() noexcept {
    static ATOM atom = 0;
    if (atom != 0) {
        return atom;
    }
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        return DefWindowProcW(hwnd, msg, wp, lp);
    };
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.lpszClassName = kWindowClassName;
    atom = RegisterClassExW(&wc);
    return atom;
}

bool point_in_circle(float px, float py, float cx, float cy, float r) noexcept {
    const float dx = px - cx;
    const float dy = py - cy;
    return (dx * dx + dy * dy) <= (r * r);
}

} // namespace

TrafficLightHover TrafficLightGeometry::hit_test(float x, float y) const noexcept {
    const float r = radius + 2.0f; // Slight hit-target padding for usability.
    if (point_in_circle(x, y, close_cx, center_y, r)) {
        return TrafficLightHover::Close;
    }
    if (point_in_circle(x, y, minimize_cx, center_y, r)) {
        return TrafficLightHover::Minimize;
    }
    if (point_in_circle(x, y, zoom_cx, center_y, r)) {
        return TrafficLightHover::Zoom;
    }
    if (y >= 0.0f && y <= titlebar_height && x >= (close_cx - r) && x <= (zoom_cx + r)) {
        return TrafficLightHover::Group;
    }
    return TrafficLightHover::None;
}

Win32WindowHost::Win32WindowHost() noexcept = default;

Win32WindowHost::~Win32WindowHost() {
    destroy();
}

Status Win32WindowHost::create(const Win32HostConfig& config) {
    if (hwnd_ != nullptr) {
        destroy();
    }
    config_ = config;
    input_.set_config(InputBridgeConfig{config.swap_ctrl_cmd});

    static ATOM cls = 0;
    if (cls == 0) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
        wc.lpfnWndProc = &Win32WindowHost::wnd_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
        wc.lpszClassName = kWindowClassName;
        cls = RegisterClassExW(&wc);
        if (cls == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
            return Status::Error(ErrorCode::InternalError, "RegisterClassExW failed");
        }
    }

    // WS_OVERLAPPEDWINDOW preserves Aero Snap, resize, DWM shadow, Taskbar, and Alt+Tab.
    const DWORD style = (config.chrome == WindowChromeStyle::MacBorderless)
                            ? (WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU)
                            : WS_OVERLAPPEDWINDOW;

    hwnd_ = CreateWindowExW(
        WS_EX_APPWINDOW,
        kWindowClassName,
        config.title.c_str(),
        style,
        config.x,
        config.y,
        config.width,
        config.height,
        nullptr,
        nullptr,
        GetModuleHandleW(nullptr),
        this);

    if (hwnd_ == nullptr) {
        return Status::Error(ErrorCode::InternalError, "CreateWindowExW failed");
    }

    apply_dwm_attributes();
    SetWindowPos(
        hwnd_, nullptr, 0, 0, 0, 0,
        SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);

    return Status::Ok();
}

void Win32WindowHost::destroy() noexcept {
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    hover_ = TrafficLightHover::None;
    tracking_mouse_leave_ = false;
}

void Win32WindowHost::show(int cmd_show) const noexcept {
    if (hwnd_ != nullptr) {
        ShowWindow(hwnd_, cmd_show);
        UpdateWindow(hwnd_);
    }
}

void Win32WindowHost::set_title(const std::wstring& title) const noexcept {
    if (hwnd_ != nullptr) {
        SetWindowTextW(hwnd_, title.c_str());
    }
}

void Win32WindowHost::set_chrome_style(WindowChromeStyle chrome) noexcept {
    config_.chrome = chrome;
    if (hwnd_ != nullptr) {
        apply_dwm_attributes();
        SetWindowPos(
            hwnd_, nullptr, 0, 0, 0, 0,
            SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

void Win32WindowHost::apply_dwm_attributes() const noexcept {
    if (hwnd_ == nullptr) {
        return;
    }
    if (config_.chrome != WindowChromeStyle::WinNative) {
        const DWORD corner_pref = kDwmwcpRound;
        DwmSetWindowAttribute(
            hwnd_, kDwmwaWindowCornerPreference, &corner_pref, sizeof(corner_pref));
        const MARGINS margins = {1, 1, 1, 1};
        DwmExtendFrameIntoClientArea(hwnd_, &margins);
    }
    const BOOL dark = (config_.appearance == WindowAppearance::AquaDark) ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, kDwmwaUseImmersiveDarkMode, &dark, sizeof(dark));
}

void Win32WindowHost::emit_event(const SLSEventRecord& ev) const {
    if (event_cb_) {
        event_cb_(ev);
    }
}

LRESULT CALLBACK Win32WindowHost::wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    Win32WindowHost* self = nullptr;
    if (msg == WM_NCCREATE) {
        const auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        self = static_cast<Win32WindowHost*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        if (self != nullptr) {
            self->hwnd_ = hwnd;
        }
    } else {
        self = reinterpret_cast<Win32WindowHost*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self != nullptr) {
        return self->handle_message(msg, wparam, lparam);
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

LRESULT Win32WindowHost::handle_nchittest(LPARAM lparam) const noexcept {
    if (config_.chrome == WindowChromeStyle::WinNative) {
        return DefWindowProcW(hwnd_, WM_NCHITTEST, 0, lparam);
    }

    POINT pt{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    ScreenToClient(hwnd_, &pt);

    RECT rc{};
    GetClientRect(hwnd_, &rc);

    const float x = static_cast<float>(pt.x);
    const float y = static_cast<float>(pt.y);
    const float w = static_cast<float>(rc.right - rc.left);
    const float h = static_cast<float>(rc.bottom - rc.top);
    const float b = config_.traffic_lights.resize_border;

    const bool on_left = x < b;
    const bool on_right = x >= (w - b);
    const bool on_top = y < b;
    const bool on_bottom = y >= (h - b);

    if (on_top && on_left) return HTTOPLEFT;
    if (on_top && on_right) return HTTOPRIGHT;
    if (on_bottom && on_left) return HTBOTTOMLEFT;
    if (on_bottom && on_right) return HTBOTTOMRIGHT;
    if (on_left) return HTLEFT;
    if (on_right) return HTRIGHT;
    if (on_top) return HTTOP;
    if (on_bottom) return HTBOTTOM;

    if (config_.chrome == WindowChromeStyle::MacAuthentic &&
        y >= 0.0f && y < config_.traffic_lights.titlebar_height) {
        const TrafficLightHover hit = config_.traffic_lights.hit_test(x, y);
        if (hit == TrafficLightHover::Close ||
            hit == TrafficLightHover::Minimize ||
            hit == TrafficLightHover::Zoom) {
            return HTCLIENT;
        }
        return HTCAPTION;
    }

    return HTCLIENT;
}

LRESULT Win32WindowHost::handle_message(UINT msg, WPARAM wparam, LPARAM lparam) {
    switch (msg) {
    case WM_NCCALCSIZE:
        if (config_.chrome != WindowChromeStyle::WinNative && wparam == TRUE) {
            return 0;
        }
        return DefWindowProcW(hwnd_, msg, wparam, lparam);

    case WM_NCHITTEST:
        return handle_nchittest(lparam);

    case WM_SETFOCUS: {
        SLSEventRecord ev;
        ev.kind = SLSEventKind::WindowFocusGained;
        ev.window_id = config_.window_id;
        emit_event(ev);
        return 0;
    }

    case WM_KILLFOCUS: {
        SLSEventRecord ev;
        ev.kind = SLSEventKind::WindowFocusLost;
        ev.window_id = config_.window_id;
        emit_event(ev);
        return 0;
    }

    case WM_MOUSEMOVE: {
        if (!tracking_mouse_leave_) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd_;
            if (TrackMouseEvent(&tme)) {
                tracking_mouse_leave_ = true;
            }
        }
        const float x = static_cast<float>(GET_X_LPARAM(lparam));
        const float y = static_cast<float>(GET_Y_LPARAM(lparam));
        hover_ = config_.traffic_lights.hit_test(x, y);
        if (auto ev = input_.translate_message(config_.window_id, msg, wparam, lparam)) {
            emit_event(*ev);
        }
        return 0;
    }

    case WM_MOUSELEAVE:
        tracking_mouse_leave_ = false;
        hover_ = TrafficLightHover::None;
        return 0;

    case WM_LBUTTONDOWN: {
        const float x = static_cast<float>(GET_X_LPARAM(lparam));
        const float y = static_cast<float>(GET_Y_LPARAM(lparam));
        if (config_.chrome == WindowChromeStyle::MacAuthentic) {
            const TrafficLightHover hit = config_.traffic_lights.hit_test(x, y);
            if (hit == TrafficLightHover::Close) {
                SLSEventRecord ev;
                ev.kind = SLSEventKind::WindowCloseRequested;
                ev.window_id = config_.window_id;
                emit_event(ev);
                return 0;
            }
            if (hit == TrafficLightHover::Minimize) {
                SLSEventRecord ev;
                ev.kind = SLSEventKind::WindowMinimizeRequested;
                ev.window_id = config_.window_id;
                emit_event(ev);
                ShowWindow(hwnd_, SW_MINIMIZE);
                return 0;
            }
            if (hit == TrafficLightHover::Zoom) {
                SLSEventRecord ev;
                ev.kind = SLSEventKind::WindowZoomRequested;
                ev.window_id = config_.window_id;
                emit_event(ev);
                ShowWindow(hwnd_, IsZoomed(hwnd_) ? SW_RESTORE : SW_MAXIMIZE);
                return 0;
            }
        }
        if (auto ev = input_.translate_message(config_.window_id, msg, wparam, lparam)) {
            emit_event(*ev);
        }
        return 0;
    }

    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_SYSKEYUP:
    case WM_CHAR:
        if (auto ev = input_.translate_message(config_.window_id, msg, wparam, lparam)) {
            emit_event(*ev);
        }
        return 0;

    case WM_CLOSE: {
        SLSEventRecord ev;
        ev.kind = SLSEventKind::WindowCloseRequested;
        ev.window_id = config_.window_id;
        emit_event(ev);
        DestroyWindow(hwnd_);
        return 0;
    }

    case WM_NCDESTROY:
        hwnd_ = nullptr;
        return DefWindowProcW(hwnd_, msg, wparam, lparam);

    default:
        return DefWindowProcW(hwnd_, msg, wparam, lparam);
    }
}

Status Win32WindowHost::capture_window_bmp(const std::filesystem::path& output_path) const {
    return capture_hwnd_bmp(hwnd_, output_path);
}

Status Win32WindowHost::capture_hwnd_bmp(HWND hwnd, const std::filesystem::path& output_path) {
    if (hwnd == nullptr || !IsWindow(hwnd)) {
        return Status::Error(ErrorCode::InvalidArgument, "Invalid HWND for capture");
    }

    RECT rc{};
    if (!GetWindowRect(hwnd, &rc)) {
        return Status::Error(ErrorCode::InternalError, "GetWindowRect failed");
    }
    const int width = rc.right - rc.left;
    const int height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) {
        return Status::Error(ErrorCode::InvalidArgument, "Window has zero dimensions");
    }

    HDC screen_dc = GetDC(nullptr);
    HDC mem_dc = CreateCompatibleDC(screen_dc);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = height; // Bottom-up BMP
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib == nullptr || bits == nullptr) {
        DeleteDC(mem_dc);
        ReleaseDC(nullptr, screen_dc);
        return Status::Error(ErrorCode::InternalError, "CreateDIBSection failed");
    }

    HGDIOBJ old_obj = SelectObject(mem_dc, dib);
    constexpr UINT kPwRenderFullContent = 0x00000002;
    if (!PrintWindow(hwnd, mem_dc, kPwRenderFullContent)) {
        BitBlt(mem_dc, 0, 0, width, height, screen_dc, rc.left, rc.top, SRCCOPY);
    }

    const std::uint32_t image_size = static_cast<std::uint32_t>(width) *
                                     static_cast<std::uint32_t>(height) * 4U;
    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42; // "BM"
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + image_size;

    std::ofstream out(output_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        SelectObject(mem_dc, old_obj);
        DeleteObject(dib);
        DeleteDC(mem_dc);
        ReleaseDC(nullptr, screen_dc);
        return Status::Error(ErrorCode::InternalError, "Failed to open BMP output path");
    }

    out.write(reinterpret_cast<const char*>(&bfh), sizeof(bfh));
    out.write(reinterpret_cast<const char*>(&bmi.bmiHeader), sizeof(bmi.bmiHeader));
    out.write(static_cast<const char*>(bits), static_cast<std::streamsize>(image_size));
    out.close();

    SelectObject(mem_dc, old_obj);
    DeleteObject(dib);
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, screen_dc);

    return Status::Ok();
}

bool Win32WindowHost::pump_messages() noexcept {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) {
            return false;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return true;
}

} // namespace winxnu::wm
