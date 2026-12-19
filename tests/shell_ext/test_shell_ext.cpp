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

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "shell_ext/dmg_assoc.h"
#include "shell_ext/icns_decoder.h"
#include "shell_ext/start_menu.h"
#include "test_harness.h"

namespace {

void append_be32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
}

void append_chunk(std::vector<std::uint8_t>& out, const char tag[4],
                  const std::vector<std::uint8_t>& payload) {
    out.push_back(static_cast<std::uint8_t>(tag[0]));
    out.push_back(static_cast<std::uint8_t>(tag[1]));
    out.push_back(static_cast<std::uint8_t>(tag[2]));
    out.push_back(static_cast<std::uint8_t>(tag[3]));
    append_be32(out, static_cast<std::uint32_t>(8 + payload.size()));
    out.insert(out.end(), payload.begin(), payload.end());
}

std::vector<std::uint8_t> make_synthetic_icns() {
    // 16x16 uncompressed planar RGB + mask (is32 + s8mk)
    std::vector<std::uint8_t> rgb16(16 * 16 * 3, 0x33);
    std::vector<std::uint8_t> mask16(16 * 16, 0xFF);
    mask16[0] = 0x00;

    // 32x32 uncompressed planar RGB + mask (il32 + l8mk)
    std::vector<std::uint8_t> rgb32(32 * 32 * 3, 0xAA);
    std::vector<std::uint8_t> mask32(32 * 32, 0xFF);

    std::vector<std::uint8_t> body;
    append_chunk(body, "is32", rgb16);
    append_chunk(body, "s8mk", mask16);
    append_chunk(body, "il32", rgb32);
    append_chunk(body, "l8mk", mask32);

    std::vector<std::uint8_t> icns;
    icns.push_back('i');
    icns.push_back('c');
    icns.push_back('n');
    icns.push_back('s');
    append_be32(icns, static_cast<std::uint32_t>(8 + body.size()));
    icns.insert(icns.end(), body.begin(), body.end());
    return icns;
}

std::filesystem::path make_temp_dir(const wchar_t* tag) {
    const std::filesystem::path dir =
        std::filesystem::temp_directory_path() /
        (std::wstring(tag) + L"_" + std::to_wstring(::GetCurrentProcessId()));
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

struct ReadLnkInfo {
    std::wstring target_path;
    std::wstring args;
    std::wstring icon_path;
    int icon_index = -1;
    std::wstring aumid;
};

bool read_shortcut(const std::filesystem::path& lnk_path, ReadLnkInfo& out) {
    HRESULT hr = ::CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool need_uninit = SUCCEEDED(hr);

    IShellLinkW* sl = nullptr;
    hr = ::CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                            IID_IShellLinkW, reinterpret_cast<void**>(&sl));
    if (FAILED(hr) || sl == nullptr) {
        if (need_uninit) ::CoUninitialize();
        return false;
    }

    IPersistFile* pf = nullptr;
    hr = sl->QueryInterface(IID_IPersistFile, reinterpret_cast<void**>(&pf));
    if (FAILED(hr) || pf == nullptr) {
        sl->Release();
        if (need_uninit) ::CoUninitialize();
        return false;
    }

    hr = pf->Load(lnk_path.wstring().c_str(), STGM_READ);
    pf->Release();
    if (FAILED(hr)) {
        sl->Release();
        if (need_uninit) ::CoUninitialize();
        return false;
    }

    wchar_t buf[MAX_PATH * 2]{};
    WIN32_FIND_DATAW fd{};
    if (SUCCEEDED(sl->GetPath(buf, static_cast<int>(MAX_PATH * 2), &fd, SLGP_RAWPATH))) {
        out.target_path = buf;
    }
    buf[0] = L'\0';
    if (SUCCEEDED(sl->GetArguments(buf, static_cast<int>(MAX_PATH * 2)))) {
        out.args = buf;
    }
    buf[0] = L'\0';
    int icon_idx = -1;
    if (SUCCEEDED(sl->GetIconLocation(buf, static_cast<int>(MAX_PATH * 2), &icon_idx))) {
        out.icon_path = buf;
        out.icon_index = icon_idx;
    }

    IPropertyStore* ps = nullptr;
    if (SUCCEEDED(sl->QueryInterface(IID_IPropertyStore, reinterpret_cast<void**>(&ps))) && ps) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(ps->GetValue(PKEY_AppUserModel_ID, &pv))) {
            wchar_t aumid_buf[256]{};
            if (SUCCEEDED(::PropVariantToString(pv, aumid_buf, 256))) {
                out.aumid = aumid_buf;
            }
            ::PropVariantClear(&pv);
        }
        ps->Release();
    }

    sl->Release();
    if (need_uninit) ::CoUninitialize();
    return true;
}

std::wstring query_hkcu_default(const std::wstring& subkey) {
    HKEY key = nullptr;
    if (::RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return {};
    }
    wchar_t buf[512]{};
    DWORD type = 0;
    DWORD size = sizeof(buf);
    const LSTATUS st = ::RegQueryValueExW(key, nullptr, nullptr, &type,
                                          reinterpret_cast<BYTE*>(buf), &size);
    ::RegCloseKey(key);
    if (st != ERROR_SUCCESS || type != REG_SZ) {
        return {};
    }
    return buf;
}

} // namespace

WINXNU_TEST(icns_decode_write_ico_and_hicon) {
    const auto icns_bytes = make_synthetic_icns();
    auto parsed = winxnu::shell::parse_icns(icns_bytes);
    REQUIRE(parsed.ok());
    CHECK_EQ(parsed->entries.size(), std::size_t{2});
    CHECK_EQ(parsed->entries[0].size, 16u);
    CHECK_EQ(parsed->entries[1].size, 32u);

    auto ico_bytes = winxnu::shell::encode_ico(*parsed);
    REQUIRE(ico_bytes.ok());
    REQUIRE(ico_bytes->size() > 6 + 32);
    CHECK_EQ((*ico_bytes)[2], std::uint8_t{1}); // idType = 1 (icon)
    CHECK_EQ((*ico_bytes)[4], std::uint8_t{2}); // idCount = 2

    const auto tmp_dir = make_temp_dir(L"winxnu_test_icns");
    const auto ico_path = tmp_dir / L"app.ico";
    CHECK(winxnu::shell::write_ico_file(*parsed, ico_path).ok());
    CHECK(std::filesystem::exists(ico_path));

    auto hicon_res = winxnu::shell::create_hicon_from_icns(*parsed, 32);
    REQUIRE(hicon_res.ok());
    CHECK(*hicon_res != nullptr);
    ::DestroyIcon(*hicon_res);

    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
}

WINXNU_TEST(start_menu_sync_and_prune_hermetic) {
    const auto tmp_dir = make_temp_dir(L"winxnu_test_startmenu");
    const auto fake_exe = tmp_dir / L"winxnu.exe";
    const auto fake_ico = tmp_dir / L"app.ico";
    {
        std::ofstream f(fake_exe, std::ios::binary);
        f << "exe";
    }
    {
        const auto icns = winxnu::shell::parse_icns(make_synthetic_icns());
        REQUIRE(icns.ok());
        REQUIRE(winxnu::shell::write_ico_file(*icns, fake_ico).ok());
    }

    const auto menu_dir = tmp_dir / L"WinXnu";
    winxnu::shell::StartMenuManager mgr(fake_exe, menu_dir);

    CHECK(winxnu::shell::is_supported_app_path("/System/Library/CoreServices/Finder.app"));
    CHECK(winxnu::shell::is_supported_app_path("/System/Applications/Calculator.app"));
    CHECK(winxnu::shell::is_supported_app_path("/System/Applications/Utilities/Terminal.app"));
    CHECK(winxnu::shell::is_supported_app_path("/Applications/TextEdit.app"));
    CHECK(winxnu::shell::is_supported_app_path("~/Applications/MyTool.app"));
    CHECK(!winxnu::shell::is_supported_app_path("/tmp/Random.app"));

    std::vector<winxnu::shell::StartMenuAppEntry> apps = {
        {"com.apple.finder", L"Finder", "/System/Library/CoreServices/Finder.app", fake_ico},
        {"com.apple.calculator", L"Calculator", "/System/Applications/Calculator.app", fake_ico},
        {"com.apple.TextEdit", L"TextEdit", "/System/Applications/TextEdit.app", fake_ico},
    };
    REQUIRE(mgr.sync_apps(apps).ok());

    auto listed = mgr.list_shortcuts();
    REQUIRE(listed.ok());
    CHECK_EQ(listed->size(), std::size_t{3});

    ReadLnkInfo finder_info{};
    REQUIRE(read_shortcut(menu_dir / L"Finder.lnk", finder_info));
    CHECK_EQ(finder_info.args, std::wstring(L"run \"/System/Library/CoreServices/Finder.app\""));
    CHECK_EQ(finder_info.aumid, std::wstring(L"WinXNU.App.com.apple.finder"));
    CHECK_EQ(finder_info.icon_index, 0);
    CHECK(!finder_info.target_path.empty());
    CHECK(!finder_info.icon_path.empty());

    // Prune TextEdit.app
    apps.pop_back();
    REQUIRE(mgr.sync_apps(apps).ok());
    auto listed_after = mgr.list_shortcuts();
    REQUIRE(listed_after.ok());
    CHECK_EQ(listed_after->size(), std::size_t{2});
    CHECK(!std::filesystem::exists(menu_dir / L"TextEdit.lnk"));

    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
}

WINXNU_TEST(start_menu_native_exe_override_shortcut) {
    const auto tmp_dir = make_temp_dir(L"winxnu_test_startmenu_native");
    const auto fake_exe = tmp_dir / L"winxnu.exe";
    const auto fake_app_exe = tmp_dir / L"winxnu-app.exe";
    {
        std::ofstream f(fake_exe, std::ios::binary);
        f << "exe";
    }
    {
        std::ofstream f(fake_app_exe, std::ios::binary);
        f << "app";
    }

    const auto menu_dir = tmp_dir / L"WinXnu";
    winxnu::shell::StartMenuManager mgr(fake_exe, menu_dir);

    std::vector<winxnu::shell::StartMenuAppEntry> apps = {
        {"com.apple.finder", L"Finder", "/System/Library/CoreServices/Finder.app", {}, {}, L""},
        {"org.winxnu.settings", L"WinXNU Settings", "", {}, fake_app_exe, L"--settings"},
    };
    REQUIRE(mgr.sync_apps(apps).ok());

    auto listed = mgr.list_shortcuts();
    REQUIRE(listed.ok());
    CHECK_EQ(listed->size(), std::size_t{2});

    ReadLnkInfo settings_info{};
    REQUIRE(read_shortcut(menu_dir / L"WinXNU Settings.lnk", settings_info));
    CHECK_EQ(settings_info.aumid, std::wstring(L"WinXNU.App.org.winxnu.settings"));
    CHECK_EQ(settings_info.args, std::wstring(L"--settings"));
    CHECK(!settings_info.target_path.empty());

    std::error_code ec;
    std::filesystem::remove_all(tmp_dir, ec);
}

WINXNU_TEST(dmg_assoc_register_query_unregister_hermetic) {
    const std::wstring test_root =
        L"Software\\WinXNU_Test_DmgAssoc_" + std::to_wstring(::GetCurrentProcessId());
    const std::filesystem::path fake_exe = L"winxnu.exe";

    // Clean start.
    ::RegDeleteTreeW(HKEY_CURRENT_USER, test_root.c_str());

    winxnu::shell::DmgAssocOptions opts;
    opts.winxnu_exe_path = fake_exe;
    opts.classes_root_subkey = test_root;
    opts.notify_shell = false;

    auto before = winxnu::shell::is_dmg_handler_registered(test_root);
    REQUIRE(before.ok());
    CHECK(!*before);

    REQUIRE(winxnu::shell::register_dmg_handler(opts).ok());

    auto after = winxnu::shell::is_dmg_handler_registered(test_root);
    REQUIRE(after.ok());
    CHECK(*after);

    CHECK_EQ(query_hkcu_default(test_root + L"\\.dmg"), std::wstring(L"WinXNU.DiskImage"));
    CHECK_EQ(query_hkcu_default(test_root + L"\\WinXNU.DiskImage\\shell\\mount"),
             std::wstring(L"Mount in WinXNU"));
    CHECK_EQ(query_hkcu_default(test_root + L"\\WinXNU.DiskImage\\shell\\unmount"),
             std::wstring(L"Unmount from WinXNU"));
    CHECK_EQ(query_hkcu_default(test_root + L"\\WinXNU.DiskImage\\shell\\install"),
             std::wstring(L"Install App(s) from Disk Image..."));

    REQUIRE(winxnu::shell::unregister_dmg_handler(test_root, false).ok());

    auto final_state = winxnu::shell::is_dmg_handler_registered(test_root);
    REQUIRE(final_state.ok());
    CHECK(!*final_state);

    ::RegDeleteTreeW(HKEY_CURRENT_USER, test_root.c_str());
}
