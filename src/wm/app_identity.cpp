// SPDX-License-Identifier: GPL-3.0-or-later
#include "wm/app_identity.h"

#include <objbase.h>
#include <propkey.h>
#include <propsys.h>
#include <propvarutil.h>
#include <shobjidl.h>
#include <shlobj.h>

extern "C" HRESULT __stdcall SHGetPropertyStoreForWindow(HWND hwnd, REFIID riid, void** ppv);

#include <algorithm>
#include <fstream>
#include <sstream>

#include "shell_ext/icns_decoder.h"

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

std::string trim_ascii(const std::string& s) {
    const std::size_t first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) {
        return {};
    }
    const std::size_t last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

std::string xml_unescape(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '&') {
            if (s.compare(i, 5, "&amp;") == 0) {
                out.push_back('&');
                i += 4;
                continue;
            }
            if (s.compare(i, 4, "&lt;") == 0) {
                out.push_back('<');
                i += 3;
                continue;
            }
            if (s.compare(i, 4, "&gt;") == 0) {
                out.push_back('>');
                i += 3;
                continue;
            }
            if (s.compare(i, 6, "&quot;") == 0) {
                out.push_back('"');
                i += 5;
                continue;
            }
            if (s.compare(i, 6, "&apos;") == 0) {
                out.push_back('\'');
                i += 5;
                continue;
            }
        }
        out.push_back(s[i]);
    }
    return out;
}

std::string extract_plist_string_value(const std::string& xml, const std::string& key_name) {
    const std::string needle = "<key>" + key_name + "</key>";
    const std::size_t key_pos = xml.find(needle);
    if (key_pos == std::string::npos) {
        return {};
    }
    const std::size_t after_key = key_pos + needle.size();
    const std::size_t str_open = xml.find("<string>", after_key);
    if (str_open == std::string::npos) {
        return {};
    }
    const std::size_t next_key = xml.find("<key>", after_key);
    if (next_key != std::string::npos && next_key < str_open) {
        return {};
    }
    const std::size_t val_start = str_open + 8;
    const std::size_t str_close = xml.find("</string>", val_start);
    if (str_close == std::string::npos) {
        return {};
    }
    return xml_unescape(trim_ascii(xml.substr(val_start, str_close - val_start)));
}

std::string sanitize_filename(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (const char ch : input) {
        const unsigned char u = static_cast<unsigned char>(ch);
        if ((u >= 'a' && u <= 'z') || (u >= 'A' && u <= 'Z') ||
            (u >= '0' && u <= '9') || ch == '.' || ch == '-' || ch == '_') {
            out.push_back(ch);
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? std::string("app") : out;
}

Status set_store_string_prop(IPropertyStore* store, REFPROPERTYKEY key, const std::wstring& value) {
    PROPVARIANT pv;
    PropVariantInit(&pv);
    HRESULT hr = InitPropVariantFromString(value.c_str(), &pv);
    if (FAILED(hr)) {
        return Status::Error(ErrorCode::InternalError, "InitPropVariantFromString failed");
    }
    hr = store->SetValue(key, pv);
    PropVariantClear(&pv);
    if (FAILED(hr)) {
        return Status::Error(ErrorCode::InternalError, "IPropertyStore::SetValue failed");
    }
    return Status::Ok();
}

} // namespace

AppBundleIdentity::~AppBundleIdentity() {
    if (icon_big != nullptr) {
        DestroyIcon(icon_big);
        icon_big = nullptr;
    }
    if (icon_small != nullptr) {
        DestroyIcon(icon_small);
        icon_small = nullptr;
    }
}

AppBundleIdentity::AppBundleIdentity(AppBundleIdentity&& other) noexcept
    : bundle_id(std::move(other.bundle_id)),
      bundle_name(std::move(other.bundle_name)),
      icon_file(std::move(other.icon_file)),
      app_bundle_path(std::move(other.app_bundle_path)),
      icns_path(std::move(other.icns_path)),
      ico_cache_path(std::move(other.ico_cache_path)),
      aumid(std::move(other.aumid)),
      icon_big(other.icon_big),
      icon_small(other.icon_small) {
    other.icon_big = nullptr;
    other.icon_small = nullptr;
}

AppBundleIdentity& AppBundleIdentity::operator=(AppBundleIdentity&& other) noexcept {
    if (this == &other) {
        return *this;
    }
    if (icon_big != nullptr) {
        DestroyIcon(icon_big);
    }
    if (icon_small != nullptr) {
        DestroyIcon(icon_small);
    }
    bundle_id = std::move(other.bundle_id);
    bundle_name = std::move(other.bundle_name);
    icon_file = std::move(other.icon_file);
    app_bundle_path = std::move(other.app_bundle_path);
    icns_path = std::move(other.icns_path);
    ico_cache_path = std::move(other.ico_cache_path);
    aumid = std::move(other.aumid);
    icon_big = other.icon_big;
    icon_small = other.icon_small;
    other.icon_big = nullptr;
    other.icon_small = nullptr;
    return *this;
}

Result<AppBundleIdentity> parse_info_plist_xml(
    const std::string& xml_content,
    const std::filesystem::path& app_bundle_path) {
    if (xml_content.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "Info.plist XML content is empty");
    }

    AppBundleIdentity id;
    id.app_bundle_path = app_bundle_path;
    id.bundle_id = extract_plist_string_value(xml_content, "CFBundleIdentifier");
    id.bundle_name = extract_plist_string_value(xml_content, "CFBundleName");
    if (id.bundle_name.empty()) {
        id.bundle_name = extract_plist_string_value(xml_content, "CFBundleDisplayName");
    }
    id.icon_file = extract_plist_string_value(xml_content, "CFBundleIconFile");

    if (id.bundle_id.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "Info.plist missing CFBundleIdentifier");
    }
    if (id.bundle_name.empty()) {
        id.bundle_name = app_bundle_path.empty()
                             ? id.bundle_id
                             : app_bundle_path.stem().string();
    }

    id.aumid = L"WinXNU.App." + utf8_to_wide(id.bundle_id);

    if (!id.icon_file.empty() && !app_bundle_path.empty()) {
        std::filesystem::path icon_name = id.icon_file;
        if (!icon_name.has_extension()) {
            icon_name += ".icns";
        }
        id.icns_path = app_bundle_path / "Contents" / "Resources" / icon_name;
    }

    return id;
}

Result<AppBundleIdentity> load_app_bundle_identity(
    const std::filesystem::path& app_bundle_path,
    const std::filesystem::path& icon_cache_dir) {
    const std::filesystem::path plist_path = app_bundle_path / "Contents" / "Info.plist";
    std::ifstream in(plist_path, std::ios::binary);
    if (!in.is_open()) {
        return Status::Error(ErrorCode::NotFound, "Failed to open Contents/Info.plist");
    }
    std::ostringstream ss;
    ss << in.rdbuf();

    auto parsed = parse_info_plist_xml(ss.str(), app_bundle_path);
    if (!parsed.ok()) {
        return parsed.status();
    }

    AppBundleIdentity id = std::move(parsed.value());

    if (!id.icns_path.empty() && std::filesystem::exists(id.icns_path)) {
        auto icon_set = shell::parse_icns_file(id.icns_path);
        if (icon_set.ok()) {
            if (auto big = shell::create_hicon_from_icns(icon_set.value(), 32); big.ok()) {
                id.icon_big = big.value();
            }
            if (auto sm_icon = shell::create_hicon_from_icns(icon_set.value(), 16); sm_icon.ok()) {
                id.icon_small = sm_icon.value();
            }
            if (!icon_cache_dir.empty()) {
                std::error_code ec;
                std::filesystem::create_directories(icon_cache_dir, ec);
                const std::filesystem::path ico_path =
                    icon_cache_dir / (sanitize_filename(id.bundle_id) + ".ico");
                if (shell::write_ico_file(icon_set.value(), ico_path).ok()) {
                    id.ico_cache_path = ico_path;
                }
            }
        }
    }

    return id;
}

Status apply_process_aumid(const AppBundleIdentity& identity) {
    if (identity.aumid.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "AppUserModelID is empty");
    }
    const HRESULT hr = SetCurrentProcessExplicitAppUserModelID(identity.aumid.c_str());
    if (FAILED(hr)) {
        return Status::Error(ErrorCode::InternalError, "SetCurrentProcessExplicitAppUserModelID failed");
    }
    return Status::Ok();
}

Status apply_window_identity(
    HWND hwnd,
    const AppBundleIdentity& identity,
    const std::wstring& relaunch_command) {
    if (hwnd == nullptr || !IsWindow(hwnd)) {
        return Status::Error(ErrorCode::InvalidArgument, "Invalid HWND");
    }

    IPropertyStore* store = nullptr;
    HRESULT hr = SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&store));
    if (FAILED(hr) || store == nullptr) {
        return Status::Error(ErrorCode::InternalError, "SHGetPropertyStoreForWindow failed");
    }

    Status status = Status::Ok();
    if (!identity.aumid.empty()) {
        status = set_store_string_prop(store, PKEY_AppUserModel_ID, identity.aumid);
    }
    if (status.ok() && !relaunch_command.empty()) {
        status = set_store_string_prop(store, PKEY_AppUserModel_RelaunchCommand, relaunch_command);
    }
    if (status.ok() && !identity.bundle_name.empty()) {
        status = set_store_string_prop(
            store, PKEY_AppUserModel_RelaunchDisplayNameResource, utf8_to_wide(identity.bundle_name));
    }
    if (status.ok() && !identity.ico_cache_path.empty()) {
        status = set_store_string_prop(
            store, PKEY_AppUserModel_RelaunchIconResource, identity.ico_cache_path.wstring());
    }

    store->Commit();
    store->Release();

    if (identity.icon_big != nullptr) {
        SendMessageW(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(identity.icon_big));
    }
    if (identity.icon_small != nullptr) {
        SendMessageW(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(identity.icon_small));
    }

    return status;
}

} // namespace winxnu::wm
