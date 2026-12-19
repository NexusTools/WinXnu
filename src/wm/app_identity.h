// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <filesystem>
#include <string>

#include "common/status.h"
#include "wm/wm_protocol.h"

namespace winxnu::wm {

struct AppBundleIdentity {
    std::string bundle_id;
    std::string bundle_name;
    std::string icon_file;
    std::filesystem::path app_bundle_path;
    std::filesystem::path icns_path;
    std::filesystem::path ico_cache_path;
    std::wstring aumid;
    HICON icon_big = nullptr;
    HICON icon_small = nullptr;

    AppBundleIdentity() = default;
    ~AppBundleIdentity();

    AppBundleIdentity(const AppBundleIdentity&) = delete;
    AppBundleIdentity& operator=(const AppBundleIdentity&) = delete;
    AppBundleIdentity(AppBundleIdentity&& other) noexcept;
    AppBundleIdentity& operator=(AppBundleIdentity&& other) noexcept;
};

// Parses an XML Info.plist text buffer for CFBundleIdentifier, CFBundleName,
// CFBundleDisplayName (fallback for name), and CFBundleIconFile.
[[nodiscard]] Result<AppBundleIdentity> parse_info_plist_xml(
    const std::string& xml_content,
    const std::filesystem::path& app_bundle_path = {});

// Loads identity from <app_bundle_path>/Contents/Info.plist, decodes the .icns
// icon (if present) into an .ico file and big/small HICONs, and builds the
// Windows AppUserModelID ("WinXNU.App.<bundle_id>").
[[nodiscard]] Result<AppBundleIdentity> load_app_bundle_identity(
    const std::filesystem::path& app_bundle_path,
    const std::filesystem::path& icon_cache_dir = {});

// Calls SetCurrentProcessExplicitAppUserModelID("WinXNU.App.<bundle_id>").
[[nodiscard]] Status apply_process_aumid(const AppBundleIdentity& identity);

// Configures per-window taskbar identity via SHGetPropertyStoreForWindow
// (PKEY_AppUserModel_ID, RelaunchCommand, RelaunchDisplayNameResource,
// RelaunchIconResource) and sends WM_SETICON(ICON_BIG / ICON_SMALL).
[[nodiscard]] Status apply_window_identity(
    HWND hwnd,
    const AppBundleIdentity& identity,
    const std::wstring& relaunch_command = {});

} // namespace winxnu::wm
