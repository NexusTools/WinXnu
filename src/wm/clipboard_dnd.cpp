// SPDX-License-Identifier: GPL-3.0-or-later
#include "wm/clipboard_dnd.h"

#include <cstring>

namespace winxnu::wm {
namespace {

std::wstring utf8_to_wide(const std::string& utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(const wchar_t* wide) {
    if (wide == nullptr || wide[0] == L'\0') {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (needed <= 1) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), needed, nullptr, nullptr);
    return out;
}

} // namespace

Result<std::string> ClipboardBridge::read_win32_text(HWND owner) {
    if (!OpenClipboard(owner)) {
        return Status::Error(ErrorCode::InternalError, "OpenClipboard failed");
    }

    std::string result;
    if (IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        HANDLE data = GetClipboardData(CF_UNICODETEXT);
        if (data != nullptr) {
            const auto* text = static_cast<const wchar_t*>(GlobalLock(data));
            if (text != nullptr) {
                result = wide_to_utf8(text);
                GlobalUnlock(data);
            }
        }
    }

    CloseClipboard();
    return result;
}

Status ClipboardBridge::write_win32_text(const std::string& utf8_text, HWND owner) {
    if (!OpenClipboard(owner)) {
        return Status::Error(ErrorCode::InternalError, "OpenClipboard failed");
    }

    if (!EmptyClipboard()) {
        CloseClipboard();
        return Status::Error(ErrorCode::InternalError, "EmptyClipboard failed");
    }

    const std::wstring wide = utf8_to_wide(utf8_text);
    const std::size_t bytes = (wide.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (mem == nullptr) {
        CloseClipboard();
        return Status::Error(ErrorCode::InternalError, "GlobalAlloc failed");
    }

    void* dst = GlobalLock(mem);
    if (dst == nullptr) {
        GlobalFree(mem);
        CloseClipboard();
        return Status::Error(ErrorCode::InternalError, "GlobalLock failed");
    }

    std::memcpy(dst, wide.c_str(), bytes);
    GlobalUnlock(mem);

    if (SetClipboardData(CF_UNICODETEXT, mem) == nullptr) {
        GlobalFree(mem);
        CloseClipboard();
        return Status::Error(ErrorCode::InternalError, "SetClipboardData failed");
    }

    // Clipboard owns mem on success.
    CloseClipboard();
    return Status::Ok();
}

Status ClipboardBridge::pull_from_win32(HWND owner) {
    auto text = read_win32_text(owner);
    if (!text.ok()) {
        return text.status();
    }
    if (text.value() != state_.utf8_text) {
        state_.utf8_text = std::move(text.value());
        ++state_.change_count;
    }
    return Status::Ok();
}

Status ClipboardBridge::push_to_win32(HWND owner) const {
    return write_win32_text(state_.utf8_text, owner);
}

void ClipboardBridge::set_pasteboard_text(std::string utf8_text) {
    state_.utf8_text = std::move(utf8_text);
    ++state_.change_count;
}

} // namespace winxnu::wm
