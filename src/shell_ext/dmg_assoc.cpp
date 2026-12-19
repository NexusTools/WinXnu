#include "shell_ext/dmg_assoc.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>

namespace winxnu::shell {
namespace {

constexpr const wchar_t* kProgId = L"WinXNU.DiskImage";
constexpr const wchar_t* kExtKey = L".dmg";

Status set_reg_default_string(const std::wstring& subkey, const std::wstring& value) {
    HKEY key = nullptr;
    DWORD disp = 0;
    const LSTATUS create_st = ::RegCreateKeyExW(
        HKEY_CURRENT_USER, subkey.c_str(), 0, nullptr,
        REG_OPTION_NON_VOLATILE, KEY_SET_VALUE, nullptr, &key, &disp);
    if (create_st != ERROR_SUCCESS) {
        return Status::Error(ErrorCode::OsError, "RegCreateKeyExW failed",
                             static_cast<std::uint32_t>(create_st));
    }
    const DWORD byte_count = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    const LSTATUS set_st = ::RegSetValueExW(
        key, nullptr, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(value.c_str()), byte_count);
    ::RegCloseKey(key);
    if (set_st != ERROR_SUCCESS) {
        return Status::Error(ErrorCode::OsError, "RegSetValueExW failed",
                             static_cast<std::uint32_t>(set_st));
    }
    return Status::Ok();
}

std::wstring join_key(const std::wstring& root, const wchar_t* leaf) {
    if (root.empty()) {
        return leaf;
    }
    if (root.back() == L'\\') {
        return root + leaf;
    }
    return root + L"\\" + leaf;
}

Status register_verb(const std::wstring& progid_key,
                     const wchar_t* verb_name,
                     const wchar_t* display_label,
                     const std::wstring& command) {
    const std::wstring verb_key = join_key(progid_key, (std::wstring(L"shell\\") + verb_name).c_str());
    Status st = set_reg_default_string(verb_key, display_label);
    if (!st) {
        return st;
    }
    return set_reg_default_string(join_key(verb_key, L"command"), command);
}

} // namespace

Status register_dmg_handler(const DmgAssocOptions& options) {
    if (options.winxnu_exe_path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "winxnu_exe_path is empty");
    }
    if (options.classes_root_subkey.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "classes_root_subkey is empty");
    }

    const std::wstring exe = options.winxnu_exe_path.wstring();
    const std::wstring ext_key = join_key(options.classes_root_subkey, kExtKey);
    const std::wstring progid_key = join_key(options.classes_root_subkey, kProgId);

    Status st = set_reg_default_string(ext_key, kProgId);
    if (!st) {
        return st;
    }

    st = set_reg_default_string(progid_key, L"macOS Disk Image");
    if (!st) {
        return st;
    }

    st = set_reg_default_string(join_key(progid_key, L"DefaultIcon"),
                                L"\"" + exe + L"\",0");
    if (!st) {
        return st;
    }

    st = set_reg_default_string(join_key(progid_key, L"shell"), L"mount");
    if (!st) {
        return st;
    }

    st = register_verb(progid_key, L"mount", L"Mount in WinXNU",
                       L"\"" + exe + L"\" mount \"%1\"");
    if (!st) {
        return st;
    }

    st = register_verb(progid_key, L"unmount", L"Unmount from WinXNU",
                       L"\"" + exe + L"\" unmount \"%1\"");
    if (!st) {
        return st;
    }

    st = register_verb(progid_key, L"install", L"Install App(s) from Disk Image...",
                       L"\"" + exe + L"\" install-dmg \"%1\"");
    if (!st) {
        return st;
    }

    if (options.notify_shell) {
        ::SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }
    return Status::Ok();
}

Result<bool> is_dmg_handler_registered(const std::wstring& classes_root_subkey) {
    const std::wstring ext_key = join_key(classes_root_subkey, kExtKey);
    HKEY key = nullptr;
    const LSTATUS open_st = ::RegOpenKeyExW(
        HKEY_CURRENT_USER, ext_key.c_str(), 0, KEY_QUERY_VALUE, &key);
    if (open_st == ERROR_FILE_NOT_FOUND) {
        return false;
    }
    if (open_st != ERROR_SUCCESS) {
        return Status::Error(ErrorCode::OsError, "RegOpenKeyExW failed",
                             static_cast<std::uint32_t>(open_st));
    }

    wchar_t buffer[128]{};
    DWORD type = 0;
    DWORD size = sizeof(buffer);
    const LSTATUS query_st = ::RegQueryValueExW(
        key, nullptr, nullptr, &type, reinterpret_cast<BYTE*>(buffer), &size);
    ::RegCloseKey(key);

    if (query_st == ERROR_FILE_NOT_FOUND) {
        return false;
    }
    if (query_st != ERROR_SUCCESS) {
        return Status::Error(ErrorCode::OsError, "RegQueryValueExW failed",
                             static_cast<std::uint32_t>(query_st));
    }
    return type == REG_SZ && std::wstring(buffer) == kProgId;
}

Status unregister_dmg_handler(const std::wstring& classes_root_subkey, bool notify_shell) {
    const std::wstring ext_key = join_key(classes_root_subkey, kExtKey);
    const std::wstring progid_key = join_key(classes_root_subkey, kProgId);

    const LSTATUS del_ext = ::RegDeleteTreeW(HKEY_CURRENT_USER, ext_key.c_str());
    if (del_ext != ERROR_SUCCESS && del_ext != ERROR_FILE_NOT_FOUND) {
        return Status::Error(ErrorCode::OsError, "RegDeleteTreeW(.dmg) failed",
                             static_cast<std::uint32_t>(del_ext));
    }

    const LSTATUS del_progid = ::RegDeleteTreeW(HKEY_CURRENT_USER, progid_key.c_str());
    if (del_progid != ERROR_SUCCESS && del_progid != ERROR_FILE_NOT_FOUND) {
        return Status::Error(ErrorCode::OsError, "RegDeleteTreeW(WinXNU.DiskImage) failed",
                             static_cast<std::uint32_t>(del_progid));
    }

    if (notify_shell) {
        ::SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    }
    return Status::Ok();
}

} // namespace winxnu::shell
