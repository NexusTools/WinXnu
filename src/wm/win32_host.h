// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>

#include "common/status.h"
#include "wm/input_bridge.h"
#include "wm/wm_protocol.h"

namespace winxnu::wm {

struct TrafficLightGeometry {
    float titlebar_height = 28.0f;
    float radius = 6.0f;
    float center_y = 14.0f;
    float close_cx = 20.0f;
    float minimize_cx = 40.0f;
    float zoom_cx = 60.0f;
    float resize_border = 6.0f;

    [[nodiscard]] TrafficLightHover hit_test(float x, float y) const noexcept;
};

struct Win32HostConfig {
    CGWindowID window_id = 1;
    std::wstring title = L"WinXNU";
    int x = CW_USEDEFAULT;
    int y = CW_USEDEFAULT;
    int width = 1024;
    int height = 720;
    WindowChromeStyle chrome = WindowChromeStyle::MacAuthentic;
    WindowAppearance appearance = WindowAppearance::AquaLight;
    bool swap_ctrl_cmd = true;
    TrafficLightGeometry traffic_lights{};
};

class Win32WindowHost {
public:
    using EventCallback = std::function<void(const SLSEventRecord&)>;

    Win32WindowHost() noexcept;
    ~Win32WindowHost();

    Win32WindowHost(const Win32WindowHost&) = delete;
    Win32WindowHost& operator=(const Win32WindowHost&) = delete;

    [[nodiscard]] Status create(const Win32HostConfig& config);
    void destroy() noexcept;

    void show(int cmd_show = SW_SHOW) const noexcept;
    void set_title(const std::wstring& title) const noexcept;
    void set_chrome_style(WindowChromeStyle chrome) noexcept;
    void set_event_callback(EventCallback cb) { event_cb_ = std::move(cb); }

    [[nodiscard]] HWND hwnd() const noexcept { return hwnd_; }
    [[nodiscard]] CGWindowID window_id() const noexcept { return config_.window_id; }
    [[nodiscard]] WindowChromeStyle chrome_style() const noexcept { return config_.chrome; }
    [[nodiscard]] TrafficLightHover traffic_light_hover() const noexcept { return hover_; }
    [[nodiscard]] const TrafficLightGeometry& traffic_lights() const noexcept {
        return config_.traffic_lights;
    }

    // Captures the current window contents to an uncompressed 32-bit BMP file.
    [[nodiscard]] Status capture_window_bmp(const std::filesystem::path& output_path) const;

    // Static helper usable with any HWND.
    [[nodiscard]] static Status capture_hwnd_bmp(
        HWND hwnd,
        const std::filesystem::path& output_path);

    // Runs a single iteration of the Win32 message pump. Returns false on WM_QUIT.
    [[nodiscard]] static bool pump_messages() noexcept;

private:
    static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    LRESULT handle_message(UINT msg, WPARAM wparam, LPARAM lparam);
    LRESULT handle_nchittest(LPARAM lparam) const noexcept;
    void apply_dwm_attributes() const noexcept;
    void emit_event(const SLSEventRecord& ev) const;

    Win32HostConfig config_{};
    InputBridge input_{};
    HWND hwnd_ = nullptr;
    TrafficLightHover hover_ = TrafficLightHover::None;
    bool tracking_mouse_leave_ = false;
    EventCallback event_cb_;
};

} // namespace winxnu::wm
