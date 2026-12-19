// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <memory>
#include <string>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include "wm/ca_server.h"
#include "wm/wm_protocol.h"

namespace winxnu::wm {

struct MacWindowChromeState {
    std::wstring title;
    WindowAppearance appearance = WindowAppearance::AquaLight;
    WindowChromeStyle chrome_style = WindowChromeStyle::MacAuthentic;
    bool active = true;
    TrafficLightHover hover = TrafficLightHover::None;
    float titlebar_height = 38.0f;
    float corner_radius = 12.0f;
};

struct TrafficLightRects {
    RectF close{};
    RectF minimize{};
    RectF zoom{};
    RectF group{};
};

// Exact hit-test rectangles for authentic macOS traffic lights.
[[nodiscard]] TrafficLightRects traffic_light_rects(
    float window_width,
    float titlebar_height = 38.0f) noexcept;

// Renders an authentic macOS Sequoia/Tahoe window frame + CALayer hierarchy into an HDC.
bool render_mac_window_to_dc(
    HDC hdc,
    int width,
    int height,
    const MacWindowChromeState& chrome,
    const std::shared_ptr<CALayer>& root_layer);

// Renders an authentic macOS Sequoia/Tahoe window frame + CALayer hierarchy into a 32-bit BMP file.
bool render_mac_window_to_bmp(
    const std::string& path,
    int width,
    int height,
    const MacWindowChromeState& chrome,
    const std::shared_ptr<CALayer>& root_layer);

} // namespace winxnu::wm
