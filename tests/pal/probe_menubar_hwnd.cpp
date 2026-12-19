#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WINVER
#define WINVER 0x0A00
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif

#include <windows.h>

#include <cstdio>

namespace {

HWND g_menubarHwnd = nullptr;
bool g_menubarBecameForeground = false;

void CALLBACK ForegroundHookProc(
    HWINEVENTHOOK /*hook*/,
    DWORD event,
    HWND hwnd,
    LONG /*idObject*/,
    LONG /*idChild*/,
    DWORD /*dwEventThread*/,
    DWORD /*dwmsEventTime*/) {
    if (event == EVENT_SYSTEM_FOREGROUND && hwnd != nullptr && hwnd == g_menubarHwnd) {
        g_menubarBecameForeground = true;
    }
}

LRESULT CALLBACK DocWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK MenubarWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_MOUSEACTIVATE) {
        return MA_NOACTIVATE;
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

void PumpMessages() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

}  // namespace

int main() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    const HINSTANCE hInst = GetModuleHandleW(nullptr);
    constexpr wchar_t kDocClass[] = L"WinXNUProbeDocClass";
    constexpr wchar_t kBarClass[] = L"WinXNUProbeMenubarClass";

    WNDCLASSEXW docWc{};
    docWc.cbSize = sizeof(docWc);
    docWc.lpfnWndProc = DocWndProc;
    docWc.hInstance = hInst;
    docWc.lpszClassName = kDocClass;
    if (!RegisterClassExW(&docWc)) {
        std::fprintf(stderr, "[FAIL] RegisterClassExW doc (err=%lu)\n",
                     static_cast<unsigned long>(GetLastError()));
        return 1;
    }

    WNDCLASSEXW barWc{};
    barWc.cbSize = sizeof(barWc);
    barWc.lpfnWndProc = MenubarWndProc;
    barWc.hInstance = hInst;
    barWc.lpszClassName = kBarClass;
    if (!RegisterClassExW(&barWc)) {
        std::fprintf(stderr, "[FAIL] RegisterClassExW menubar (err=%lu)\n",
                     static_cast<unsigned long>(GetLastError()));
        UnregisterClassW(kDocClass, hInst);
        return 2;
    }

    HWND docHwnd = CreateWindowExW(
        0,
        kDocClass,
        L"WinXNU App",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        640,
        480,
        nullptr,
        nullptr,
        hInst,
        nullptr);
    if (!docHwnd) {
        std::fprintf(stderr, "[FAIL] CreateWindowExW doc (err=%lu)\n",
                     static_cast<unsigned long>(GetLastError()));
        UnregisterClassW(kBarClass, hInst);
        UnregisterClassW(kDocClass, hInst);
        return 3;
    }

    HMONITOR hMon = MonitorFromWindow(docHwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hMon, &mi)) {
        std::fprintf(stderr, "[FAIL] GetMonitorInfoW (err=%lu)\n",
                     static_cast<unsigned long>(GetLastError()));
        DestroyWindow(docHwnd);
        UnregisterClassW(kBarClass, hInst);
        UnregisterClassW(kDocClass, hInst);
        return 4;
    }

    UINT dpi = GetDpiForWindow(docHwnd);
    if (dpi == 0) {
        dpi = 96;
    }
    const int barHeight = MulDiv(28, static_cast<int>(dpi), 96);
    const int barWidth = mi.rcMonitor.right - mi.rcMonitor.left;

    constexpr LONG_PTR kRequiredExStyle =
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;

    HWND barHwnd = CreateWindowExW(
        static_cast<DWORD>(kRequiredExStyle),
        kBarClass,
        L"WinXNU MenuBar",
        WS_POPUP,
        mi.rcMonitor.left,
        mi.rcMonitor.top,
        barWidth,
        barHeight,
        nullptr,
        nullptr,
        hInst,
        nullptr);
    if (!barHwnd) {
        std::fprintf(stderr, "[FAIL] CreateWindowExW menubar (err=%lu)\n",
                     static_cast<unsigned long>(GetLastError()));
        DestroyWindow(docHwnd);
        UnregisterClassW(kBarClass, hInst);
        UnregisterClassW(kDocClass, hInst);
        return 5;
    }
    g_menubarHwnd = barHwnd;

    HWINEVENTHOOK hook = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND,
        EVENT_SYSTEM_FOREGROUND,
        nullptr,
        ForegroundHookProc,
        0,
        0,
        WINEVENT_OUTOFCONTEXT);
    if (!hook) {
        std::fprintf(stderr, "[FAIL] SetWinEventHook (err=%lu)\n",
                     static_cast<unsigned long>(GetLastError()));
        DestroyWindow(barHwnd);
        DestroyWindow(docHwnd);
        UnregisterClassW(kBarClass, hInst);
        UnregisterClassW(kDocClass, hInst);
        return 6;
    }

    ShowWindow(docHwnd, SW_SHOW);
    UpdateWindow(docHwnd);
    const BOOL fgOk = SetForegroundWindow(docHwnd);
    std::printf("[INFO] SetForegroundWindow(doc)=%s (dpi=%u, barHeight=%d)\n",
                fgOk ? "true" : "false",
                static_cast<unsigned int>(dpi),
                barHeight);
    PumpMessages();

    const LONG_PTR actualExStyle = GetWindowLongPtrW(barHwnd, GWL_EXSTYLE);
    if ((actualExStyle & kRequiredExStyle) != kRequiredExStyle) {
        std::fprintf(stderr, "[FAIL] GWL_EXSTYLE missing flags: got=0x%llX expected=0x%llX\n",
                     static_cast<unsigned long long>(actualExStyle),
                     static_cast<unsigned long long>(kRequiredExStyle));
        UnhookWinEvent(hook);
        DestroyWindow(barHwnd);
        DestroyWindow(docHwnd);
        UnregisterClassW(kBarClass, hInst);
        UnregisterClassW(kDocClass, hInst);
        return 7;
    }
    std::printf("[OK] GWL_EXSTYLE has WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE\n");

    const LRESULT mouseAct = SendMessageW(barHwnd, WM_MOUSEACTIVATE, 0, 0);
    if (mouseAct != MA_NOACTIVATE) {
        std::fprintf(stderr, "[FAIL] WM_MOUSEACTIVATE returned %lld (expected MA_NOACTIVATE=%d)\n",
                     static_cast<long long>(mouseAct),
                     MA_NOACTIVATE);
        UnhookWinEvent(hook);
        DestroyWindow(barHwnd);
        DestroyWindow(docHwnd);
        UnregisterClassW(kBarClass, hInst);
        UnregisterClassW(kDocClass, hInst);
        return 8;
    }
    std::printf("[OK] WM_MOUSEACTIVATE returned MA_NOACTIVATE\n");

    const HWND fgBefore = GetForegroundWindow();
    ShowWindow(barHwnd, SW_SHOWNOACTIVATE);
    PumpMessages();
    const HWND fgAfter = GetForegroundWindow();

    if (g_menubarBecameForeground || fgAfter == barHwnd ||
        (fgOk && fgBefore == docHwnd && fgAfter != docHwnd)) {
        std::fprintf(stderr, "[FAIL] SW_SHOWNOACTIVATE stole foreground focus\n");
        UnhookWinEvent(hook);
        DestroyWindow(barHwnd);
        DestroyWindow(docHwnd);
        UnregisterClassW(kBarClass, hInst);
        UnregisterClassW(kDocClass, hInst);
        return 9;
    }
    std::printf("[OK] SW_SHOWNOACTIVATE did not steal foreground focus\n");

    ShowWindow(barHwnd, SW_HIDE);
    PumpMessages();
    if (IsWindowVisible(barHwnd)) {
        std::fprintf(stderr, "[FAIL] SW_HIDE left menubar visible\n");
        UnhookWinEvent(hook);
        DestroyWindow(barHwnd);
        DestroyWindow(docHwnd);
        UnregisterClassW(kBarClass, hInst);
        UnregisterClassW(kDocClass, hInst);
        return 10;
    }
    std::printf("[OK] SW_HIDE hid menubar cleanly\n");

    UnhookWinEvent(hook);
    DestroyWindow(barHwnd);
    DestroyWindow(docHwnd);
    UnregisterClassW(kBarClass, hInst);
    UnregisterClassW(kDocClass, hInst);

    std::printf("[PASS] probe_menubar_hwnd\n");
    return 0;
}
