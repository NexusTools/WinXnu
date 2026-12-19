// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace winxnu::wm {

using CGWindowID = std::uint32_t;
using CGDirectDisplayID = std::uint32_t;
using CAContextID = std::uint32_t;
using CALayerID = std::uint64_t;

inline constexpr CGWindowID kInvalidWindowId = 0;
inline constexpr CGDirectDisplayID kPrimaryDisplayId = 1;
inline constexpr CALayerID kInvalidLayerId = 0;

enum class WindowLevel : std::int32_t {
    Desktop = -2147483623,
    Normal = 0,
    Floating = 3,
    ModalPanel = 8,
    MainMenu = 24,
    Status = 25,
    PopUpMenu = 101,
    ScreenSaver = 1000,
};

enum class WindowChromeStyle : std::uint8_t {
    MacAuthentic = 0,
    MacSheet = 1,
    MacBorderless = 2,
    WinNative = 3,
};

enum class WindowAppearance : std::uint8_t {
    AquaLight = 0,
    AquaDark = 1,
};

enum class TrafficLightHover : std::uint8_t {
    None = 0,
    Close = 1,
    Minimize = 2,
    Zoom = 3,
    Group = 4,
};

enum class SLSEventKind : std::uint32_t {
    None = 0,
    MouseDown = 1,
    MouseUp = 2,
    MouseMoved = 3,
    MouseDragged = 4,
    RightMouseDown = 5,
    RightMouseUp = 6,
    ScrollWheel = 7,
    KeyDown = 10,
    KeyUp = 11,
    FlagsChanged = 12,
    WindowFocusGained = 20,
    WindowFocusLost = 21,
    WindowCloseRequested = 22,
    WindowMinimizeRequested = 23,
    WindowZoomRequested = 24,
    MenuCommand = 30,
};

namespace CGEventFlags {
inline constexpr std::uint64_t AlphaShift = 0x00010000ULL;
inline constexpr std::uint64_t Shift      = 0x00020000ULL;
inline constexpr std::uint64_t Control    = 0x00040000ULL;
inline constexpr std::uint64_t Alternate  = 0x00080000ULL;
inline constexpr std::uint64_t Command    = 0x00100000ULL;
inline constexpr std::uint64_t NumericPad = 0x00200000ULL;
} // namespace CGEventFlags

struct PointF {
    float x = 0.0f;
    float y = 0.0f;
};

struct RectF {
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    [[nodiscard]] bool contains(float px, float py) const noexcept {
        return px >= x && py >= y && px < (x + w) && py < (y + h);
    }
    [[nodiscard]] bool empty() const noexcept { return w <= 0.0f || h <= 0.0f; }
};

struct ColorF {
    float r = 0.0f;
    float g = 0.0f;
    float b = 0.0f;
    float a = 1.0f;

    [[nodiscard]] static constexpr ColorF rgba(std::uint8_t rr, std::uint8_t gg, std::uint8_t bb, std::uint8_t aa = 255) noexcept {
        return ColorF{
            static_cast<float>(rr) / 255.0f,
            static_cast<float>(gg) / 255.0f,
            static_cast<float>(bb) / 255.0f,
            static_cast<float>(aa) / 255.0f,
        };
    }

    [[nodiscard]] static constexpr ColorF lerp(const ColorF& c0, const ColorF& c1, float t) noexcept {
        return ColorF{
            c0.r + (c1.r - c0.r) * t,
            c0.g + (c1.g - c0.g) * t,
            c0.b + (c1.b - c0.b) * t,
            c0.a + (c1.a - c0.a) * t,
        };
    }

    [[nodiscard]] std::uint8_t r8() const noexcept { return static_cast<std::uint8_t>(std::clamp(r, 0.0f, 1.0f) * 255.0f + 0.5f); }
    [[nodiscard]] std::uint8_t g8() const noexcept { return static_cast<std::uint8_t>(std::clamp(g, 0.0f, 1.0f) * 255.0f + 0.5f); }
    [[nodiscard]] std::uint8_t b8() const noexcept { return static_cast<std::uint8_t>(std::clamp(b, 0.0f, 1.0f) * 255.0f + 0.5f); }
    [[nodiscard]] std::uint8_t a8() const noexcept { return static_cast<std::uint8_t>(std::clamp(a, 0.0f, 1.0f) * 255.0f + 0.5f); }
};

struct Transform4x4 {
    std::array<float, 16> m = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };

    [[nodiscard]] static constexpr Transform4x4 identity() noexcept {
        return Transform4x4{};
    }

    [[nodiscard]] static constexpr Transform4x4 translate(float tx, float ty, float tz = 0.0f) noexcept {
        Transform4x4 t;
        t.m[12] = tx;
        t.m[13] = ty;
        t.m[14] = tz;
        return t;
    }

    [[nodiscard]] static constexpr Transform4x4 scale(float sx, float sy, float sz = 1.0f) noexcept {
        Transform4x4 t;
        t.m[0] = sx;
        t.m[5] = sy;
        t.m[10] = sz;
        return t;
    }

    [[nodiscard]] static Transform4x4 rotate_z(float radians) noexcept {
        Transform4x4 t;
        const float c = std::cos(radians);
        const float s = std::sin(radians);
        t.m[0] = c;
        t.m[1] = s;
        t.m[4] = -s;
        t.m[5] = c;
        return t;
    }

    [[nodiscard]] static constexpr Transform4x4 lerp(const Transform4x4& a, const Transform4x4& b, float t) noexcept {
        Transform4x4 out;
        for (std::size_t i = 0; i < 16; ++i) {
            out.m[i] = a.m[i] + (b.m[i] - a.m[i]) * t;
        }
        return out;
    }

    [[nodiscard]] float tx() const noexcept { return m[12]; }
    [[nodiscard]] float ty() const noexcept { return m[13]; }
    [[nodiscard]] float sx() const noexcept { return m[0]; }
    [[nodiscard]] float sy() const noexcept { return m[5]; }
};

struct SLSEventRecord {
    SLSEventKind kind = SLSEventKind::None;
    CGWindowID window_id = kInvalidWindowId;
    std::uint64_t timestamp_ns = 0;
    float x = 0.0f;
    float y = 0.0f;
    float delta_x = 0.0f;
    float delta_y = 0.0f;
    std::uint16_t key_code = 0;
    std::uint32_t unicode_char = 0;
    std::uint64_t flags = 0;
    std::uint32_t command_id = 0;
    std::uint32_t button = 0;
    std::uint32_t click_count = 1;
};

struct WmShmWindowSlot {
    CGWindowID window_id = kInvalidWindowId;
    std::uint32_t owner_pid = 0;
    std::uint32_t level = 0;
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;
    float alpha = 1.0f;
    std::uint8_t visible = 1;
    std::uint8_t focused = 0;
    std::uint8_t appearance = 0;
    std::uint8_t reserved = 0;
};

struct DisplayInfo {
    CGDirectDisplayID display_id = kPrimaryDisplayId;
    RectF bounds{};
    RectF work_area{};
    float backing_scale = 1.0f;
    float refresh_hz = 60.0f;
    bool is_primary = true;
};

struct MenuItemDesc {
    std::uint32_t command_id = 0;
    std::wstring title;
    std::wstring shortcut;
    bool is_separator = false;
    bool enabled = true;
    bool checked = false;
    std::vector<MenuItemDesc> submenu;
};

struct MenuDesc {
    std::wstring title;
    bool is_apple_menu = false;
    bool is_bold = false;
    std::vector<MenuItemDesc> items;
};

struct MenuBarModel {
    std::string app_name;
    std::string bundle_id;
    std::vector<MenuDesc> menus;

    [[nodiscard]] static MenuBarModel build_default_app_menubar(
        const std::string& app_name,
        const std::string& bundle_id) {
        MenuBarModel m;
        m.app_name = app_name;
        m.bundle_id = bundle_id;

        const std::wstring wapp(app_name.begin(), app_name.end());

        MenuDesc apple;
        apple.title = L"\uF8FF";
        apple.is_apple_menu = true;
        apple.items = {
            {1001, L"About This Mac", L"", false, true, false, {}},
            {0, L"", L"", true, true, false, {}},
            {1002, L"System Settings...", L"\u2318,", false, true, false, {}},
            {1003, L"Software Update...", L"", false, true, false, {}},
            {0, L"", L"", true, true, false, {}},
            {1004, L"Restart...", L"", false, true, false, {}},
            {1005, L"Shut Down...", L"", false, true, false, {}},
        };
        m.menus.push_back(std::move(apple));

        MenuDesc app;
        app.title = wapp;
        app.is_bold = true;
        app.items = {
            {2001, L"About " + wapp, L"", false, true, false, {}},
            {0, L"", L"", true, true, false, {}},
            {2002, L"Settings...", L"\u2318,", false, true, false, {}},
            {0, L"", L"", true, true, false, {}},
            {2003, L"Hide " + wapp, L"\u2318H", false, true, false, {}},
            {2004, L"Hide Others", L"\u2325\u2318H", false, true, false, {}},
            {0, L"", L"", true, true, false, {}},
            {2005, L"Quit " + wapp, L"\u2318Q", false, true, false, {}},
        };
        m.menus.push_back(std::move(app));

        MenuDesc file;
        file.title = L"File";
        file.items = {
            {3001, L"New Window", L"\u2318N", false, true, false, {}},
            {3002, L"Open...", L"\u2318O", false, true, false, {}},
            {0, L"", L"", true, true, false, {}},
            {3003, L"Close Window", L"\u2318W", false, true, false, {}},
        };
        m.menus.push_back(std::move(file));

        MenuDesc edit;
        edit.title = L"Edit";
        edit.items = {
            {4001, L"Undo", L"\u2318Z", false, true, false, {}},
            {4002, L"Redo", L"\u21E7\u2318Z", false, false, false, {}},
            {0, L"", L"", true, true, false, {}},
            {4003, L"Cut", L"\u2318X", false, true, false, {}},
            {4004, L"Copy", L"\u2318C", false, true, false, {}},
            {4005, L"Paste", L"\u2318V", false, true, false, {}},
            {4006, L"Select All", L"\u2318A", false, true, false, {}},
        };
        m.menus.push_back(std::move(edit));

        MenuDesc view;
        view.title = L"View";
        view.items = {
            {5001, L"as Icons", L"\u23181", false, true, true, {}},
            {5002, L"as List", L"\u23182", false, true, false, {}},
            {5003, L"as Columns", L"\u23183", false, true, false, {}},
            {0, L"", L"", true, true, false, {}},
            {5004, L"Enter Full Screen", L"\u2303\u2318F", false, true, false, {}},
        };
        m.menus.push_back(std::move(view));

        MenuDesc win;
        win.title = L"Window";
        win.items = {
            {6001, L"Minimize", L"\u2318M", false, true, false, {}},
            {6002, L"Zoom", L"", false, true, false, {}},
            {0, L"", L"", true, true, false, {}},
            {6003, L"Bring All to Front", L"", false, true, false, {}},
        };
        m.menus.push_back(std::move(win));

        MenuDesc help;
        help.title = L"Help";
        help.items = {
            {7001, L"WinXNU Help", L"", false, true, false, {}},
        };
        m.menus.push_back(std::move(help));

        return m;
    }
};

} // namespace winxnu::wm
