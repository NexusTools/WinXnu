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
#include <string>

#include "common/status.h"

namespace winxnu::wm {

struct PasteboardSnapshot {
    std::string utf8_text;
    std::uint64_t change_count = 0;
};

// Bidirectional bridge between Windows Clipboard (CF_UNICODETEXT)
// and macOS NSPasteboard state.
class ClipboardBridge {
public:
    ClipboardBridge() noexcept = default;

    // Reads CF_UNICODETEXT from the Windows clipboard into UTF-8.
    [[nodiscard]] static Result<std::string> read_win32_text(HWND owner = nullptr);

    // Writes UTF-8 text to the Windows clipboard as CF_UNICODETEXT.
    [[nodiscard]] static Status write_win32_text(const std::string& utf8_text, HWND owner = nullptr);

    // Pulls current Windows clipboard text into the internal NSPasteboard mirror.
    [[nodiscard]] Status pull_from_win32(HWND owner = nullptr);

    // Pushes the internal NSPasteboard mirror text to the Windows clipboard.
    [[nodiscard]] Status push_to_win32(HWND owner = nullptr) const;

    // Updates the macOS NSPasteboard mirror directly (and increments change_count).
    void set_pasteboard_text(std::string utf8_text);

    [[nodiscard]] const PasteboardSnapshot& pasteboard() const noexcept { return state_; }

private:
    PasteboardSnapshot state_{};
};

} // namespace winxnu::wm
