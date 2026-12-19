#include "shell_ext/start_menu.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <propkey.h>
#include <propsys.h>
#include <propvarutil.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <cwctype>
#include <unordered_set>

namespace winxnu::shell {
namespace {

class ScopedComInit {
public:
    ScopedComInit() noexcept {
        const HRESULT hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        if (SUCCEEDED(hr)) {
            should_uninit_ = true;
            ok_ = true;
        } else if (hr == RPC_E_CHANGED_MODE) {
            // COM already initialized on this thread with a different apartment model.
            should_uninit_ = false;
            ok_ = true;
        }
    }

    ~ScopedComInit() noexcept {
        if (should_uninit_) {
            ::CoUninitialize();
        }
    }

    ScopedComInit(const ScopedComInit&) = delete;
    ScopedComInit& operator=(const ScopedComInit&) = delete;

    [[nodiscard]] bool ok() const noexcept { return ok_; }

private:
    bool should_uninit_ = false;
    bool ok_ = false;
};

template <typename T>
class ComPtr {
public:
    ComPtr() noexcept = default;
    ~ComPtr() noexcept { reset(); }

    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;

    void reset(T* p = nullptr) noexcept {
        if (ptr_ != nullptr) {
            ptr_->Release();
        }
        ptr_ = p;
    }

    [[nodiscard]] T** put() noexcept {
        reset();
        return &ptr_;
    }

    [[nodiscard]] T* get() const noexcept { return ptr_; }
    [[nodiscard]] T* operator->() const noexcept { return ptr_; }
    [[nodiscard]] explicit operator bool() const noexcept { return ptr_ != nullptr; }

private:
    T* ptr_ = nullptr;
};

std::wstring utf8_to_wide(std::string_view text) {
    if (text.empty()) {
        return {};
    }
    const int needed = ::MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    ::MultiByteToWideChar(
        CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), needed);
    return out;
}

std::wstring to_lower_copy(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](wchar_t ch) { return static_cast<wchar_t>(std::towlower(ch)); });
    return s;
}

std::wstring sanitize_shortcut_stem(const StartMenuAppEntry& entry) {
    std::wstring name = entry.display_name;
    if (name.empty()) {
        name = utf8_to_wide(entry.bundle_id);
    }
    if (name.empty()) {
        name = L"WinXNUApp";
    }
    for (wchar_t& ch : name) {
        switch (ch) {
            case L'\\':
            case L'/':
            case L':':
            case L'*':
            case L'?':
            case L'"':
            case L'<':
            case L'>':
            case L'|':
                ch = L'_';
                break;
            default:
                break;
        }
    }
    return name;
}

Status create_or_update_shortcut(const std::filesystem::path& winxnu_exe_path,
                                 const std::filesystem::path& lnk_path,
                                 const StartMenuAppEntry& entry) {
    ComPtr<IShellLinkW> shell_link;
    HRESULT hr = ::CoCreateInstance(
        CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
        IID_IShellLinkW, reinterpret_cast<void**>(shell_link.put()));
    if (FAILED(hr) || !shell_link) {
        return Status::Error(ErrorCode::OsError, "CoCreateInstance(CLSID_ShellLink) failed",
                             static_cast<std::uint32_t>(hr));
    }

    const bool use_override = !entry.target_exe_override.empty();
    const std::filesystem::path target_exe = use_override ? entry.target_exe_override : winxnu_exe_path;
    const std::wstring exe_w = target_exe.wstring();
    const std::wstring args_w = use_override
                                    ? entry.custom_args
                                    : (L"run \"" + utf8_to_wide(entry.darwin_app_path) + L"\"");
    const std::wstring desc_w = entry.display_name.empty()
                                    ? utf8_to_wide(entry.bundle_id)
                                    : entry.display_name;

    hr = shell_link->SetPath(exe_w.c_str());
    if (FAILED(hr)) {
        return Status::Error(ErrorCode::OsError, "IShellLinkW::SetPath failed",
                             static_cast<std::uint32_t>(hr));
    }
    hr = shell_link->SetArguments(args_w.c_str());
    if (FAILED(hr)) {
        return Status::Error(ErrorCode::OsError, "IShellLinkW::SetArguments failed",
                             static_cast<std::uint32_t>(hr));
    }
    hr = shell_link->SetDescription(desc_w.c_str());
    if (FAILED(hr)) {
        return Status::Error(ErrorCode::OsError, "IShellLinkW::SetDescription failed",
                             static_cast<std::uint32_t>(hr));
    }
    if (target_exe.has_parent_path()) {
        const std::wstring work_dir = target_exe.parent_path().wstring();
        shell_link->SetWorkingDirectory(work_dir.c_str());
    }
    if (!entry.icon_path.empty()) {
        const std::wstring icon_w = entry.icon_path.wstring();
        hr = shell_link->SetIconLocation(icon_w.c_str(), 0);
        if (FAILED(hr)) {
            return Status::Error(ErrorCode::OsError, "IShellLinkW::SetIconLocation failed",
                                 static_cast<std::uint32_t>(hr));
        }
    }

    ComPtr<IPropertyStore> prop_store;
    hr = shell_link->QueryInterface(
        IID_IPropertyStore, reinterpret_cast<void**>(prop_store.put()));
    if (SUCCEEDED(hr) && prop_store) {
        const std::wstring aumid = L"WinXNU.App." + utf8_to_wide(entry.bundle_id);
        PROPVARIANT pv;
        PropVariantInit(&pv);
        hr = ::InitPropVariantFromString(aumid.c_str(), &pv);
        if (SUCCEEDED(hr)) {
            hr = prop_store->SetValue(PKEY_AppUserModel_ID, pv);
            ::PropVariantClear(&pv);
            if (FAILED(hr)) {
                return Status::Error(ErrorCode::OsError,
                                     "IPropertyStore::SetValue(PKEY_AppUserModel_ID) failed",
                                     static_cast<std::uint32_t>(hr));
            }
            hr = prop_store->Commit();
            if (FAILED(hr)) {
                return Status::Error(ErrorCode::OsError, "IPropertyStore::Commit failed",
                                     static_cast<std::uint32_t>(hr));
            }
        }
    }

    ComPtr<IPersistFile> persist_file;
    hr = shell_link->QueryInterface(
        IID_IPersistFile, reinterpret_cast<void**>(persist_file.put()));
    if (FAILED(hr) || !persist_file) {
        return Status::Error(ErrorCode::OsError, "QueryInterface(IPersistFile) failed",
                             static_cast<std::uint32_t>(hr));
    }

    const std::wstring lnk_w = lnk_path.wstring();
    hr = persist_file->Save(lnk_w.c_str(), TRUE);
    if (FAILED(hr)) {
        return Status::Error(ErrorCode::OsError, "IPersistFile::Save failed",
                             static_cast<std::uint32_t>(hr));
    }
    return Status::Ok();
}

} // namespace

Result<std::filesystem::path> default_start_menu_dir() {
    PWSTR raw_path = nullptr;
    const HRESULT hr = ::SHGetKnownFolderPath(FOLDERID_Programs, 0, nullptr, &raw_path);
    if (FAILED(hr) || raw_path == nullptr) {
        return Status::Error(ErrorCode::OsError, "SHGetKnownFolderPath(FOLDERID_Programs) failed",
                             static_cast<std::uint32_t>(hr));
    }
    std::filesystem::path dir(raw_path);
    ::CoTaskMemFree(raw_path);
    dir /= L"WinXnu";
    return dir;
}

bool is_supported_app_path(std::string_view darwin_app_path) noexcept {
    if (!darwin_app_path.ends_with(".app")) {
        return false;
    }
    if (darwin_app_path == "/System/Library/CoreServices/Finder.app") {
        return true;
    }
    constexpr std::string_view kPrefixes[] = {
        "/System/Applications/Utilities/",
        "/System/Applications/",
        "/Applications/",
        "~/Applications/",
    };
    for (const std::string_view prefix : kPrefixes) {
        if (darwin_app_path.starts_with(prefix) && darwin_app_path.size() > prefix.size() + 4) {
            return true;
        }
    }
    return false;
}

StartMenuManager::StartMenuManager(
    std::filesystem::path winxnu_exe_path,
    std::optional<std::filesystem::path> start_menu_dir_override)
    : winxnu_exe_path_(std::move(winxnu_exe_path)),
      dir_override_(std::move(start_menu_dir_override)) {}

Result<std::filesystem::path> StartMenuManager::resolve_dir() const {
    if (dir_override_.has_value()) {
        return *dir_override_;
    }
    return default_start_menu_dir();
}

Status StartMenuManager::sync_apps(const std::vector<StartMenuAppEntry>& apps) const {
    auto dir_res = resolve_dir();
    if (!dir_res) {
        return dir_res.status();
    }
    const std::filesystem::path& dir = *dir_res;

    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        return Status::Error(ErrorCode::IoError, "Failed to create Start Menu directory",
                             static_cast<std::uint32_t>(ec.value()));
    }

    ScopedComInit com;
    if (!com.ok()) {
        return Status::Error(ErrorCode::OsError, "CoInitializeEx failed");
    }

    std::unordered_set<std::wstring> expected_files;
    for (const auto& entry : apps) {
        if (entry.bundle_id.empty()) {
            continue;
        }
        if (entry.target_exe_override.empty() && !is_supported_app_path(entry.darwin_app_path)) {
            continue;
        }
        const std::wstring filename = sanitize_shortcut_stem(entry) + L".lnk";
        expected_files.insert(to_lower_copy(filename));

        const std::filesystem::path lnk_path = dir / filename;
        Status st = create_or_update_shortcut(winxnu_exe_path_, lnk_path, entry);
        if (!st) {
            return st;
        }
    }

    // Prune removed shortcuts.
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) {
            continue;
        }
        const auto ext = to_lower_copy(it->path().extension().wstring());
        if (ext != L".lnk") {
            continue;
        }
        const auto name_lower = to_lower_copy(it->path().filename().wstring());
        if (expected_files.find(name_lower) == expected_files.end()) {
            std::filesystem::remove(it->path(), ec);
            if (ec) {
                return Status::Error(ErrorCode::IoError, "Failed to prune stale shortcut",
                                     static_cast<std::uint32_t>(ec.value()));
            }
        }
    }

    return Status::Ok();
}

Result<std::vector<std::filesystem::path>> StartMenuManager::list_shortcuts() const {
    auto dir_res = resolve_dir();
    if (!dir_res) {
        return dir_res.status();
    }
    const std::filesystem::path& dir = *dir_res;
    std::vector<std::filesystem::path> results;

    std::error_code ec;
    if (!std::filesystem::exists(dir, ec)) {
        return results;
    }
    for (std::filesystem::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->is_regular_file(ec) && to_lower_copy(it->path().extension().wstring()) == L".lnk") {
            results.push_back(it->path());
        }
    }
    std::sort(results.begin(), results.end());
    return results;
}

Status StartMenuManager::remove_all() const {
    auto dir_res = resolve_dir();
    if (!dir_res) {
        return dir_res.status();
    }
    std::error_code ec;
    if (!std::filesystem::exists(*dir_res, ec)) {
        return Status::Ok();
    }
    std::filesystem::remove_all(*dir_res, ec);
    if (ec) {
        return Status::Error(ErrorCode::IoError, "Failed to remove Start Menu directory",
                             static_cast<std::uint32_t>(ec.value()));
    }
    return Status::Ok();
}

} // namespace winxnu::shell
