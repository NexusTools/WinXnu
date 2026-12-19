#include "app/manager_window.h"
#include "app/resource.h"

#include "audio/wasapi_host.h"
#include "installer/disc_detect.h"
#include "installer/root_config.h"
#include "installer/updater.h"
#include "kernel/net_bridge.h"
#include "shell_ext/dmg_assoc.h"
#include "usb/usb_passthrough.h"

#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shlobj.h>
#include <uxtheme.h>

#include <algorithm>
#include <fstream>
#include <sstream>

#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "uxtheme.lib")

namespace winxnu::app {

namespace {

constexpr wchar_t kWindowClassName[] = L"WinXnuFluentManagerWindow";

constexpr UINT kMsgWorkerProgress = WM_APP + 1;
constexpr UINT kMsgWorkerDone = WM_APP + 2;

constexpr int kSidebarWidthDip = 220;
constexpr int kWindowWidthDip = 920;
constexpr int kWindowHeightDip = 660;
constexpr int kContentLeftDip = kSidebarWidthDip + 28;
constexpr int kContentWidthDip = kWindowWidthDip - kContentLeftDip - 28; // 644 DIPs

enum ControlId : int {
    IDC_NAV_0 = 100,
    IDC_NAV_1 = 101,
    IDC_NAV_2 = 102,
    IDC_NAV_3 = 103,
    IDC_NAV_4 = 104,

    IDC_PAGE_TITLE = 110,
    IDC_PAGE_SUBTITLE = 111,

    // Tab 0
    IDC_T0_DISC_EDIT = 200,
    IDC_T0_DISC_BROWSE = 201,
    IDC_T0_APFS_EDIT = 202,
    IDC_T0_APFS_BROWSE = 203,
    IDC_T0_CHK_DMG = 204,
    IDC_T0_CHK_STARTMENU = 205,
    IDC_T0_BTN_INSTALL = 206,
    IDC_T0_BTN_REINSTALL = 207,
    IDC_T0_BTN_UPDATE = 208,

    // Tab 1
    IDC_T1_MOUNT_ROOT = 300,
    IDC_T1_CHK_VOLUMES = 301,
    IDC_T1_CHK_DEF_VIS = 302,
    IDC_T1_CHK_DEF_RO = 303,
    IDC_T1_CHK_ISOLATE = 304,
    IDC_T1_LISTVIEW = 305,
    IDC_T1_BTN_TOGGLE_VIS = 306,
    IDC_T1_BTN_TOGGLE_RO = 307,
    IDC_T1_BTN_REFRESH = 308,
    IDC_T1_BTN_RESET = 309,
    IDC_T1_BTN_SAVE = 310,

    // Tab 2
    IDC_T2_CHK_SWAP_CTRL = 400,
    IDC_T2_CHK_NATIVE_FRAME = 401,
    IDC_T2_CHK_DMG_OPEN = 402,
    IDC_T2_BTN_GPU_SW = 403,
    IDC_T2_BTN_GPU_VK = 408,
    IDC_T2_BTN_REG_DMG = 404,
    IDC_T2_BTN_UNREG_DMG = 405,
    IDC_T2_BTN_SYNC_MENU = 406,
    IDC_T2_BTN_SAVE = 407,

    // Tab 3 (Devices & USB)
    IDC_T3_BTN_TEST_NET = 500,
    IDC_T3_BTN_TEST_AUDIO = 501,
    IDC_T3_CHK_ALLOW_HID = 502,
    IDC_T3_USB_LISTVIEW = 503,
    IDC_T3_BTN_TOGGLE_USB = 504,
    IDC_T3_BTN_REFRESH_USB = 505,
    IDC_T3_BTN_DISABLE_ALL = 506,
    IDC_T3_BTN_SAVE_USB = 507,

    // Tab 4 (Kernel & Maintenance)
    IDC_T4_BTN_REBOOT = 600,
    IDC_T4_BTN_STOP = 601,
    IDC_T4_BTN_GO_REINSTALL = 602,
    IDC_T4_BTN_DIAG = 603,
    IDC_T4_LOG = 604,
};

struct WorkerProgressPayload {
    int percent = 0;
    std::string message;
};

struct WorkerDonePayload {
    bool ok = false;
    bool is_update = false;
    std::string message;
};

Gdiplus::Color to_gp_color(COLORREF c, BYTE alpha = 255) noexcept {
    return Gdiplus::Color(alpha, GetRValue(c), GetGValue(c), GetBValue(c));
}

void add_round_rect_path(Gdiplus::GraphicsPath& path, Gdiplus::REAL x, Gdiplus::REAL y,
                         Gdiplus::REAL w, Gdiplus::REAL h, Gdiplus::REAL r) {
    const Gdiplus::REAL d = r * 2.0f;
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

void fill_round_rect(Gdiplus::Graphics& g, Gdiplus::REAL x, Gdiplus::REAL y,
                     Gdiplus::REAL w, Gdiplus::REAL h, Gdiplus::REAL r,
                     const Gdiplus::Color& fill, const Gdiplus::Color* border = nullptr,
                     Gdiplus::REAL border_w = 1.0f) {
    Gdiplus::GraphicsPath path;
    add_round_rect_path(path, x, y, w, h, r);
    Gdiplus::SolidBrush br(fill);
    g.FillPath(&br, &path);
    if (border != nullptr && border_w > 0.0f) {
        Gdiplus::Pen pen(*border, border_w);
        g.DrawPath(&pen, &path);
    }
}

bool detect_system_dark_mode() noexcept {
    DWORD val = 1;
    DWORD size = sizeof(val);
    const LONG rc = RegGetValueW(
        HKEY_CURRENT_USER,
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
        L"AppsUseLightTheme",
        RRF_RT_REG_DWORD,
        nullptr,
        &val,
        &size);
    if (rc != ERROR_SUCCESS) {
        return false;
    }
    return val == 0;
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(const std::wstring& ws) {
    if (ws.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.data(), static_cast<int>(ws.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::wstring get_window_text(HWND h) {
    if (h == nullptr) {
        return {};
    }
    const int len = GetWindowTextLengthW(h);
    if (len <= 0) {
        return {};
    }
    std::wstring buf(static_cast<std::size_t>(len + 1), L'\0');
    GetWindowTextW(h, buf.data(), len + 1);
    buf.resize(static_cast<std::size_t>(len));
    return buf;
}

std::wstring format_gib_wide(std::uint64_t bytes) {
    const double gib = static_cast<double>(bytes) / (1024.0 * 1024.0 * 1024.0);
    std::wostringstream oss;
    oss.precision(1);
    oss << std::fixed << gib << L" GiB";
    return oss.str();
}

const wchar_t* page_title_for_tab(int tab) noexcept {
    switch (tab) {
        case 0: return L"Setup & Install";
        case 1: return L"Windows Drives";
        case 2: return L"General & Input";
        case 3: return L"Devices & USB";
        case 4: return L"Kernel & Maintenance";
        default: return L"WinXNU";
    }
}

const wchar_t* page_subtitle_for_tab(int tab) noexcept {
    switch (tab) {
        case 0: return L"Select a macOS installer source and target APFS container directory.";
        case 1: return L"Configure which Windows drives are exposed inside macOS and their access policies.";
        case 2: return L"Adjust keyboard mapping, window framing, graphics backend, and shell integration.";
        case 3: return L"Inspect host networking, WASAPI audio output, and USB device passthrough.";
        case 4: return L"Inspect live session state, reboot the kernel, and run diagnostics.";
        default: return L"";
    }
}

} // namespace

WinXnuManagerWindow::~WinXnuManagerWindow() {
    destroy();
}

int WinXnuManagerWindow::scale_dip(int dip) const noexcept {
    return MulDiv(dip, static_cast<int>(dpi_), 96);
}

void WinXnuManagerWindow::init_theme(ThemeMode mode) {
    bool use_dark = false;
    if (mode == ThemeMode::Dark) {
        use_dark = true;
    } else if (mode == ThemeMode::Light) {
        use_dark = false;
    } else {
        use_dark = detect_system_dark_mode();
    }

    if (use_dark) {
        palette_.canvas         = RGB(0x20, 0x20, 0x20);
        palette_.sidebar        = RGB(0x1C, 0x1C, 0x1C);
        palette_.card           = RGB(0x2B, 0x2B, 0x2B);
        palette_.card_border    = RGB(0x3A, 0x3A, 0x3A);
        palette_.text_primary   = RGB(0xF5, 0xF5, 0xF5);
        palette_.text_secondary = RGB(0xB4, 0xB4, 0xB4);
        palette_.accent         = RGB(0x60, 0xCD, 0xFF);
        palette_.accent_hover   = RGB(0x7A, 0xD6, 0xFF);
        palette_.accent_pressed = RGB(0x4C, 0xC2, 0xFF);
        palette_.text_on_accent = RGB(0x00, 0x00, 0x00);
        palette_.control_bg     = RGB(0x35, 0x35, 0x35);
        palette_.control_hover  = RGB(0x3E, 0x3E, 0x3E);
        palette_.control_pressed= RGB(0x2E, 0x2E, 0x2E);
        palette_.control_border = RGB(0x48, 0x48, 0x48);
        palette_.nav_hover      = RGB(0x2D, 0x2D, 0x2D);
        palette_.nav_active     = RGB(0x2E, 0x2E, 0x2E);
        palette_.input_bg       = RGB(0x24, 0x24, 0x24);
        palette_.track_bg       = RGB(0x40, 0x40, 0x40);
        palette_.status_ok      = RGB(0x6C, 0xCB, 0x5F);
        palette_.status_warn    = RGB(0xFC, 0xE1, 0x00);
        palette_.is_dark        = true;
    } else {
        palette_.canvas         = RGB(0xF3, 0xF3, 0xF3);
        palette_.sidebar        = RGB(0xEA, 0xEA, 0xEA);
        palette_.card           = RGB(0xFF, 0xFF, 0xFF);
        palette_.card_border    = RGB(0xE2, 0xE2, 0xE2);
        palette_.text_primary   = RGB(0x1A, 0x1A, 0x1A);
        palette_.text_secondary = RGB(0x5D, 0x5D, 0x5D);
        palette_.accent         = RGB(0x00, 0x67, 0xC0);
        palette_.accent_hover   = RGB(0x19, 0x75, 0xC5);
        palette_.accent_pressed = RGB(0x00, 0x5A, 0x9E);
        palette_.text_on_accent = RGB(0xFF, 0xFF, 0xFF);
        palette_.control_bg     = RGB(0xFB, 0xFB, 0xFB);
        palette_.control_hover  = RGB(0xF3, 0xF3, 0xF3);
        palette_.control_pressed= RGB(0xE8, 0xE8, 0xE8);
        palette_.control_border = RGB(0xD1, 0xD1, 0xD1);
        palette_.nav_hover      = RGB(0xE0, 0xE0, 0xE0);
        palette_.nav_active     = RGB(0xFF, 0xFF, 0xFF);
        palette_.input_bg       = RGB(0xFF, 0xFF, 0xFF);
        palette_.track_bg       = RGB(0xDD, 0xDD, 0xDD);
        palette_.status_ok      = RGB(0x0F, 0x7B, 0x0F);
        palette_.status_warn    = RGB(0x9D, 0x5D, 0x00);
        palette_.is_dark        = false;
    }
}

void WinXnuManagerWindow::apply_dwm_chrome() {
    if (hwnd_ == nullptr) {
        return;
    }
    const DWORD corner_pref = 2; // DWMWCP_ROUND
    DwmSetWindowAttribute(hwnd_, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &corner_pref, sizeof(corner_pref));

    const BOOL dark_attr = palette_.is_dark ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, 20 /* DWMWA_USE_IMMERSIVE_DARK_MODE */, &dark_attr, sizeof(dark_attr));

    const COLORREF caption = palette_.sidebar;
    DwmSetWindowAttribute(hwnd_, 35 /* DWMWA_CAPTION_COLOR */, &caption, sizeof(caption));
}

void WinXnuManagerWindow::create_fonts() {
    auto mk = [&](int pt, int weight, const wchar_t* face, DWORD pitch) {
        return CreateFontW(-MulDiv(pt, static_cast<int>(dpi_), 72), 0, 0, 0, weight,
                           FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, pitch, face);
    };
    font_ui_         = mk(9, FW_NORMAL, L"Segoe UI", DEFAULT_PITCH | FF_SWISS);
    font_ui_bold_    = mk(9, FW_SEMIBOLD, L"Segoe UI", DEFAULT_PITCH | FF_SWISS);
    font_page_title_ = mk(19, FW_SEMIBOLD, L"Segoe UI", DEFAULT_PITCH | FF_SWISS);
    font_brand_      = mk(15, FW_SEMIBOLD, L"Segoe UI", DEFAULT_PITCH | FF_SWISS);
    font_caption_    = mk(8, FW_NORMAL, L"Segoe UI", DEFAULT_PITCH | FF_SWISS);
    font_mono_       = mk(9, FW_NORMAL, L"Consolas", FIXED_PITCH | FF_MODERN);
}

void WinXnuManagerWindow::create_brushes() {
    destroy_brushes();
    brush_canvas_  = CreateSolidBrush(palette_.canvas);
    brush_sidebar_ = CreateSolidBrush(palette_.sidebar);
    brush_card_    = CreateSolidBrush(palette_.card);
    brush_input_   = CreateSolidBrush(palette_.input_bg);
}

void WinXnuManagerWindow::destroy_brushes() {
    if (brush_canvas_ != nullptr)  { DeleteObject(brush_canvas_);  brush_canvas_ = nullptr; }
    if (brush_sidebar_ != nullptr) { DeleteObject(brush_sidebar_); brush_sidebar_ = nullptr; }
    if (brush_card_ != nullptr)    { DeleteObject(brush_card_);    brush_card_ = nullptr; }
    if (brush_input_ != nullptr)   { DeleteObject(brush_input_);   brush_input_ = nullptr; }
}

HWND WinXnuManagerWindow::make_ctrl(int tab, DWORD ex_style, const wchar_t* cls, const wchar_t* text,
                                    DWORD style, int x_dip, int y_dip, int w_dip, int h_dip, int id, HFONT font) {
    DWORD final_style = style | WS_CHILD;
    if (std::wcscmp(cls, L"STATIC") == 0) {
        final_style |= SS_NOPREFIX;
    }
    HWND h = CreateWindowExW(
        ex_style, cls, text, final_style,
        scale_dip(x_dip), scale_dip(y_dip), scale_dip(w_dip), scale_dip(h_dip),
        hwnd_, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)),
        GetModuleHandleW(nullptr), nullptr);
    if (h != nullptr) {
        SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(font != nullptr ? font : font_ui_), TRUE);
        if (tab >= 0 && tab < 5) {
            tab_controls_[static_cast<std::size_t>(tab)].push_back(h);
        }
    }
    return h;
}

HWND WinXnuManagerWindow::make_button(int tab, const wchar_t* text, int x_dip, int y_dip, int w_dip, int h_dip, int id, bool primary) {
    primary_buttons_[id] = primary;
    return make_ctrl(tab, 0, L"BUTTON", text, BS_OWNERDRAW | WS_TABSTOP, x_dip, y_dip, w_dip, h_dip, id, primary ? font_ui_bold_ : font_ui_);
}

HWND WinXnuManagerWindow::make_toggle(int tab, const wchar_t* label, int x_dip, int y_dip, int w_dip, int h_dip, int id, bool initial_on) {
    toggle_states_[id] = initial_on;
    return make_ctrl(tab, 0, L"BUTTON", label, BS_OWNERDRAW | WS_TABSTOP, x_dip, y_dip, w_dip, h_dip, id, font_ui_);
}

Status WinXnuManagerWindow::create(const ManagerWindowOptions& opts) {
    opts_ = opts;
    init_theme(opts_.theme);

    if (gdiplus_token_ == 0) {
        Gdiplus::GdiplusStartupInput si;
        Gdiplus::GdiplusStartup(&gdiplus_token_, &si, nullptr);
    }

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    if (opts_.settings_path_override.has_value()) {
        settings_path_ = *opts_.settings_path_override;
    } else {
        auto sp = default_settings_path();
        if (!sp.ok()) {
            return sp.status();
        }
        settings_path_ = std::move(sp.value());
    }

    auto loaded = load_app_settings(settings_path_);
    if (loaded.ok()) {
        settings_ = std::move(loaded.value());
    }

    HINSTANCE hinst = GetModuleHandleW(nullptr);
    HICON icon_big = static_cast<HICON>(LoadImageW(
        hinst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), LR_DEFAULTCOLOR));
    HICON icon_sm = static_cast<HICON>(LoadImageW(
        hinst, MAKEINTRESOURCEW(IDI_APP_ICON), IMAGE_ICON,
        GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR));

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = &WinXnuManagerWindow::wnd_proc;
    wc.hInstance = hinst;
    wc.hIcon = icon_big;
    wc.hIconSm = icon_sm;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kWindowClassName;
    RegisterClassExW(&wc);

    const UINT sys_dpi = GetDpiForSystem();
    dpi_ = sys_dpi > 0 ? sys_dpi : 96;

    const int client_w = scale_dip(kWindowWidthDip);
    const int client_h = scale_dip(kWindowHeightDip);
    RECT rc{0, 0, client_w, client_h};
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpi_);

    create_brushes();

    hwnd_ = CreateWindowExW(
        0, kWindowClassName, L"WinXNU Manager",
        style, CW_USEDEFAULT, CW_USEDEFAULT,
        rc.right - rc.left, rc.bottom - rc.top,
        nullptr, nullptr, GetModuleHandleW(nullptr), this);
    if (hwnd_ == nullptr) {
        return Status::Error(ErrorCode::OsError, "CreateWindowExW failed", GetLastError());
    }
    if (icon_big != nullptr) {
        SendMessageW(hwnd_, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(icon_big));
    }
    if (icon_sm != nullptr) {
        SendMessageW(hwnd_, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(icon_sm));
    }

    const UINT win_dpi = GetDpiForWindow(hwnd_);
    if (win_dpi > 0) {
        dpi_ = win_dpi;
    }

    apply_dwm_chrome();
    create_fonts();
    create_controls();
    load_settings_to_ui();

    int initial_tab = opts_.initial_tab;
    if (initial_tab < 0 || initial_tab > 4) {
        initial_tab = is_installed(settings_) ? 1 : 0;
    }
    select_tab(initial_tab);

    if (opts_.show_window) {
        ShowWindow(hwnd_, SW_SHOW);
        UpdateWindow(hwnd_);
    }

    return Status::Ok();
}

void WinXnuManagerWindow::apply_listview_theme() {
    auto theme_lv = [&](HWND lv) {
        if (lv == nullptr) {
            return;
        }
        SetWindowTheme(lv, palette_.is_dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
        ListView_SetBkColor(lv, palette_.card);
        ListView_SetTextBkColor(lv, palette_.card);
        ListView_SetTextColor(lv, palette_.text_primary);
        HWND hdr = ListView_GetHeader(lv);
        if (hdr != nullptr) {
            SetWindowTheme(hdr, palette_.is_dark ? L"DarkMode_ItemsView" : L"ItemsView", nullptr);
            InvalidateRect(hdr, nullptr, TRUE);
        }
    };
    theme_lv(t1_listview_);
    theme_lv(t3_usb_listview_);
    if (t4_log_ != nullptr) {
        SetWindowTheme(t4_log_, palette_.is_dark ? L"DarkMode_Explorer" : L"Explorer", nullptr);
    }
}

namespace {

LRESULT CALLBACK listview_subclass_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp,
                                        UINT_PTR uIdSubclass, DWORD_PTR dwRefData) {
    (void)dwRefData;
    if (msg == WM_NCDESTROY) {
        RemoveWindowSubclass(hwnd, &listview_subclass_proc, uIdSubclass);
    } else if (msg == WM_NOTIFY) {
        auto* nm = reinterpret_cast<NMHDR*>(lp);
        if (nm != nullptr && nm->hwndFrom == ListView_GetHeader(hwnd) && nm->code == NM_CUSTOMDRAW) {
            return SendMessageW(GetParent(hwnd), WM_NOTIFY, wp, lp);
        }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

} // namespace

void WinXnuManagerWindow::create_controls() {
    // Left navigation rail items
    const wchar_t* nav_labels[5] = {
        L"Setup & Install",
        L"Windows Drives",
        L"General & Input",
        L"Devices & USB",
        L"Kernel & Maintenance"
    };
    for (int i = 0; i < 5; ++i) {
        nav_buttons_[static_cast<std::size_t>(i)] = make_ctrl(
            -1, 0, L"BUTTON", nav_labels[i],
            WS_VISIBLE | BS_OWNERDRAW,
            12, 96 + i * 46, kSidebarWidthDip - 24, 40,
            IDC_NAV_0 + i, font_ui_);
    }

    // Page header
    page_title_ = make_ctrl(-1, 0, L"STATIC", L"Setup & Install",
                            WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
                            kContentLeftDip, 24, kContentWidthDip, 34, IDC_PAGE_TITLE, font_page_title_);
    page_subtitle_ = make_ctrl(-1, 0, L"STATIC", L"",
                               WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
                               kContentLeftDip, 60, kContentWidthDip, 20, IDC_PAGE_SUBTITLE, font_ui_);

    const int cx = kContentLeftDip;       // 248
    const int cw = kContentWidthDip;      // 644
    const int pad = 20;

    // =========================================================================
    // Tab 0 — Setup & Install
    // =========================================================================
    // Card 1: Installer Source
    tab_cards_[0].push_back({cx, 98, cw, 114});
    make_ctrl(0, 0, L"STATIC", L"Installer Source", SS_LEFT, cx + pad, 114, cw - pad * 2, 20, 0, font_ui_bold_);
    tab_inputs_[0].push_back({cx + pad, 139, cw - pad * 2 - 112, 34});
    t0_disc_edit_ = make_ctrl(0, 0, L"EDIT", L"", ES_AUTOHSCROLL,
                              cx + pad + 10, 148, cw - pad * 2 - 132, 18, IDC_T0_DISC_EDIT);
    make_button(0, L"Browse...", cx + cw - pad - 100, 139, 100, 34, IDC_T0_DISC_BROWSE, false);
    t0_disc_format_ = make_ctrl(0, 0, L"STATIC", L"Detected format: none selected",
                                SS_LEFT, cx + pad, 182, cw - pad * 2, 18, 0, font_caption_);

    // Card 2: Target APFS Directory
    tab_cards_[0].push_back({cx, 226, cw, 114});
    make_ctrl(0, 0, L"STATIC", L"Target APFS Directory", SS_LEFT, cx + pad, 242, cw - pad * 2, 20, 0, font_ui_bold_);
    tab_inputs_[0].push_back({cx + pad, 267, cw - pad * 2 - 112, 34});
    t0_apfs_edit_ = make_ctrl(0, 0, L"EDIT", L"", ES_AUTOHSCROLL,
                              cx + pad + 10, 276, cw - pad * 2 - 132, 18, IDC_T0_APFS_EDIT);
    make_button(0, L"Browse...", cx + cw - pad - 100, 267, 100, 34, IDC_T0_APFS_BROWSE, false);
    t0_apfs_cap_ = make_ctrl(0, 0, L"STATIC", L"Free space: select a folder",
                             SS_LEFT, cx + pad, 310, cw - pad * 2, 18, 0, font_caption_);

    // Card 3: Integration Options
    tab_cards_[0].push_back({cx, 354, cw, 104});
    make_ctrl(0, 0, L"STATIC", L"Integration Options", SS_LEFT, cx + pad, 370, cw - pad * 2, 20, 0, font_ui_bold_);
    t0_chk_dmg_ = make_toggle(0, L"Register .dmg file association (mount & open in Finder)",
                              cx + pad, 396, cw - pad * 2, 24, IDC_T0_CHK_DMG, true);
    t0_chk_startmenu_ = make_toggle(0, L"Create Start Menu shortcuts (Finder, WinXNU Settings)",
                                    cx + pad, 424, cw - pad * 2, 24, IDC_T0_CHK_STARTMENU, true);

    // Card 4: Progress & Actions
    tab_cards_[0].push_back({cx, 472, cw, 146});
    make_ctrl(0, 0, L"STATIC", L"Installation Progress", SS_LEFT, cx + pad, 488, cw - pad * 2, 20, 0, font_ui_bold_);
    t0_status_ = make_ctrl(0, 0, L"STATIC", L"Ready to install macOS.",
                           SS_LEFT, cx + pad, 534, cw - pad * 2, 18, 0, font_caption_);
    t0_btn_install_ = make_button(0, L"Install macOS", cx + pad, 564, 152, 34, IDC_T0_BTN_INSTALL, true);
    t0_btn_reinstall_ = make_button(0, L"Reinstall macOS...", cx + pad + 164, 564, 156, 34, IDC_T0_BTN_REINSTALL, false);
    t0_btn_update_ = make_button(0, L"Apply Update...", cx + pad + 332, 564, 148, 34, IDC_T0_BTN_UPDATE, false);

    // =========================================================================
    // Tab 1 — Windows Drives
    // =========================================================================
    tab_cards_[1].push_back({cx, 98, cw, 142});
    make_ctrl(1, 0, L"STATIC", L"Mount Root & Default Policy", SS_LEFT, cx + pad, 114, cw - pad * 2, 20, 0, font_ui_bold_);
    make_ctrl(1, 0, L"STATIC", L"Mount root:", SS_LEFT | SS_CENTERIMAGE, cx + pad, 138, 84, 34, 0);
    tab_inputs_[1].push_back({cx + pad + 88, 138, 160, 34});
    t1_mount_root_ = make_ctrl(1, 0, L"EDIT", L"/Windows", ES_AUTOHSCROLL,
                               cx + pad + 98, 147, 140, 18, IDC_T1_MOUNT_ROOT);
    t1_chk_volumes_ = make_toggle(1, L"Expose under /Volumes", cx + pad + 266, 142, 320, 24, IDC_T1_CHK_VOLUMES, true);
    t1_chk_def_vis_ = make_toggle(1, L"New drives visible", cx + pad, 178, 280, 24, IDC_T1_CHK_DEF_VIS, true);
    t1_chk_def_ro_ = make_toggle(1, L"New drives read-only", cx + pad + 296, 178, 300, 24, IDC_T1_CHK_DEF_RO, false);
    t1_chk_isolate_ = make_toggle(1, L"Isolate ~/Library from host", cx + pad, 208, 360, 24, IDC_T1_CHK_ISOLATE, true);

    // Card 2: Drives List
    tab_cards_[1].push_back({cx, 254, cw, 304});
    t1_listview_ = make_ctrl(1, 0, WC_LISTVIEWW, L"",
                             LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                             cx + 12, 266, cw - 24, 280, IDC_T1_LISTVIEW);
    ListView_SetExtendedListViewStyle(t1_listview_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    SetWindowSubclass(t1_listview_, &listview_subclass_proc, 1, reinterpret_cast<DWORD_PTR>(this));
    apply_listview_theme();

    struct ColDef { const wchar_t* name; int width_dip; };
    const ColDef cols[] = {
        {L"Drive", 54},
        {L"Label", 118},
        {L"FS", 62},
        {L"Capacity / Free", 128},
        {L"Visible", 68},
        {L"Access", 78},
        {L"Mount Path", 110},
    };
    for (int i = 0; i < 7; ++i) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        col.pszText = const_cast<wchar_t*>(cols[i].name);
        col.cx = scale_dip(cols[i].width_dip);
        col.iSubItem = i;
        SendMessageW(t1_listview_, LVM_INSERTCOLUMNW, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&col));
    }

    make_button(1, L"Toggle Visible", cx, 574, 124, 34, IDC_T1_BTN_TOGGLE_VIS, false);
    make_button(1, L"Toggle Read-Only", cx + 134, 574, 134, 34, IDC_T1_BTN_TOGGLE_RO, false);
    make_button(1, L"Refresh", cx + 278, 574, 92, 34, IDC_T1_BTN_REFRESH, false);
    make_button(1, L"Reset Defaults", cx + 380, 574, 118, 34, IDC_T1_BTN_RESET, false);
    make_button(1, L"Save & Apply", cx + cw - 134, 574, 134, 34, IDC_T1_BTN_SAVE, true);

    // =========================================================================
    // Tab 2 — General & Input
    // =========================================================================
    tab_cards_[2].push_back({cx, 98, cw, 138});
    make_ctrl(2, 0, L"STATIC", L"Input & Windowing", SS_LEFT, cx + pad, 114, cw - pad * 2, 20, 0, font_ui_bold_);
    t2_chk_swap_ctrl_ = make_toggle(2, L"Swap Ctrl -> Command (\x2318) for macOS shortcuts",
                                    cx + pad, 142, cw - pad * 2, 24, IDC_T2_CHK_SWAP_CTRL, true);
    t2_chk_native_frame_ = make_toggle(2, L"Use native Windows window frames (--native-frame)",
                                       cx + pad, 172, cw - pad * 2, 24, IDC_T2_CHK_NATIVE_FRAME, false);
    t2_chk_dmg_open_ = make_toggle(2, L"Mount & open .dmg images automatically on double-click",
                                   cx + pad, 202, cw - pad * 2, 24, IDC_T2_CHK_DMG_OPEN, true);

    tab_cards_[2].push_back({cx, 250, cw, 126});
    make_ctrl(2, 0, L"STATIC", L"Graphics & Hardware Identity", SS_LEFT, cx + pad, 266, cw - pad * 2, 20, 0, font_ui_bold_);
    make_ctrl(2, 0, L"STATIC", L"GPU Backend:", SS_LEFT | SS_CENTERIMAGE, cx + pad, 294, 110, 34, 0);
    t2_btn_gpu_sw_ = make_button(2, L"Software + DirectComposition", cx + pad + 118, 294, 232, 34, IDC_T2_BTN_GPU_SW, true);
    t2_btn_gpu_vk_ = make_button(2, L"Hardware Metal \x2192 Vulkan", cx + pad + 358, 294, 224, 34, IDC_T2_BTN_GPU_VK, false);

    make_ctrl(2, 0, L"STATIC", L"Hardware Model:", SS_LEFT, cx + pad, 342, 110, 20, 0);
    t2_hw_info_ = make_ctrl(2, 0, L"STATIC", L"Mac18,5 \x2014 M6 Mac mini (A3534, Apple M6)",
                            SS_LEFT, cx + pad + 118, 342, cw - pad * 2 - 120, 20, 0, font_ui_bold_);

    tab_cards_[2].push_back({cx, 390, cw, 118});
    make_ctrl(2, 0, L"STATIC", L"Shell Integration", SS_LEFT, cx + pad, 406, cw - pad * 2, 20, 0, font_ui_bold_);
    const int s3_gap = 12;
    const int s3_w = (cw - pad * 2 - s3_gap * 2) / 3;
    make_button(2, L"Register .dmg Handler", cx + pad, 434, s3_w, 34, IDC_T2_BTN_REG_DMG, false);
    make_button(2, L"Unregister .dmg", cx + pad + s3_w + s3_gap, 434, s3_w, 34, IDC_T2_BTN_UNREG_DMG, false);
    make_button(2, L"Sync Start Menu", cx + pad + (s3_w + s3_gap) * 2, 434, s3_w, 34, IDC_T2_BTN_SYNC_MENU, false);
    t2_status_ = make_ctrl(2, 0, L"STATIC", L"", SS_LEFT | SS_CENTERIMAGE, cx, 574, cw - 166, 34, 0, font_caption_);

    make_button(2, L"Save Settings", cx + cw - 150, 574, 150, 34, IDC_T2_BTN_SAVE, true);

    apply_listview_theme();

    // =========================================================================
    // Tab 3 — Devices & USB
    // =========================================================================
    tab_cards_[3].push_back({cx, 98, cw, 128});
    make_ctrl(3, 0, L"STATIC", L"Networking & Audio", SS_LEFT | SS_NOPREFIX, cx + pad, 112, cw - pad * 2, 20, 0, font_ui_bold_);
    t3_net_status_ = make_ctrl(3, 0, L"STATIC", L"Network: querying...", SS_LEFT | SS_NOPREFIX, cx + pad, 138, cw - pad * 2, 18, 0);
    t3_audio_status_ = make_ctrl(3, 0, L"STATIC", L"Audio: querying...", SS_LEFT | SS_NOPREFIX, cx + pad, 160, cw - pad * 2, 18, 0);
    make_button(3, L"Test Network", cx + pad, 184, 128, 30, IDC_T3_BTN_TEST_NET, false);
    make_button(3, L"Test Audio Chime", cx + pad + 138, 184, 144, 30, IDC_T3_BTN_TEST_AUDIO, false);
    t3_hw_test_result_ = make_ctrl(3, 0, L"STATIC", L"", SS_LEFT | SS_NOPREFIX, cx + pad + 292, 190, cw - pad * 2 - 292, 18, 0, font_caption_);

    tab_cards_[3].push_back({cx, 240, cw, 318});
    make_ctrl(3, 0, L"STATIC", L"USB Host Devices", SS_LEFT | SS_NOPREFIX, cx + pad, 254, 230, 20, 0, font_ui_bold_);
    t3_chk_allow_hid_ = make_toggle(3, L"Allow HID passthrough (keyboards/mice)", cx + pad + 250, 252, 354, 24, IDC_T3_CHK_ALLOW_HID, false);

    t3_usb_listview_ = make_ctrl(3, 0, WC_LISTVIEWW, L"",
                                 LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                                 cx + 12, 282, cw - 24, 264, IDC_T3_USB_LISTVIEW);
    ListView_SetExtendedListViewStyle(t3_usb_listview_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    SetWindowSubclass(t3_usb_listview_, &listview_subclass_proc, 2, reinterpret_cast<DWORD_PTR>(this));

    const ColDef usb_cols[] = {
        {L"VID:PID", 86},
        {L"Device", 184},
        {L"Manufacturer", 126},
        {L"Driver", 104},
        {L"Passthrough", 106},
    };
    for (int i = 0; i < 5; ++i) {
        LVCOLUMNW col{};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        col.pszText = const_cast<wchar_t*>(usb_cols[i].name);
        col.cx = scale_dip(usb_cols[i].width_dip);
        col.iSubItem = i;
        SendMessageW(t3_usb_listview_, LVM_INSERTCOLUMNW, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&col));
    }

    make_button(3, L"Toggle Passthrough", cx, 574, 162, 34, IDC_T3_BTN_TOGGLE_USB, false);
    make_button(3, L"Refresh USB", cx + 172, 574, 116, 34, IDC_T3_BTN_REFRESH_USB, false);
    make_button(3, L"Disable All", cx + 298, 574, 112, 34, IDC_T3_BTN_DISABLE_ALL, false);
    make_button(3, L"Save & Apply", cx + cw - 134, 574, 134, 34, IDC_T3_BTN_SAVE_USB, true);

    // =========================================================================
    // Tab 4 — Kernel & Maintenance
    // =========================================================================
    tab_cards_[4].push_back({cx, 98, cw, 82});
    make_ctrl(4, 0, L"STATIC", L"Live Status", SS_LEFT, cx + pad, 112, cw - pad * 2, 18, 0, font_ui_bold_);
    t4_summary_ = make_ctrl(4, 0, L"STATIC", L"", SS_LEFT, cx + pad, 134, cw - pad * 2, 36, 0);

    const int b4_gap = 12;
    const int b4_w = (cw - b4_gap * 3) / 4;
    make_button(4, L"Reboot Kernel", cx, 196, b4_w, 34, IDC_T4_BTN_REBOOT, true);
    make_button(4, L"Stop Session", cx + b4_w + b4_gap, 196, b4_w, 34, IDC_T4_BTN_STOP, false);
    make_button(4, L"Go to Reinstall...", cx + (b4_w + b4_gap) * 2, 196, b4_w, 34, IDC_T4_BTN_GO_REINSTALL, false);
    make_button(4, L"Run Diagnostics", cx + cw - b4_w, 196, b4_w, 34, IDC_T4_BTN_DIAG, false);

    tab_cards_[4].push_back({cx, 246, cw, 372});
    t4_log_ = make_ctrl(4, 0, L"EDIT", L"",
                        ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL,
                        cx + 12, 258, cw - 24, 348, IDC_T4_LOG, font_mono_);
    apply_listview_theme();
    append_log(build_diagnostics_report(settings_));
}

void WinXnuManagerWindow::select_tab(int tab_index) {
    if (tab_index < 0 || tab_index > 4) {
        return;
    }
    active_tab_ = tab_index;
    SetWindowTextW(page_title_, page_title_for_tab(tab_index));
    SetWindowTextW(page_subtitle_, page_subtitle_for_tab(tab_index));

    for (int t = 0; t < 5; ++t) {
        const int cmd = (t == tab_index) ? SW_SHOW : SW_HIDE;
        for (HWND h : tab_controls_[static_cast<std::size_t>(t)]) {
            ShowWindow(h, cmd);
        }
        if (nav_buttons_[static_cast<std::size_t>(t)] != nullptr) {
            InvalidateRect(nav_buttons_[static_cast<std::size_t>(t)], nullptr, TRUE);
        }
    }
    if (tab_index == 1) {
        on_refresh_drives();
    } else if (tab_index == 3) {
        on_refresh_devices();
    } else if (tab_index == 4) {
        update_kernel_status_summary();
    }
    InvalidateRect(hwnd_, nullptr, TRUE);
}

bool WinXnuManagerWindow::check_active_tab_layout_no_overlaps(std::string* out_diag) const {
    if (hwnd_ == nullptr) {
        if (out_diag != nullptr) {
            *out_diag = "window not created";
        }
        return false;
    }

    RECT client{};
    GetClientRect(hwnd_, &client);

    struct Item {
        RECT rc;
        std::wstring cls;
        std::wstring text;
    };
    std::vector<Item> items;

    for (HWND h : tab_controls_[static_cast<std::size_t>(active_tab_)]) {
        if (!IsWindowVisible(h)) {
            continue;
        }
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        RECT rc{};
        GetWindowRect(h, &rc);
        MapWindowPoints(HWND_DESKTOP, hwnd_, reinterpret_cast<LPPOINT>(&rc), 2);
        items.push_back(Item{rc, cls, get_window_text(h)});
    }

    std::ostringstream diag;
    bool ok = true;

    for (const auto& a : items) {
        const int w = a.rc.right - a.rc.left;
        const int h = a.rc.bottom - a.rc.top;
        if (w <= 0 || h <= 0) {
            ok = false;
            diag << "zero/negative size for control " << wide_to_utf8(a.cls) << " '" << wide_to_utf8(a.text) << "'\n";
        }
        if (a.rc.left < client.left || a.rc.top < client.top || a.rc.right > client.right || a.rc.bottom > client.bottom) {
            ok = false;
            diag << "out of bounds for control " << wide_to_utf8(a.cls) << " '" << wide_to_utf8(a.text) << "'\n";
        }
    }

    for (std::size_t i = 0; i < items.size(); ++i) {
        for (std::size_t j = i + 1; j < items.size(); ++j) {
            RECT inter{};
            if (IntersectRect(&inter, &items[i].rc, &items[j].rc)) {
                const int iw = inter.right - inter.left;
                const int ih = inter.bottom - inter.top;
                if (iw > 0 && ih > 0) {
                    ok = false;
                    diag << "overlap (" << iw << "x" << ih << ") between ["
                         << wide_to_utf8(items[i].cls) << " '" << wide_to_utf8(items[i].text) << "'] and ["
                         << wide_to_utf8(items[j].cls) << " '" << wide_to_utf8(items[j].text) << "']\n";
                }
            }
        }
    }

    if (out_diag != nullptr) {
        *out_diag = diag.str();
    }
    return ok;
}

Status WinXnuManagerWindow::capture_screenshot_bmp(const std::filesystem::path& bmp_path) const {
    if (hwnd_ == nullptr) {
        return Status::Error(ErrorCode::InvalidArgument, "Window not created");
    }

    RECT rc{};
    GetWindowRect(hwnd_, &rc);
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) {
        return Status::Error(ErrorCode::InternalError, "Invalid window dimensions");
    }

    HDC screen_dc = GetDC(nullptr);
    HDC mem_dc = CreateCompatibleDC(screen_dc);

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP dib = CreateDIBSection(mem_dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (dib == nullptr || bits == nullptr) {
        DeleteDC(mem_dc);
        ReleaseDC(nullptr, screen_dc);
        return Status::Error(ErrorCode::OutOfMemory, "CreateDIBSection failed");
    }

    HGDIOBJ old_bmp = SelectObject(mem_dc, dib);
    const BOOL printed = PrintWindow(hwnd_, mem_dc, PW_RENDERFULLCONTENT);
    if (!printed) {
        PrintWindow(hwnd_, mem_dc, 0);
    }

    const std::uint32_t image_size = static_cast<std::uint32_t>(w) * static_cast<std::uint32_t>(h) * 4u;
    BITMAPFILEHEADER bfh{};
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + image_size;

    std::error_code ec;
    if (bmp_path.has_parent_path()) {
        std::filesystem::create_directories(bmp_path.parent_path(), ec);
    }
    std::ofstream out(bmp_path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        SelectObject(mem_dc, old_bmp);
        DeleteObject(dib);
        DeleteDC(mem_dc);
        ReleaseDC(nullptr, screen_dc);
        return Status::Error(ErrorCode::IoError, "Failed to open BMP output: " + bmp_path.string());
    }

    out.write(reinterpret_cast<const char*>(&bfh), sizeof(bfh));
    out.write(reinterpret_cast<const char*>(&bmi.bmiHeader), sizeof(bmi.bmiHeader));
    out.write(static_cast<const char*>(bits), static_cast<std::streamsize>(image_size));
    out.close();

    SelectObject(mem_dc, old_bmp);
    DeleteObject(dib);
    DeleteDC(mem_dc);
    ReleaseDC(nullptr, screen_dc);

    return Status::Ok();
}

int WinXnuManagerWindow::run_message_loop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

void WinXnuManagerWindow::join_worker() {
    if (worker_.joinable()) {
        worker_.join();
    }
}

void WinXnuManagerWindow::destroy() {
    join_worker();
    if (hwnd_ != nullptr) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
    if (font_ui_ != nullptr)         { DeleteObject(font_ui_);         font_ui_ = nullptr; }
    if (font_ui_bold_ != nullptr)    { DeleteObject(font_ui_bold_);    font_ui_bold_ = nullptr; }
    if (font_page_title_ != nullptr) { DeleteObject(font_page_title_); font_page_title_ = nullptr; }
    if (font_brand_ != nullptr)      { DeleteObject(font_brand_);      font_brand_ = nullptr; }
    if (font_caption_ != nullptr)    { DeleteObject(font_caption_);    font_caption_ = nullptr; }
    if (font_mono_ != nullptr)       { DeleteObject(font_mono_);       font_mono_ = nullptr; }
    destroy_brushes();
    if (gdiplus_token_ != 0) {
        Gdiplus::GdiplusShutdown(gdiplus_token_);
        gdiplus_token_ = 0;
    }
}

void WinXnuManagerWindow::paint_window(HDC hdc) {
    RECT client{};
    GetClientRect(hwnd_, &client);
    const int cw = client.right - client.left;
    const int ch = client.bottom - client.top;

    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);

    // Canvas background
    Gdiplus::SolidBrush canvas_br(to_gp_color(palette_.canvas));
    g.FillRectangle(&canvas_br, 0, 0, cw, ch);

    // Left sidebar
    const int sb_w = scale_dip(kSidebarWidthDip);
    Gdiplus::SolidBrush sb_br(to_gp_color(palette_.sidebar));
    g.FillRectangle(&sb_br, 0, 0, sb_w, ch);

    // Subtle sidebar divider
    Gdiplus::Pen div_pen(to_gp_color(palette_.card_border), 1.0f);
    g.DrawLine(&div_pen, sb_w, 0, sb_w, ch);

    // Brand emblem (floating 4-color Windows X-of-squares mosaic matching assets/icon.svg)
    const Gdiplus::REAL ex = static_cast<Gdiplus::REAL>(scale_dip(18));
    const Gdiplus::REAL ey = static_cast<Gdiplus::REAL>(scale_dip(22));
    const Gdiplus::REAL es = static_cast<Gdiplus::REAL>(scale_dip(38));
    {
        // 5x5 mosaic of 9 floating rounded tiles forming an X
        const Gdiplus::REAL gap_m = es * 0.05f;
        const Gdiplus::REAL tile_s = (es - gap_m * 4.0f) / 5.0f;
        const Gdiplus::REAL tile_r = tile_s * 0.25f;

        auto draw_tile = [&](int col, int row, const Gdiplus::Color& col_fill) {
            const Gdiplus::REAL tx = ex + static_cast<Gdiplus::REAL>(col) * (tile_s + gap_m);
            const Gdiplus::REAL ty = ey + static_cast<Gdiplus::REAL>(row) * (tile_s + gap_m);
            fill_round_rect(g, tx, ty, tile_s, tile_s, tile_r, col_fill);
        };

        const Gdiplus::Color c_red(255, 0xF2, 0x50, 0x22);
        const Gdiplus::Color c_green(255, 0x7F, 0xBA, 0x00);
        const Gdiplus::Color c_center(255, 0x64, 0x74, 0x8B);
        const Gdiplus::Color c_blue(255, 0x00, 0xA4, 0xEF);
        const Gdiplus::Color c_yellow(255, 0xFF, 0xB9, 0x00);

        // Top-left arm
        draw_tile(0, 0, c_red);
        draw_tile(1, 1, c_red);
        // Top-right arm
        draw_tile(4, 0, c_green);
        draw_tile(3, 1, c_green);
        // Center hub
        draw_tile(2, 2, c_center);
        // Bottom-left arm
        draw_tile(1, 3, c_blue);
        draw_tile(0, 4, c_blue);
        // Bottom-right arm
        draw_tile(3, 3, c_yellow);
        draw_tile(4, 4, c_yellow);
    }

    // Brand title + subtitle
    SetBkMode(hdc, TRANSPARENT);
    HGDIOBJ old_font = SelectObject(hdc, font_brand_);
    SetTextColor(hdc, palette_.text_primary);
    RECT brand_rc{scale_dip(66), scale_dip(21), sb_w - scale_dip(12), scale_dip(44)};
    DrawTextW(hdc, L"WinXNU", -1, &brand_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    SelectObject(hdc, font_caption_);
    SetTextColor(hdc, palette_.text_secondary);
    RECT sub_rc{scale_dip(66), scale_dip(43), sb_w - scale_dip(12), scale_dip(60)};
    DrawTextW(hdc, L"M6 Mac mini \x00B7 macOS", -1, &sub_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, old_font);

    // Bottom status badge
    const bool installed = is_installed(settings_);
    const Gdiplus::REAL bx = static_cast<Gdiplus::REAL>(scale_dip(16));
    const Gdiplus::REAL by = static_cast<Gdiplus::REAL>(kWindowHeightDip - 52);
    const Gdiplus::REAL by_px = static_cast<Gdiplus::REAL>(scale_dip(static_cast<int>(by)));
    const Gdiplus::REAL bw = static_cast<Gdiplus::REAL>(scale_dip(kSidebarWidthDip - 32));
    const Gdiplus::REAL bh = static_cast<Gdiplus::REAL>(scale_dip(32));
    const Gdiplus::Color badge_border = to_gp_color(palette_.card_border);
    fill_round_rect(g, bx, by_px, bw, bh, static_cast<Gdiplus::REAL>(scale_dip(6)),
                    to_gp_color(palette_.card), &badge_border, 1.0f);
    Gdiplus::SolidBrush dot_br(to_gp_color(installed ? palette_.status_ok : palette_.status_warn));
    const Gdiplus::REAL ds = static_cast<Gdiplus::REAL>(scale_dip(8));
    g.FillEllipse(&dot_br, bx + static_cast<Gdiplus::REAL>(scale_dip(12)),
                  by_px + (bh - ds) * 0.5f, ds, ds);

    SelectObject(hdc, font_caption_);
    SetTextColor(hdc, palette_.text_primary);
    RECT badge_rc{scale_dip(40), static_cast<int>(by_px), sb_w - scale_dip(22), static_cast<int>(by_px + bh)};
    DrawTextW(hdc, installed ? L"macOS Installed" : L"Setup Required", -1, &badge_rc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, old_font);

    // Active tab rounded cards
    const Gdiplus::Color card_fill = to_gp_color(palette_.card);
    const Gdiplus::Color card_border = to_gp_color(palette_.card_border);
    const Gdiplus::REAL card_r = static_cast<Gdiplus::REAL>(scale_dip(8));
    for (const auto& c : tab_cards_[static_cast<std::size_t>(active_tab_)]) {
        fill_round_rect(g,
                        static_cast<Gdiplus::REAL>(scale_dip(c.x_dip)),
                        static_cast<Gdiplus::REAL>(scale_dip(c.y_dip)),
                        static_cast<Gdiplus::REAL>(scale_dip(c.w_dip)),
                        static_cast<Gdiplus::REAL>(scale_dip(c.h_dip)),
                        card_r, card_fill, &card_border, 1.0f);
    }

    // Rounded input boxes
    const Gdiplus::Color in_fill = to_gp_color(palette_.input_bg);
    const Gdiplus::Color in_border = to_gp_color(palette_.control_border);
    const Gdiplus::REAL in_r = static_cast<Gdiplus::REAL>(scale_dip(6));
    for (const auto& inp : tab_inputs_[static_cast<std::size_t>(active_tab_)]) {
        fill_round_rect(g,
                        static_cast<Gdiplus::REAL>(scale_dip(inp.x_dip)),
                        static_cast<Gdiplus::REAL>(scale_dip(inp.y_dip)),
                        static_cast<Gdiplus::REAL>(scale_dip(inp.w_dip)),
                        static_cast<Gdiplus::REAL>(scale_dip(inp.h_dip)),
                        in_r, in_fill, &in_border, 1.0f);
    }

    if (active_tab_ == 0) {
        draw_progress_bar(hdc);
    }
}

void WinXnuManagerWindow::draw_progress_bar(HDC hdc) {
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    const int x = scale_dip(kContentLeftDip + 20);
    const int y = scale_dip(516);
    const int w = scale_dip(kContentWidthDip - 40);
    const int h = scale_dip(8);
    const Gdiplus::REAL r = static_cast<Gdiplus::REAL>(h) * 0.5f;

    fill_round_rect(g, static_cast<Gdiplus::REAL>(x), static_cast<Gdiplus::REAL>(y),
                    static_cast<Gdiplus::REAL>(w), static_cast<Gdiplus::REAL>(h),
                    r, to_gp_color(palette_.track_bg));

    const int pct = std::clamp(progress_percent_, 0, 100);
    if (pct > 0) {
        const int fw = std::max(h, (w * pct) / 100);
        fill_round_rect(g, static_cast<Gdiplus::REAL>(x), static_cast<Gdiplus::REAL>(y),
                        static_cast<Gdiplus::REAL>(fw), static_cast<Gdiplus::REAL>(h),
                        r, to_gp_color(palette_.accent));
    }
}

void WinXnuManagerWindow::draw_owner_item(const DRAWITEMSTRUCT* dis) {
    if (dis == nullptr || dis->hDC == nullptr) {
        return;
    }
    const int id = static_cast<int>(dis->CtlID);
    if (id >= IDC_NAV_0 && id <= IDC_NAV_4) {
        draw_nav_item(dis->hDC, id - IDC_NAV_0, dis->rcItem);
        return;
    }
    auto tog_it = toggle_states_.find(id);
    if (tog_it != toggle_states_.end()) {
        draw_fluent_toggle(dis->hDC, dis, tog_it->second);
        return;
    }
    auto btn_it = primary_buttons_.find(id);
    if (btn_it != primary_buttons_.end()) {
        draw_fluent_button(dis->hDC, dis, btn_it->second);
        return;
    }
}

void WinXnuManagerWindow::draw_nav_item(HDC hdc, int index, const RECT& rc) {
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    const bool active = (index == active_tab_);
    const bool hovered = (index == hovered_nav_);

    FillRect(hdc, &rc, brush_sidebar_);

    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    if (active || hovered) {
        const Gdiplus::Color bg = to_gp_color(active ? palette_.nav_active : palette_.nav_hover);
        fill_round_rect(g, 0.0f, 0.0f, static_cast<Gdiplus::REAL>(w), static_cast<Gdiplus::REAL>(h),
                        static_cast<Gdiplus::REAL>(scale_dip(6)), bg);
    }

    if (active) {
        const Gdiplus::REAL pill_w = static_cast<Gdiplus::REAL>(scale_dip(3));
        const Gdiplus::REAL pill_h = static_cast<Gdiplus::REAL>(scale_dip(18));
        const Gdiplus::REAL pill_y = (static_cast<Gdiplus::REAL>(h) - pill_h) * 0.5f;
        fill_round_rect(g, 0.0f, pill_y, pill_w, pill_h, pill_w * 0.5f, to_gp_color(palette_.accent));
    }

    // Minimal geometric vector icon
    const Gdiplus::REAL ix = static_cast<Gdiplus::REAL>(scale_dip(14));
    const Gdiplus::REAL iy = static_cast<Gdiplus::REAL>(h) * 0.5f - static_cast<Gdiplus::REAL>(scale_dip(6));
    const Gdiplus::REAL is = static_cast<Gdiplus::REAL>(scale_dip(12));
    const Gdiplus::Color ic = to_gp_color(active ? palette_.accent : palette_.text_secondary);
    Gdiplus::Pen ipen(ic, 1.5f);

    if (index == 0) {
        // Download/install tray icon
        g.DrawLine(&ipen, ix + is * 0.5f, iy, ix + is * 0.5f, iy + is * 0.72f);
        g.DrawLine(&ipen, ix + is * 0.22f, iy + is * 0.45f, ix + is * 0.5f, iy + is * 0.75f);
        g.DrawLine(&ipen, ix + is * 0.78f, iy + is * 0.45f, ix + is * 0.5f, iy + is * 0.75f);
        g.DrawLine(&ipen, ix, iy + is, ix + is, iy + is);
    } else if (index == 1) {
        // Drive icon
        g.DrawRectangle(&ipen, ix, iy + is * 0.2f, is, is * 0.65f);
        g.DrawLine(&ipen, ix + is * 0.2f, iy + is * 0.58f, ix + is * 0.8f, iy + is * 0.58f);
    } else if (index == 2) {
        // Sliders icon
        g.DrawLine(&ipen, ix, iy + is * 0.25f, ix + is, iy + is * 0.25f);
        g.DrawLine(&ipen, ix, iy + is * 0.75f, ix + is, iy + is * 0.75f);
        Gdiplus::SolidBrush ibr(ic);
        g.FillEllipse(&ibr, ix + is * 0.22f, iy + is * 0.1f, is * 0.3f, is * 0.3f);
        g.FillEllipse(&ibr, ix + is * 0.55f, iy + is * 0.6f, is * 0.3f, is * 0.3f);
    } else {
        // Pulse/diagnostics icon
        g.DrawLine(&ipen, ix, iy + is * 0.55f, ix + is * 0.28f, iy + is * 0.55f);
        g.DrawLine(&ipen, ix + is * 0.28f, iy + is * 0.55f, ix + is * 0.45f, iy + is * 0.12f);
        g.DrawLine(&ipen, ix + is * 0.45f, iy + is * 0.12f, ix + is * 0.65f, iy + is * 0.9f);
        g.DrawLine(&ipen, ix + is * 0.65f, iy + is * 0.9f, ix + is * 0.8f, iy + is * 0.55f);
        g.DrawLine(&ipen, ix + is * 0.8f, iy + is * 0.55f, ix + is, iy + is * 0.55f);
    }

    const std::wstring text = get_window_text(nav_buttons_[static_cast<std::size_t>(index)]);
    SetBkMode(hdc, TRANSPARENT);
    HGDIOBJ old_font = SelectObject(hdc, active ? font_ui_bold_ : font_ui_);
    SetTextColor(hdc, active ? palette_.text_primary : palette_.text_secondary);
    RECT trc{scale_dip(38), 0, w - scale_dip(8), h};
    DrawTextW(hdc, text.c_str(), -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, old_font);
}

void WinXnuManagerWindow::draw_fluent_button(HDC hdc, const DRAWITEMSTRUCT* dis, bool primary) {
    const int w = dis->rcItem.right - dis->rcItem.left;
    const int h = dis->rcItem.bottom - dis->rcItem.top;
    const bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    const bool disabled = (dis->itemState & ODS_DISABLED) != 0;

    RECT wrc{};
    GetWindowRect(dis->hwndItem, &wrc);
    MapWindowPoints(HWND_DESKTOP, hwnd_, reinterpret_cast<LPPOINT>(&wrc), 2);
    bool in_card = false;
    for (const auto& c : tab_cards_[static_cast<std::size_t>(active_tab_)]) {
        if (wrc.left >= scale_dip(c.x_dip) && wrc.top >= scale_dip(c.y_dip) &&
            wrc.right <= scale_dip(c.x_dip + c.w_dip) && wrc.bottom <= scale_dip(c.y_dip + c.h_dip)) {
            in_card = true;
            break;
        }
    }
    FillRect(hdc, &dis->rcItem, in_card ? brush_card_ : brush_canvas_);

    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    COLORREF fill_col = primary ? (pressed ? palette_.accent_pressed : palette_.accent)
                                : (pressed ? palette_.control_pressed : palette_.control_bg);
    COLORREF text_col = primary ? palette_.text_on_accent : palette_.text_primary;
    if (disabled) {
        fill_col = palette_.track_bg;
        text_col = palette_.text_secondary;
    }

    const Gdiplus::Color border_col = to_gp_color(palette_.control_border);
    fill_round_rect(g, 0.5f, 0.5f, static_cast<Gdiplus::REAL>(w) - 1.0f, static_cast<Gdiplus::REAL>(h) - 1.0f,
                    static_cast<Gdiplus::REAL>(scale_dip(6)),
                    to_gp_color(fill_col),
                    primary ? nullptr : &border_col,
                    1.0f);

    const std::wstring text = get_window_text(dis->hwndItem);
    SetBkMode(hdc, TRANSPARENT);
    HGDIOBJ old_font = SelectObject(hdc, primary ? font_ui_bold_ : font_ui_);
    SetTextColor(hdc, text_col);
    RECT trc{0, 0, w, h};
    DrawTextW(hdc, text.c_str(), -1, &trc, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    SelectObject(hdc, old_font);
}

void WinXnuManagerWindow::draw_fluent_toggle(HDC hdc, const DRAWITEMSTRUCT* dis, bool on) {
    const int w = dis->rcItem.right - dis->rcItem.left;
    const int h = dis->rcItem.bottom - dis->rcItem.top;

    FillRect(hdc, &dis->rcItem, brush_card_);

    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);

    const Gdiplus::REAL tw = static_cast<Gdiplus::REAL>(scale_dip(40));
    const Gdiplus::REAL th = static_cast<Gdiplus::REAL>(scale_dip(20));
    const Gdiplus::REAL ty = (static_cast<Gdiplus::REAL>(h) - th) * 0.5f;

    if (on) {
        fill_round_rect(g, 0.0f, ty, tw, th, th * 0.5f, to_gp_color(palette_.accent));
        const Gdiplus::REAL d = th - static_cast<Gdiplus::REAL>(scale_dip(6));
        Gdiplus::SolidBrush thumb_br(to_gp_color(palette_.text_on_accent));
        g.FillEllipse(&thumb_br, tw - d - static_cast<Gdiplus::REAL>(scale_dip(3)),
                      ty + static_cast<Gdiplus::REAL>(scale_dip(3)), d, d);
    } else {
        const Gdiplus::Color bcol = to_gp_color(palette_.text_secondary);
        fill_round_rect(g, 0.5f, ty + 0.5f, tw - 1.0f, th - 1.0f, th * 0.5f,
                        to_gp_color(palette_.card), &bcol, 1.2f);
        const Gdiplus::REAL d = th - static_cast<Gdiplus::REAL>(scale_dip(8));
        Gdiplus::SolidBrush thumb_br(bcol);
        g.FillEllipse(&thumb_br, static_cast<Gdiplus::REAL>(scale_dip(4)),
                      ty + static_cast<Gdiplus::REAL>(scale_dip(4)), d, d);
    }

    const std::wstring label = get_window_text(dis->hwndItem);
    SetBkMode(hdc, TRANSPARENT);
    HGDIOBJ old_font = SelectObject(hdc, font_ui_);
    SetTextColor(hdc, palette_.text_primary);
    RECT trc{scale_dip(50), 0, w, h};
    DrawTextW(hdc, label.c_str(), -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
    SelectObject(hdc, old_font);
}

bool WinXnuManagerWindow::get_toggle(HWND h) const noexcept {
    if (h == nullptr) {
        return false;
    }
    const int id = GetDlgCtrlID(h);
    auto it = toggle_states_.find(id);
    return it != toggle_states_.end() && it->second;
}

void WinXnuManagerWindow::set_toggle(HWND h, bool on) {
    if (h == nullptr) {
        return;
    }
    const int id = GetDlgCtrlID(h);
    toggle_states_[id] = on;
    InvalidateRect(h, nullptr, TRUE);
}

void WinXnuManagerWindow::toggle_switch(HWND h) {
    set_toggle(h, !get_toggle(h));
}

void WinXnuManagerWindow::load_settings_to_ui() {
    SetWindowTextW(t0_apfs_edit_, settings_.apfs_dir.wstring().c_str());
    set_toggle(t0_chk_dmg_, settings_.dmg_mount_and_open);
    set_toggle(t0_chk_startmenu_, true);
    update_disc_format_label();
    update_apfs_capacity_label();

    SetWindowTextW(t1_mount_root_, utf8_to_wide(settings_.windows_drives.mount_root).c_str());
    set_toggle(t1_chk_volumes_, settings_.windows_drives.expose_in_volumes);
    set_toggle(t1_chk_def_vis_, settings_.windows_drives.default_visible);
    set_toggle(t1_chk_def_ro_, settings_.windows_drives.default_read_only);
    set_toggle(t1_chk_isolate_, settings_.isolate_library);

    set_toggle(t2_chk_swap_ctrl_, settings_.swap_ctrl_cmd);
    set_toggle(t2_chk_native_frame_, settings_.native_frame);
    set_toggle(t2_chk_dmg_open_, settings_.dmg_mount_and_open);
    set_toggle(t3_chk_allow_hid_, settings_.usb_passthrough.allow_hid);
    t2_gpu_selected_ = settings_.gpu_backend;
    primary_buttons_[IDC_T2_BTN_GPU_SW] = (t2_gpu_selected_ == GpuBackend::SoftwareDComp);
    primary_buttons_[IDC_T2_BTN_GPU_VK] = (t2_gpu_selected_ == GpuBackend::Vulkan);
    if (t2_btn_gpu_sw_ != nullptr) InvalidateRect(t2_btn_gpu_sw_, nullptr, TRUE);
    if (t2_btn_gpu_vk_ != nullptr) InvalidateRect(t2_btn_gpu_vk_, nullptr, TRUE);
    std::wstring hw = utf8_to_wide(settings_.hardware_model) + L" \x2014 M6 Mac mini (A3534, " + utf8_to_wide(settings_.hardware_brand) + L")";
    SetWindowTextW(t2_hw_info_, hw.c_str());

    update_kernel_status_summary();
}

void WinXnuManagerWindow::read_general_ui_to_settings() {
    settings_.swap_ctrl_cmd = get_toggle(t2_chk_swap_ctrl_);
    settings_.native_frame = get_toggle(t2_chk_native_frame_);
    settings_.dmg_mount_and_open = get_toggle(t2_chk_dmg_open_);
    settings_.gpu_backend = t2_gpu_selected_;
}

void WinXnuManagerWindow::read_drives_ui_to_settings() {
    const std::string mount_root = wide_to_utf8(get_window_text(t1_mount_root_));
    if (!mount_root.empty()) {
        settings_.windows_drives.mount_root = mount_root;
    }
    settings_.windows_drives.expose_in_volumes = get_toggle(t1_chk_volumes_);
    settings_.windows_drives.default_visible = get_toggle(t1_chk_def_vis_);
    settings_.windows_drives.default_read_only = get_toggle(t1_chk_def_ro_);
    settings_.isolate_library = get_toggle(t1_chk_isolate_);
}

void WinXnuManagerWindow::update_disc_format_label() {
    const std::wstring disc = get_window_text(t0_disc_edit_);
    if (disc.empty()) {
        SetWindowTextW(t0_disc_format_, L"Detected format: none selected");
        return;
    }
    auto info = installer::detect_disc_source(std::filesystem::path(disc));
    if (!info.ok()) {
        std::wstring msg = L"Detected format: Error \x2014 " + utf8_to_wide(info.status().message);
        SetWindowTextW(t0_disc_format_, msg.c_str());
        return;
    }
    std::wstring msg = L"Detected format: " + utf8_to_wide(installer::disc_source_kind_name(info->kind));
    SetWindowTextW(t0_disc_format_, msg.c_str());
}

void WinXnuManagerWindow::update_apfs_capacity_label() {
    const std::wstring dir = get_window_text(t0_apfs_edit_);
    if (dir.empty()) {
        SetWindowTextW(t0_apfs_cap_, L"Free space: select a folder");
        return;
    }
    ULARGE_INTEGER free_avail{};
    ULARGE_INTEGER total{};
    ULARGE_INTEGER total_free{};
    if (GetDiskFreeSpaceExW(dir.c_str(), &free_avail, &total, &total_free)) {
        std::wstring msg = L"Free space: " + format_gib_wide(total_free.QuadPart) + L" / " + format_gib_wide(total.QuadPart);
        SetWindowTextW(t0_apfs_cap_, msg.c_str());
    } else {
        SetWindowTextW(t0_apfs_cap_, L"Free space: folder will be created on install");
    }
}

void WinXnuManagerWindow::update_kernel_status_summary() {
    std::wostringstream oss;
    oss << L"Installed: " << (is_installed(settings_) ? L"Yes" : L"No")
        << L"   \x00B7   Session: " << utf8_to_wide(settings_.session_name)
        << L"   \x00B7   GPU: " << (settings_.gpu_backend == GpuBackend::Vulkan ? L"Vulkan" : L"Software + DirectComposition")
        << L"\r\nModel: " << utf8_to_wide(settings_.hardware_model) << L" (" << utf8_to_wide(settings_.hardware_brand) << L")"
        << L"   \x00B7   .dmg Handler: " << (shell::is_dmg_handler_registered() ? L"Registered" : L"Not registered");
    SetWindowTextW(t4_summary_, oss.str().c_str());
}

void WinXnuManagerWindow::append_log(const std::string& text) {
    if (t4_log_ == nullptr) {
        return;
    }
    std::wstring current = get_window_text(t4_log_);
    if (!current.empty()) {
        current += L"\r\n";
    }
    current += utf8_to_wide(text);
    SetWindowTextW(t4_log_, current.c_str());
    const int len = GetWindowTextLengthW(t4_log_);
    SendMessageW(t4_log_, EM_SETSEL, len, len);
    SendMessageW(t4_log_, EM_SCROLLCARET, 0, 0);
}

void WinXnuManagerWindow::on_browse_installer() {
    wchar_t file_buf[MAX_PATH] = {};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hwnd_;
    ofn.lpstrFilter = L"macOS Installers (*.pkg;*.ipsw;*.dmg)\0*.pkg;*.ipsw;*.dmg\0All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) {
        SetWindowTextW(t0_disc_edit_, file_buf);
        update_disc_format_label();
    }
}

void WinXnuManagerWindow::on_browse_apfs_dir() {
    wchar_t path_buf[MAX_PATH] = {};
    BROWSEINFOW bi{};
    bi.hwndOwner = hwnd_;
    bi.lpszTitle = L"Select Target APFS Directory";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (pidl != nullptr) {
        if (SHGetPathFromIDListW(pidl, path_buf)) {
            SetWindowTextW(t0_apfs_edit_, path_buf);
            settings_.apfs_dir = std::filesystem::path(path_buf);
            update_apfs_capacity_label();
        }
        CoTaskMemFree(pidl);
    }
}

void WinXnuManagerWindow::on_install_clicked(bool clean_reinstall) {
    if (worker_busy_.load()) {
        return;
    }
    const std::wstring disc = get_window_text(t0_disc_edit_);
    const std::wstring apfs = get_window_text(t0_apfs_edit_);
    if (disc.empty() || apfs.empty()) {
        MessageBoxW(hwnd_, L"Please select both a macOS installer source and a target APFS directory.",
                    L"WinXNU Manager", MB_OK | MB_ICONWARNING);
        return;
    }

    if (clean_reinstall) {
        const int ans = MessageBoxW(
            hwnd_,
            L"Reinstalling will delete the existing winxnu-root.apfs image and reinstall macOS from the selected source.\n\nContinue?",
            L"Confirm Reinstall", MB_YESNO | MB_ICONWARNING);
        if (ans != IDYES) {
            return;
        }
    }

    join_worker();
    worker_busy_.store(true);
    EnableWindow(t0_btn_install_, FALSE);
    EnableWindow(t0_btn_reinstall_, FALSE);
    EnableWindow(t0_btn_update_, FALSE);
    progress_percent_ = 0;
    SetWindowTextW(t0_status_, L"Starting installation...");
    InvalidateRect(hwnd_, nullptr, FALSE);

    installer::InstallOptions opts;
    opts.disc_path = std::filesystem::path(disc);
    opts.apfs_dir = std::filesystem::path(apfs);
    opts.winxnu_exe_path = opts_.winxnu_exe_path;
    opts.winxnu_app_exe_path = opts_.winxnu_app_exe_path;
    opts.start_menu_dir_override = opts_.start_menu_dir_override;
    opts.register_dmg_handler = get_toggle(t0_chk_dmg_);
    opts.sync_start_menu = get_toggle(t0_chk_startmenu_);
    opts.windows_drives = settings_.windows_drives;

    HWND target = hwnd_;
    worker_ = std::thread([this, opts, clean_reinstall, target]() mutable {
        opts.on_progress = [target](int pct, const std::string& msg) {
            auto* payload = new WorkerProgressPayload{pct, msg};
            PostMessageW(target, kMsgWorkerProgress, 0, reinterpret_cast<LPARAM>(payload));
        };
        auto res = perform_install_or_reinstall(opts, clean_reinstall, settings_, settings_path_);
        auto* done = new WorkerDonePayload{};
        done->ok = res.ok();
        done->is_update = false;
        done->message = res.ok() ? "Installation completed successfully." : ("Installation failed: " + res.status().message);
        PostMessageW(target, kMsgWorkerDone, 0, reinterpret_cast<LPARAM>(done));
    });
}

void WinXnuManagerWindow::on_update_clicked() {
    if (worker_busy_.load()) {
        return;
    }
    const std::wstring disc = get_window_text(t0_disc_edit_);
    const std::wstring apfs = get_window_text(t0_apfs_edit_);
    if (disc.empty() || apfs.empty()) {
        MessageBoxW(hwnd_, L"Please select an update package/source and target APFS directory first.",
                    L"WinXNU Manager", MB_OK | MB_ICONWARNING);
        return;
    }

    join_worker();
    worker_busy_.store(true);
    EnableWindow(t0_btn_install_, FALSE);
    EnableWindow(t0_btn_reinstall_, FALSE);
    EnableWindow(t0_btn_update_, FALSE);
    progress_percent_ = 0;
    SetWindowTextW(t0_status_, L"Applying software update...");
    InvalidateRect(hwnd_, nullptr, FALSE);

    installer::UpdateOptions uopts;
    uopts.update_disc_path = std::filesystem::path(disc);
    uopts.apfs_container_path = std::filesystem::path(apfs) / "winxnu-root.apfs";
    uopts.state_dir = std::filesystem::path(apfs) / "state";

    HWND target = hwnd_;
    worker_ = std::thread([uopts, target]() mutable {
        auto* start_p = new WorkerProgressPayload{15, "Applying atomic macOS update..."};
        PostMessageW(target, kMsgWorkerProgress, 0, reinterpret_cast<LPARAM>(start_p));
        auto res = installer::apply_macos_update(uopts);
        auto* done = new WorkerDonePayload{};
        done->ok = res.ok() && !res->rolled_back;
        done->is_update = true;
        done->message = !res.ok()
            ? ("Update failed: " + res.status().message)
            : (res->rolled_back ? "Update failed and rolled back safely." : "Software update applied.");
        PostMessageW(target, kMsgWorkerDone, 0, reinterpret_cast<LPARAM>(done));
    });
}

void WinXnuManagerWindow::on_refresh_drives() {
    cached_drives_ = enumerate_host_drives(settings_.windows_drives);
    ListView_DeleteAllItems(t1_listview_);

    const std::string mount_root = settings_.windows_drives.mount_root.empty() ? "/Windows" : settings_.windows_drives.mount_root;
    for (std::size_t i = 0; i < cached_drives_.size(); ++i) {
        const auto& d = cached_drives_[i];
        std::wstring drv_col = {static_cast<wchar_t>(d.letter), L':', L'\0'};
        std::wstring label_col = d.volume_label.empty() ? L"Local Disk" : d.volume_label;
        std::wstring fs_col = d.fs_name.empty() ? L"Unknown" : d.fs_name;
        std::wstring cap_col = format_gib_wide(d.total_bytes) + L" / " + format_gib_wide(d.free_bytes);
        std::wstring vis_col = d.visible ? L"Visible" : L"Hidden";
        std::wstring acc_col = d.read_only ? L"Read-Only" : L"Read-Write";
        std::wstring path_col = utf8_to_wide(mount_root + "/" + std::string(1, d.letter));

        LVITEMW item{};
        item.mask = LVIF_TEXT;
        item.iItem = static_cast<int>(i);
        item.pszText = drv_col.data();
        SendMessageW(t1_listview_, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));
        auto set_sub = [&](int col, std::wstring& text) {
            LVITEMW sub{};
            sub.iSubItem = col;
            sub.pszText = text.data();
            SendMessageW(t1_listview_, LVM_SETITEMTEXTW, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&sub));
        };
        set_sub(1, label_col);
        set_sub(2, fs_col);
        set_sub(3, cap_col);
        set_sub(4, vis_col);
        set_sub(5, acc_col);
        set_sub(6, path_col);
    }
}

void WinXnuManagerWindow::on_toggle_drive_visibility() {
    const int sel = ListView_GetNextItem(t1_listview_, -1, LVNI_SELECTED);
    if (sel < 0 || static_cast<std::size_t>(sel) >= cached_drives_.size()) {
        return;
    }
    const char letter = cached_drives_[static_cast<std::size_t>(sel)].letter;
    settings_.windows_drives.set_drive_visibility(letter, !settings_.windows_drives.is_drive_visible(letter));
    on_refresh_drives();
}

void WinXnuManagerWindow::on_toggle_drive_readonly() {
    const int sel = ListView_GetNextItem(t1_listview_, -1, LVNI_SELECTED);
    if (sel < 0 || static_cast<std::size_t>(sel) >= cached_drives_.size()) {
        return;
    }
    const char letter = cached_drives_[static_cast<std::size_t>(sel)].letter;
    settings_.windows_drives.set_drive_read_only(letter, !settings_.windows_drives.is_drive_read_only(letter));
    on_refresh_drives();
}

void WinXnuManagerWindow::on_reset_drives_defaults() {
    settings_.windows_drives = WindowsDrivesConfig{};
    load_settings_to_ui();
    on_refresh_drives();
}

void WinXnuManagerWindow::on_save_drives() {
    read_drives_ui_to_settings();
    const Status st = save_app_settings(settings_path_, settings_);
    if (!st.ok()) {
        MessageBoxW(hwnd_, utf8_to_wide("Failed to save drive settings: " + st.message).c_str(),
                    L"WinXNU Manager", MB_OK | MB_ICONERROR);
        return;
    }
    on_refresh_drives();
}

void WinXnuManagerWindow::on_save_general() {
    read_general_ui_to_settings();
    const Status st = save_app_settings(settings_path_, settings_);
    SetWindowTextW(t2_status_, utf8_to_wide(st.ok() ? "Settings saved." : ("Save failed: " + st.message)).c_str());
    update_kernel_status_summary();
}

void WinXnuManagerWindow::on_register_dmg() {
    shell::DmgAssocOptions opts;
    opts.winxnu_exe_path = opts_.winxnu_exe_path;
    const Status st = shell::register_dmg_handler(opts);
    SetWindowTextW(t2_status_, utf8_to_wide(st.ok() ? ".dmg handler registered." : ("Register failed: " + st.message)).c_str());
    update_kernel_status_summary();
}

void WinXnuManagerWindow::on_unregister_dmg() {
    const Status st = shell::unregister_dmg_handler();
    SetWindowTextW(t2_status_, utf8_to_wide(st.ok() ? ".dmg handler unregistered." : ("Unregister failed: " + st.message)).c_str());
    update_kernel_status_summary();
}

void WinXnuManagerWindow::on_sync_start_menu() {
    const Status st = installer::sync_default_start_menu_shortcuts(
        opts_.winxnu_exe_path, opts_.start_menu_dir_override, opts_.winxnu_app_exe_path);
    SetWindowTextW(t2_status_, utf8_to_wide(st.ok() ? "Start Menu shortcuts synced." : ("Sync failed: " + st.message)).c_str());
}

void WinXnuManagerWindow::on_refresh_devices() {
    // Networking status
    const auto net = kernel::NetBridge::query_status();
    std::wostringstream noss;
    noss << L"Network: ";
    if (net.has_active_adapter) {
        noss << utf8_to_wide(net.primary_type);
        if (!net.wifi_ssid.empty()) {
            noss << L" (" << utf8_to_wide(net.wifi_ssid) << L", " << net.wifi_signal_quality << L"%)";
        }
        noss << L" \x00B7 " << utf8_to_wide(net.primary_darwin_name)
             << L" \x00B7 " << utf8_to_wide(net.primary_ip)
             << L" \x00B7 DNS: " << (net.dns_ok ? L"OK" : L"Unavailable");
    } else {
        noss << L"No active adapter";
    }
    if (t3_net_status_ != nullptr) {
        SetWindowTextW(t3_net_status_, noss.str().c_str());
    }

    // Audio status
    std::wostringstream aoss;
    aoss << L"Audio: ";
    const auto devs = audio::WasapiAudioHost::enumerate_render_devices();
    std::wstring def_name = L"No render device";
    for (const auto& d : devs) {
        if (d.is_default) {
            def_name = utf8_to_wide(d.name);
            break;
        }
    }
    if (!devs.empty() && def_name == L"No render device") {
        def_name = utf8_to_wide(devs.front().name);
    }
    audio::AudioMixFormat fmt{};
    const bool fmt_ok = audio::WasapiAudioHost::query_default_mix_format(fmt, nullptr);
    aoss << def_name;
    if (fmt_ok && fmt.sample_rate > 0) {
        aoss << L" \x00B7 " << fmt.sample_rate << L" Hz, " << fmt.channels << L" ch, " << fmt.bits_per_sample
             << (fmt.is_float ? L"-bit float" : L"-bit");
    }
    if (t3_audio_status_ != nullptr) {
        SetWindowTextW(t3_audio_status_, aoss.str().c_str());
    }

    // USB host devices
    if (t3_usb_listview_ != nullptr) {
        SendMessageW(t3_usb_listview_, LVM_DELETEALLITEMS, 0, 0);
        const auto usb_devs = usb::UsbPassthroughManager::enumerate_host_devices(settings_.usb_passthrough);
        for (std::size_t i = 0; i < usb_devs.size(); ++i) {
            const auto& u = usb_devs[i];
            std::wstring vidpid = utf8_to_wide(u.vid_pid);
            std::wstring desc = u.description.empty() ? L"USB Device" : utf8_to_wide(u.description);
            std::wstring mfg = u.manufacturer.empty() ? L"-" : utf8_to_wide(u.manufacturer);
            std::wstring drv = u.service.empty() ? (u.winusb_ready ? L"WinUSB" : L"-") : utf8_to_wide(u.service);
            std::wstring pt = u.passthrough_enabled ? L"Enabled" : (u.is_hid ? L"HID (Blocked)" : L"Off");

            LVITEMW item{};
            item.mask = LVIF_TEXT;
            item.iItem = static_cast<int>(i);
            item.pszText = vidpid.data();
            SendMessageW(t3_usb_listview_, LVM_INSERTITEMW, 0, reinterpret_cast<LPARAM>(&item));

            auto set_sub = [&](int sub, std::wstring& val) {
                LVITEMW si{};
                si.iSubItem = sub;
                si.pszText = val.data();
                SendMessageW(t3_usb_listview_, LVM_SETITEMTEXTW, static_cast<WPARAM>(i), reinterpret_cast<LPARAM>(&si));
            };
            set_sub(1, desc);
            set_sub(2, mfg);
            set_sub(3, drv);
            set_sub(4, pt);
        }
    }
}

void WinXnuManagerWindow::on_test_network() {
    const auto net = kernel::NetBridge::query_status();
    std::string err;
    const bool ok = kernel::NetBridge::test_bsd_tcp_loopback(&err);
    std::wstring msg;
    if (ok) {
        msg = L"TCP loopback OK \x00B7 " + utf8_to_wide(net.primary_ip.empty() ? "127.0.0.1" : net.primary_ip);
    } else {
        msg = L"Network test failed: " + utf8_to_wide(err);
    }
    if (t3_hw_test_result_ != nullptr) {
        SetWindowTextW(t3_hw_test_result_, msg.c_str());
    }
}

void WinXnuManagerWindow::on_test_audio() {
    const auto res = audio::WasapiAudioHost::render_shared_mode_frames(250, 523.25f, 0.12f);
    std::wstring msg;
    if (res.ok) {
        msg = L"Chime played (" + std::to_wstring(res.frames_rendered) + L" frames @ " + std::to_wstring(res.sample_rate) + L" Hz)";
    } else {
        msg = L"Audio error: " + utf8_to_wide(res.error);
    }
    if (t3_hw_test_result_ != nullptr) {
        SetWindowTextW(t3_hw_test_result_, msg.c_str());
    }
}

void WinXnuManagerWindow::on_toggle_usb_passthrough() {
    if (t3_usb_listview_ == nullptr) {
        return;
    }
    const int sel = static_cast<int>(SendMessageW(t3_usb_listview_, LVM_GETNEXTITEM, static_cast<WPARAM>(-1), LVNI_SELECTED));
    if (sel < 0) {
        return;
    }
    const auto usb_devs = usb::UsbPassthroughManager::enumerate_host_devices(settings_.usb_passthrough);
    if (static_cast<std::size_t>(sel) >= usb_devs.size()) {
        return;
    }
    const auto& dev = usb_devs[static_cast<std::size_t>(sel)];
    const bool new_enabled = !dev.passthrough_enabled;

    settings_.usb_passthrough.set_device_passthrough(
        dev.vendor_id, dev.product_id, new_enabled, dev.instance_id, dev.description);
    on_refresh_devices();
}

void WinXnuManagerWindow::on_disable_all_usb() {
    for (auto& r : settings_.usb_passthrough.rules) {
        r.passthrough = false;
    }
    on_refresh_devices();
}

void WinXnuManagerWindow::on_save_devices() {
    settings_.usb_passthrough.allow_hid = get_toggle(t3_chk_allow_hid_);
    const Status st = save_app_settings(settings_path_, settings_);
    if (t3_hw_test_result_ != nullptr) {
        SetWindowTextW(t3_hw_test_result_, utf8_to_wide(st.ok() ? "Devices & USB settings saved." : ("Save failed: " + st.message)).c_str());
    }
    on_refresh_devices();
}

void WinXnuManagerWindow::on_reboot_kernel() {
    std::string log;
    auto res = perform_kernel_reboot(settings_, &log);
    append_log(log);
    if (!res.ok()) {
        append_log("Reboot error: " + res.status().message);
    }
    update_kernel_status_summary();
}

void WinXnuManagerWindow::on_stop_session() {
    append_log("Stop Session requested for session '" + settings_.session_name + "'.");
    update_kernel_status_summary();
}

void WinXnuManagerWindow::on_run_diagnostics() {
    append_log(build_diagnostics_report(settings_));
}

void WinXnuManagerWindow::on_command(int id, int notify_code) {
    (void)notify_code;
    if (id >= IDC_NAV_0 && id <= IDC_NAV_4) {
        select_tab(id - IDC_NAV_0);
        return;
    }
    switch (id) {
        case IDC_T0_CHK_DMG: toggle_switch(t0_chk_dmg_); break;
        case IDC_T0_CHK_STARTMENU: toggle_switch(t0_chk_startmenu_); break;
        case IDC_T1_CHK_VOLUMES: toggle_switch(t1_chk_volumes_); break;
        case IDC_T1_CHK_DEF_VIS: toggle_switch(t1_chk_def_vis_); break;
        case IDC_T1_CHK_DEF_RO: toggle_switch(t1_chk_def_ro_); break;
        case IDC_T1_CHK_ISOLATE: toggle_switch(t1_chk_isolate_); break;
        case IDC_T2_CHK_SWAP_CTRL: toggle_switch(t2_chk_swap_ctrl_); break;
        case IDC_T2_CHK_NATIVE_FRAME: toggle_switch(t2_chk_native_frame_); break;
        case IDC_T2_CHK_DMG_OPEN: toggle_switch(t2_chk_dmg_open_); break;

        case IDC_T0_DISC_BROWSE: on_browse_installer(); break;
        case IDC_T0_APFS_BROWSE: on_browse_apfs_dir(); break;
        case IDC_T0_BTN_INSTALL: on_install_clicked(false); break;
        case IDC_T0_BTN_REINSTALL: on_install_clicked(true); break;
        case IDC_T0_BTN_UPDATE: on_update_clicked(); break;

        case IDC_T1_BTN_TOGGLE_VIS: on_toggle_drive_visibility(); break;
        case IDC_T1_BTN_TOGGLE_RO: on_toggle_drive_readonly(); break;
        case IDC_T1_BTN_REFRESH: on_refresh_drives(); break;
        case IDC_T1_BTN_RESET: on_reset_drives_defaults(); break;
        case IDC_T1_BTN_SAVE: on_save_drives(); break;

        case IDC_T2_BTN_GPU_SW:
            t2_gpu_selected_ = GpuBackend::SoftwareDComp;
            primary_buttons_[IDC_T2_BTN_GPU_SW] = true;
            primary_buttons_[IDC_T2_BTN_GPU_VK] = false;
            InvalidateRect(t2_btn_gpu_sw_, nullptr, TRUE);
            InvalidateRect(t2_btn_gpu_vk_, nullptr, TRUE);
            break;
        case IDC_T2_BTN_GPU_VK:
            t2_gpu_selected_ = GpuBackend::Vulkan;
            primary_buttons_[IDC_T2_BTN_GPU_SW] = false;
            primary_buttons_[IDC_T2_BTN_GPU_VK] = true;
            InvalidateRect(t2_btn_gpu_sw_, nullptr, TRUE);
            InvalidateRect(t2_btn_gpu_vk_, nullptr, TRUE);
            break;
        case IDC_T2_BTN_REG_DMG: on_register_dmg(); break;
        case IDC_T2_BTN_UNREG_DMG: on_unregister_dmg(); break;
        case IDC_T2_BTN_SYNC_MENU: on_sync_start_menu(); break;
        case IDC_T2_BTN_SAVE: on_save_general(); break;

        case IDC_T3_BTN_TEST_NET: on_test_network(); break;
        case IDC_T3_BTN_TEST_AUDIO: on_test_audio(); break;
        case IDC_T3_CHK_ALLOW_HID:
            toggle_switch(t3_chk_allow_hid_);
            settings_.usb_passthrough.allow_hid = get_toggle(t3_chk_allow_hid_);
            on_refresh_devices();
            break;
        case IDC_T3_BTN_TOGGLE_USB: on_toggle_usb_passthrough(); break;
        case IDC_T3_BTN_REFRESH_USB: on_refresh_devices(); break;
        case IDC_T3_BTN_DISABLE_ALL: on_disable_all_usb(); break;
        case IDC_T3_BTN_SAVE_USB: on_save_devices(); break;

        case IDC_T4_BTN_REBOOT: on_reboot_kernel(); break;
        case IDC_T4_BTN_STOP: on_stop_session(); break;
        case IDC_T4_BTN_GO_REINSTALL: select_tab(0); break;
        case IDC_T4_BTN_DIAG: on_run_diagnostics(); break;
        default: break;
    }
}

LRESULT CALLBACK WinXnuManagerWindow::wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WinXnuManagerWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        self = static_cast<WinXnuManagerWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<WinXnuManagerWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }
    if (self != nullptr) {
        return self->handle_message(hwnd, msg, wp, lp);
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT WinXnuManagerWindow::handle_message(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            paint_window(hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DRAWITEM:
            draw_owner_item(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
            return TRUE;
        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            HWND ctrl = reinterpret_cast<HWND>(lp);
            if (ctrl == t4_log_) {
                SetTextColor(hdc, palette_.text_primary);
                SetBkColor(hdc, palette_.card);
                return reinterpret_cast<LRESULT>(brush_card_);
            }
            SetTextColor(hdc, palette_.text_primary);
            SetBkColor(hdc, palette_.input_bg);
            return reinterpret_cast<LRESULT>(brush_input_);
        }
        case WM_CTLCOLORSTATIC: {
            HDC hdc = reinterpret_cast<HDC>(wp);
            HWND ctrl = reinterpret_cast<HWND>(lp);
            const int id = GetDlgCtrlID(ctrl);
            if (id == IDC_PAGE_TITLE || id == IDC_PAGE_SUBTITLE || ctrl == t2_status_) {
                SetTextColor(hdc, id == IDC_PAGE_TITLE ? palette_.text_primary : palette_.text_secondary);
                SetBkColor(hdc, palette_.canvas);
                return reinterpret_cast<LRESULT>(brush_canvas_);
            }
            if (ctrl == t0_disc_format_ || ctrl == t0_apfs_cap_ || ctrl == t0_status_ || ctrl == t2_status_) {
                SetTextColor(hdc, palette_.text_secondary);
            } else {
                SetTextColor(hdc, palette_.text_primary);
            }
            SetBkColor(hdc, palette_.card);
            return reinterpret_cast<LRESULT>(brush_card_);
        }
        case WM_COMMAND:
            on_command(LOWORD(wp), HIWORD(wp));
            return 0;
        case WM_NOTIFY: {
            auto* nm = reinterpret_cast<NMHDR*>(lp);
            const bool is_hdr = nm != nullptr && nm->code == NM_CUSTOMDRAW &&
                ((t1_listview_ != nullptr && nm->hwndFrom == ListView_GetHeader(t1_listview_)) ||
                 (t3_usb_listview_ != nullptr && nm->hwndFrom == ListView_GetHeader(t3_usb_listview_)));
            if (is_hdr) {
                auto* cd = reinterpret_cast<NMCUSTOMDRAW*>(lp);
                if (cd->dwDrawStage == CDDS_PREPAINT) {
                    return CDRF_NOTIFYITEMDRAW;
                }
                if (cd->dwDrawStage == CDDS_ITEMPREPAINT) {
                    const COLORREF hdr_bg = palette_.is_dark ? RGB(0x25, 0x25, 0x25) : RGB(0xF4, 0xF4, 0xF4);

                    HBRUSH bg_br = CreateSolidBrush(hdr_bg);
                    FillRect(cd->hdc, &cd->rc, bg_br);
                    DeleteObject(bg_br);

                    HBRUSH line_br = CreateSolidBrush(palette_.card_border);
                    RECT btm{cd->rc.left, cd->rc.bottom - 1, cd->rc.right, cd->rc.bottom};
                    FillRect(cd->hdc, &btm, line_br);
                    RECT sep{cd->rc.right - 1, cd->rc.top + 3, cd->rc.right, cd->rc.bottom - 3};
                    FillRect(cd->hdc, &sep, line_br);
                    DeleteObject(line_br);

                    wchar_t text[128] = {};
                    HDITEMW hdi{};
                    hdi.mask = HDI_TEXT;
                    hdi.pszText = text;
                    hdi.cchTextMax = 128;
                    SendMessageW(nm->hwndFrom, HDM_GETITEMW, cd->dwItemSpec, reinterpret_cast<LPARAM>(&hdi));

                    SetBkMode(cd->hdc, TRANSPARENT);
                    SetTextColor(cd->hdc, palette_.text_primary);
                    HGDIOBJ old_f = SelectObject(cd->hdc, font_ui_bold_);
                    RECT trc{cd->rc.left + scale_dip(8), cd->rc.top, cd->rc.right - scale_dip(4), cd->rc.bottom};
                    DrawTextW(cd->hdc, text, -1, &trc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
                    SelectObject(cd->hdc, old_f);
                    return CDRF_SKIPDEFAULT;
                }
            }
            if (nm != nullptr && (nm->idFrom == IDC_T1_LISTVIEW || nm->idFrom == IDC_T3_USB_LISTVIEW) && nm->code == NM_CUSTOMDRAW) {
                auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lp);
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) {
                    return CDRF_NOTIFYITEMDRAW;
                }
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                    cd->clrText = palette_.text_primary;
                    cd->clrTextBk = palette_.card;
                    return CDRF_NEWFONT;
                }
            }
            break;
        }
        case kMsgWorkerProgress: {
            auto* p = reinterpret_cast<WorkerProgressPayload*>(lp);
            if (p != nullptr) {
                progress_percent_ = p->percent;
                SetWindowTextW(t0_status_, utf8_to_wide(p->message).c_str());
                InvalidateRect(hwnd_, nullptr, FALSE);
                delete p;
            }
            return 0;
        }
        case kMsgWorkerDone: {
            auto* d = reinterpret_cast<WorkerDonePayload*>(lp);
            worker_busy_.store(false);
            EnableWindow(t0_btn_install_, TRUE);
            EnableWindow(t0_btn_reinstall_, TRUE);
            EnableWindow(t0_btn_update_, TRUE);
            if (d != nullptr) {
                progress_percent_ = d->ok ? 100 : 0;
                SetWindowTextW(t0_status_, utf8_to_wide(d->message).c_str());
                append_log(d->message);
                update_apfs_capacity_label();
                update_kernel_status_summary();
                InvalidateRect(hwnd_, nullptr, FALSE);
                delete d;
            }
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace winxnu::app
