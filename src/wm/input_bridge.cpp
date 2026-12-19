// SPDX-License-Identifier: GPL-3.0-or-later
#include "wm/input_bridge.h"

#include <windowsx.h>

namespace winxnu::wm {

InputBridge::InputBridge(InputBridgeConfig config) noexcept
    : config_(config) {}

std::uint16_t InputBridge::vk_to_mac_keycode(std::uint32_t vk) noexcept {
    switch (vk) {
    // Letters (macOS ANSI virtual keycodes)
    case 'A': return 0x00;
    case 'S': return 0x01;
    case 'D': return 0x02;
    case 'F': return 0x03;
    case 'H': return 0x04;
    case 'G': return 0x05;
    case 'Z': return 0x06;
    case 'X': return 0x07;
    case 'C': return 0x08;
    case 'V': return 0x09;
    case 'B': return 0x0B;
    case 'Q': return 0x0C;
    case 'W': return 0x0D;
    case 'E': return 0x0E;
    case 'R': return 0x0F;
    case 'Y': return 0x10;
    case 'T': return 0x11;
    case 'O': return 0x1F;
    case 'U': return 0x20;
    case 'I': return 0x22;
    case 'P': return 0x23;
    case 'L': return 0x25;
    case 'J': return 0x26;
    case 'K': return 0x28;
    case 'N': return 0x2D;
    case 'M': return 0x2E;

    // Digits
    case '1': return 0x12;
    case '2': return 0x13;
    case '3': return 0x14;
    case '4': return 0x15;
    case '6': return 0x16;
    case '5': return 0x17;
    case '9': return 0x19;
    case '7': return 0x1A;
    case '8': return 0x1C;
    case '0': return 0x1D;

    // Punctuation
    case VK_OEM_PLUS:   return 0x18; // =
    case VK_OEM_MINUS:  return 0x1B; // -
    case VK_OEM_6:      return 0x1E; // ]
    case VK_OEM_4:      return 0x21; // [
    case VK_OEM_7:      return 0x27; // '
    case VK_OEM_1:      return 0x29; // ;
    case VK_OEM_5:      return 0x2A; // backslash
    case VK_OEM_COMMA:  return 0x2B; // ,
    case VK_OEM_2:      return 0x2C; // /
    case VK_OEM_PERIOD: return 0x2F; // .
    case VK_OEM_3:      return 0x32; // `

    // Control / Navigation
    case VK_RETURN:  return 0x24;
    case VK_TAB:     return 0x30;
    case VK_SPACE:   return 0x31;
    case VK_BACK:    return 0x33; // Delete (backspace)
    case VK_ESCAPE:  return 0x35;
    case VK_CAPITAL: return 0x39;
    case VK_HOME:    return 0x73;
    case VK_PRIOR:   return 0x74; // Page Up
    case VK_DELETE:  return 0x75; // Forward Delete
    case VK_END:     return 0x77;
    case VK_NEXT:    return 0x79; // Page Down
    case VK_LEFT:    return 0x7B;
    case VK_RIGHT:   return 0x7C;
    case VK_DOWN:    return 0x7D;
    case VK_UP:      return 0x7E;

    // Function keys
    case VK_F1:  return 0x7A;
    case VK_F2:  return 0x78;
    case VK_F3:  return 0x63;
    case VK_F4:  return 0x76;
    case VK_F5:  return 0x60;
    case VK_F6:  return 0x61;
    case VK_F7:  return 0x62;
    case VK_F8:  return 0x64;
    case VK_F9:  return 0x65;
    case VK_F10: return 0x6D;
    case VK_F11: return 0x67;
    case VK_F12: return 0x6F;

    // Modifiers
    case VK_LSHIFT:   return 0x38;
    case VK_RSHIFT:   return 0x3C;
    case VK_LCONTROL: return 0x3B;
    case VK_RCONTROL: return 0x3E;
    case VK_LMENU:    return 0x3A;
    case VK_RMENU:    return 0x3D;
    case VK_LWIN:     return 0x37;
    case VK_RWIN:     return 0x36;

    // Numpad
    case VK_NUMPAD0:  return 0x52;
    case VK_NUMPAD1:  return 0x53;
    case VK_NUMPAD2:  return 0x54;
    case VK_NUMPAD3:  return 0x55;
    case VK_NUMPAD4:  return 0x56;
    case VK_NUMPAD5:  return 0x57;
    case VK_NUMPAD6:  return 0x58;
    case VK_NUMPAD7:  return 0x59;
    case VK_NUMPAD8:  return 0x5B;
    case VK_NUMPAD9:  return 0x5C;
    case VK_DECIMAL:  return 0x41;
    case VK_MULTIPLY: return 0x43;
    case VK_ADD:      return 0x45;
    case VK_DIVIDE:   return 0x4B;
    case VK_SUBTRACT: return 0x4E;

    default: return 0xFFFF;
    }
}

std::uint64_t InputBridge::translate_modifiers(
    bool ctrl_down,
    bool alt_down,
    bool shift_down,
    bool win_down,
    bool caps_lock_on) const noexcept {
    std::uint64_t flags = 0;
    if (shift_down) {
        flags |= CGEventFlags::Shift;
    }
    if (caps_lock_on) {
        flags |= CGEventFlags::AlphaShift;
    }
    if (alt_down) {
        flags |= CGEventFlags::Alternate;
    }
    if (config_.swap_ctrl_cmd) {
        if (ctrl_down) {
            flags |= CGEventFlags::Command;
        }
        if (win_down) {
            flags |= CGEventFlags::Control;
        }
    } else {
        if (ctrl_down) {
            flags |= CGEventFlags::Control;
        }
        if (win_down) {
            flags |= CGEventFlags::Command;
        }
    }
    return flags;
}

std::uint64_t InputBridge::current_modifier_flags() const noexcept {
    const bool ctrl_down = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt_down = (GetKeyState(VK_MENU) & 0x8000) != 0;
    const bool shift_down = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool win_down =
        ((GetKeyState(VK_LWIN) & 0x8000) != 0) || ((GetKeyState(VK_RWIN) & 0x8000) != 0);
    const bool caps_on = (GetKeyState(VK_CAPITAL) & 0x0001) != 0;
    return translate_modifiers(ctrl_down, alt_down, shift_down, win_down, caps_on);
}

std::optional<SLSEventRecord> InputBridge::translate_message(
    CGWindowID window_id,
    UINT msg,
    WPARAM wparam,
    LPARAM lparam,
    std::uint64_t timestamp_ns) const noexcept {
    SLSEventRecord ev;
    ev.window_id = window_id;
    ev.timestamp_ns = timestamp_ns;
    ev.flags = current_modifier_flags();

    switch (msg) {
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        ev.kind = SLSEventKind::KeyDown;
        ev.key_code = vk_to_mac_keycode(static_cast<std::uint32_t>(wparam));
        return ev;

    case WM_KEYUP:
    case WM_SYSKEYUP:
        ev.kind = SLSEventKind::KeyUp;
        ev.key_code = vk_to_mac_keycode(static_cast<std::uint32_t>(wparam));
        return ev;

    case WM_CHAR:
        ev.kind = SLSEventKind::KeyDown;
        ev.unicode_char = static_cast<std::uint32_t>(wparam);
        return ev;

    case WM_MOUSEMOVE:
        ev.kind = (wparam & MK_LBUTTON) != 0 ? SLSEventKind::MouseDragged : SLSEventKind::MouseMoved;
        ev.x = static_cast<float>(GET_X_LPARAM(lparam));
        ev.y = static_cast<float>(GET_Y_LPARAM(lparam));
        return ev;

    case WM_LBUTTONDOWN:
        ev.kind = SLSEventKind::MouseDown;
        ev.button = 0;
        ev.x = static_cast<float>(GET_X_LPARAM(lparam));
        ev.y = static_cast<float>(GET_Y_LPARAM(lparam));
        return ev;

    case WM_LBUTTONUP:
        ev.kind = SLSEventKind::MouseUp;
        ev.button = 0;
        ev.x = static_cast<float>(GET_X_LPARAM(lparam));
        ev.y = static_cast<float>(GET_Y_LPARAM(lparam));
        return ev;

    case WM_RBUTTONDOWN:
        ev.kind = SLSEventKind::RightMouseDown;
        ev.button = 1;
        ev.x = static_cast<float>(GET_X_LPARAM(lparam));
        ev.y = static_cast<float>(GET_Y_LPARAM(lparam));
        return ev;

    case WM_RBUTTONUP:
        ev.kind = SLSEventKind::RightMouseUp;
        ev.button = 1;
        ev.x = static_cast<float>(GET_X_LPARAM(lparam));
        ev.y = static_cast<float>(GET_Y_LPARAM(lparam));
        return ev;

    case WM_MOUSEWHEEL:
        ev.kind = SLSEventKind::ScrollWheel;
        ev.delta_y = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wparam)) / static_cast<float>(WHEEL_DELTA);
        ev.x = static_cast<float>(GET_X_LPARAM(lparam));
        ev.y = static_cast<float>(GET_Y_LPARAM(lparam));
        return ev;

    case WM_MOUSEHWHEEL:
        ev.kind = SLSEventKind::ScrollWheel;
        ev.delta_x = static_cast<float>(GET_WHEEL_DELTA_WPARAM(wparam)) / static_cast<float>(WHEEL_DELTA);
        ev.x = static_cast<float>(GET_X_LPARAM(lparam));
        ev.y = static_cast<float>(GET_Y_LPARAM(lparam));
        return ev;

    default:
        return std::nullopt;
    }
}

} // namespace winxnu::wm
