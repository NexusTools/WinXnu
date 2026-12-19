#include "installer/wizard_win32.h"

#include "installer/root_config.h"

#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>

#include <string>

namespace winxnu::installer {

namespace {

constexpr int kIdDiscEdit = 101;
constexpr int kIdDiscBrowse = 102;
constexpr int kIdApfsEdit = 103;
constexpr int kIdApfsBrowse = 104;
constexpr int kIdDmgCheck = 105;
constexpr int kIdProgress = 106;
constexpr int kIdStatusLabel = 107;
constexpr int kIdInstallBtn = 108;
constexpr int kIdCancelBtn = 109;

struct WizardState {
    HWND hwnd = nullptr;
    HWND disc_edit = nullptr;
    HWND apfs_edit = nullptr;
    HWND dmg_check = nullptr;
    HWND progress = nullptr;
    HWND status_label = nullptr;
    HWND install_btn = nullptr;
    std::filesystem::path winxnu_exe_path;
    WizardSelection result;
};

std::wstring get_window_text_w(HWND h) {
    const int len = GetWindowTextLengthW(h);
    if (len <= 0) {
        return {};
    }
    std::wstring buf(static_cast<std::size_t>(len) + 1, L'\0');
    GetWindowTextW(h, buf.data(), len + 1);
    buf.resize(static_cast<std::size_t>(len));
    return buf;
}

void browse_disc_file(HWND owner, HWND edit) {
    wchar_t file_buf[MAX_PATH]{};
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter =
        L"macOS Installers (*.pkg;*.dmg;*.iso;*.ipsw)\0*.pkg;*.dmg;*.iso;*.ipsw\0"
        L"All Files (*.*)\0*.*\0";
    ofn.lpstrFile = file_buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    ofn.lpstrTitle = L"Select macOS Installer Source";
    if (GetOpenFileNameW(&ofn)) {
        SetWindowTextW(edit, file_buf);
    }
}

void browse_target_folder(HWND owner, HWND edit) {
    BROWSEINFOW bi{};
    bi.hwndOwner = owner;
    bi.lpszTitle = L"Select Target Folder for winxnu-root.apfs";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (pidl != nullptr) {
        wchar_t path_buf[MAX_PATH]{};
        if (SHGetPathFromIDListW(pidl, path_buf)) {
            SetWindowTextW(edit, path_buf);
        }
        CoTaskMemFree(pidl);
    }
}

LRESULT CALLBACK wizard_wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    auto* state = reinterpret_cast<WizardState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<const CREATESTRUCTW*>(lparam);
            state = static_cast<WizardState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(state));
            state->hwnd = hwnd;

            CreateWindowExW(0, L"STATIC", L"macOS Installer (.pkg/.dmg/.iso/.ipsw):",
                            WS_CHILD | WS_VISIBLE, 16, 16, 360, 20, hwnd, nullptr, nullptr, nullptr);
            state->disc_edit = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                16, 38, 380, 24, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdDiscEdit)),
                nullptr, nullptr);
            CreateWindowExW(0, L"BUTTON", L"Browse...", WS_CHILD | WS_VISIBLE,
                            404, 37, 84, 26, hwnd,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdDiscBrowse)), nullptr, nullptr);

            CreateWindowExW(0, L"STATIC", L"Target folder for winxnu-root.apfs:",
                            WS_CHILD | WS_VISIBLE, 16, 76, 360, 20, hwnd, nullptr, nullptr, nullptr);
            state->apfs_edit = CreateWindowExW(
                WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                16, 98, 380, 24, hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdApfsEdit)),
                nullptr, nullptr);
            CreateWindowExW(0, L"BUTTON", L"Browse...", WS_CHILD | WS_VISIBLE,
                            404, 97, 84, 26, hwnd,
                            reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdApfsBrowse)), nullptr, nullptr);

            state->dmg_check = CreateWindowExW(
                0, L"BUTTON", L"Associate .dmg files with WinXNU (HKCU)",
                WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 16, 134, 360, 22, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdDmgCheck)), nullptr, nullptr);

            state->progress = CreateWindowExW(
                0, PROGRESS_CLASSW, nullptr, WS_CHILD | WS_VISIBLE | PBS_SMOOTH,
                16, 168, 472, 20, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdProgress)), nullptr, nullptr);
            SendMessageW(state->progress, PBM_SETRANGE, 0, MAKELPARAM(0, 100));

            state->status_label = CreateWindowExW(
                0, L"STATIC", L"Ready to install.", WS_CHILD | WS_VISIBLE,
                16, 194, 472, 20, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdStatusLabel)), nullptr, nullptr);

            state->install_btn = CreateWindowExW(
                0, L"BUTTON", L"Install", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                308, 224, 86, 28, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdInstallBtn)), nullptr, nullptr);
            CreateWindowExW(
                0, L"BUTTON", L"Cancel", WS_CHILD | WS_VISIBLE,
                402, 224, 86, 28, hwnd,
                reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdCancelBtn)), nullptr, nullptr);
            return 0;
        }
        case WM_COMMAND: {
            if (state == nullptr) {
                break;
            }
            const int id = LOWORD(wparam);
            if (id == kIdDiscBrowse) {
                browse_disc_file(hwnd, state->disc_edit);
            } else if (id == kIdApfsBrowse) {
                browse_target_folder(hwnd, state->apfs_edit);
            } else if (id == kIdCancelBtn) {
                state->result.accepted = false;
                DestroyWindow(hwnd);
            } else if (id == kIdInstallBtn) {
                const auto disc_w = get_window_text_w(state->disc_edit);
                const auto apfs_w = get_window_text_w(state->apfs_edit);
                if (disc_w.empty() || apfs_w.empty()) {
                    MessageBoxW(hwnd,
                                L"Please select both a macOS installer source and a target folder.",
                                L"WinXNU Setup", MB_ICONWARNING | MB_OK);
                    return 0;
                }
                EnableWindow(state->install_btn, FALSE);
                InstallOptions opts;
                opts.disc_path = std::filesystem::path(disc_w);
                opts.apfs_dir = std::filesystem::path(apfs_w);
                opts.winxnu_exe_path = state->winxnu_exe_path;
                opts.register_dmg_handler =
                    (SendMessageW(state->dmg_check, BM_GETCHECK, 0, 0) == BST_CHECKED);
                opts.on_progress = [state](int pct, const std::string& stage) {
                    SendMessageW(state->progress, PBM_SETPOS, static_cast<WPARAM>(pct), 0);
                    SetWindowTextA(state->status_label, stage.c_str());
                };
                auto res = install_from_disc(opts);
                if (!res.ok()) {
                    EnableWindow(state->install_btn, TRUE);
                    MessageBoxA(hwnd, res.status().message.c_str(),
                                "WinXNU Setup Failed", MB_ICONERROR | MB_OK);
                    return 0;
                }
                state->result.disc_path = opts.disc_path;
                state->result.apfs_dir = opts.apfs_dir;
                state->result.register_dmg_handler = opts.register_dmg_handler;
                state->result.accepted = true;
                DestroyWindow(hwnd);
            }
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

} // namespace

Result<WizardSelection> run_first_run_wizard(const std::filesystem::path& winxnu_exe_path) {
    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_PROGRESS_CLASS;
    InitCommonControlsEx(&icc);

    const HINSTANCE hinst = GetModuleHandleW(nullptr);
    constexpr wchar_t kClassName[] = L"WinXNUFirstRunWizardClass";

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = &wizard_wnd_proc;
    wc.hInstance = hinst;
    wc.hCursor = LoadCursorW(nullptr, reinterpret_cast<LPCWSTR>(IDC_ARROW));
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_WINDOW + 1);
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    WizardState state;
    state.winxnu_exe_path = winxnu_exe_path;

    HWND hwnd = CreateWindowExW(
        0, kClassName, L"WinXNU First-Run Setup",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT, 520, 304,
        nullptr, nullptr, hinst, &state);
    if (hwnd == nullptr) {
        return Status::Error(ErrorCode::OsError, "Failed to create Win32 setup wizard window");
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    UnregisterClassW(kClassName, hinst);
    return state.result;
}

} // namespace winxnu::installer
