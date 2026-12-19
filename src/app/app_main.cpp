#include "app/manager_window.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shobjidl.h>

#include <cstdlib>
#include <filesystem>
#include <string>

#pragma comment(linker, "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

namespace {

std::filesystem::path get_module_dir() {
    wchar_t buf[MAX_PATH] = {};
    const DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (len == 0) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(buf).parent_path();
}

} // namespace

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    (void)SetCurrentProcessExplicitAppUserModelID(L"WinXNU.App.org.winxnu.settings");
    const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    winxnu::app::ManagerWindowOptions opts;
    const std::filesystem::path exe_dir = get_module_dir();
    opts.winxnu_exe_path = exe_dir / "winxnu.exe";
    opts.winxnu_app_exe_path = exe_dir / "winxnu-app.exe";

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv != nullptr) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg(argv[i]);
            if (arg == L"--settings" && i + 1 < argc) {
                opts.settings_path_override = std::filesystem::path(argv[++i]);
            } else if (arg == L"--tab" && i + 1 < argc) {
                const int tab = _wtoi(argv[++i]);
                if (tab >= 0 && tab <= 3) {
                    opts.initial_tab = tab;
                }
            } else if (arg == L"--theme" && i + 1 < argc) {
                const std::wstring theme(argv[++i]);
                if (theme == L"dark") {
                    opts.theme = winxnu::app::ThemeMode::Dark;
                } else if (theme == L"light") {
                    opts.theme = winxnu::app::ThemeMode::Light;
                } else {
                    opts.theme = winxnu::app::ThemeMode::System;
                }
            }
        }
        LocalFree(argv);
    }

    winxnu::app::WinXnuManagerWindow window;
    const auto st = window.create(opts);
    if (!st.ok()) {
        MessageBoxA(nullptr, st.message.c_str(), "WinXNU Manager Error", MB_OK | MB_ICONERROR);
        if (SUCCEEDED(com_hr)) {
            CoUninitialize();
        }
        return 1;
    }

    const int rc = window.run_message_loop();
    window.destroy();

    if (SUCCEEDED(com_hr)) {
        CoUninitialize();
    }
    return rc;
}
