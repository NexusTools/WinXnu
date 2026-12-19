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
#include <optional>

#include "wm/wm_protocol.h"

namespace winxnu::wm {

struct InputBridgeConfig {
    // When true (default), Win32 Ctrl -> macOS Command, Alt -> Option, Win -> Control.
    bool swap_ctrl_cmd = true;
};

class InputBridge {
public:
    explicit InputBridge(InputBridgeConfig config = {}) noexcept;

    void set_config(InputBridgeConfig config) noexcept { config_ = config; }
    [[nodiscard]] const InputBridgeConfig& config() const noexcept { return config_; }

    // Translates a Win32 virtual key (VK_*) to a macOS Carbon/HIToolbox virtual keycode.
    [[nodiscard]] static std::uint16_t vk_to_mac_keycode(std::uint32_t vk) noexcept;

    // Builds CGEventFlags from explicit Win32 modifier key states.
    [[nodiscard]] std::uint64_t translate_modifiers(
        bool ctrl_down,
        bool alt_down,
        bool shift_down,
        bool win_down,
        bool caps_lock_on = false) const noexcept;

    // Samples current Win32 keyboard modifier states via GetKeyState().
    [[nodiscard]] std::uint64_t current_modifier_flags() const noexcept;

    // Translates a Win32 message (keyboard, mouse, wheel) into an SLSEventRecord.
    [[nodiscard]] std::optional<SLSEventRecord> translate_message(
        CGWindowID window_id,
        UINT msg,
        WPARAM wparam,
        LPARAM lparam,
        std::uint64_t timestamp_ns = 0) const noexcept;

private:
    InputBridgeConfig config_{};
};

} // namespace winxnu::wm
