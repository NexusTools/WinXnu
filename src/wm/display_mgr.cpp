// SPDX-License-Identifier: GPL-3.0-or-later
#include "wm/display_mgr.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace winxnu::wm {

namespace {

using GetDpiForMonitorFn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);

constexpr int kMdtEffectiveDpi = 0;

UINT query_monitor_dpi(HMONITOR monitor) noexcept {
    static const GetDpiForMonitorFn fn = []() -> GetDpiForMonitorFn {
        HMODULE shcore = ::GetModuleHandleW(L"shcore.dll");
        if (shcore == nullptr) {
            shcore = ::LoadLibraryW(L"shcore.dll");
        }
        if (shcore == nullptr) {
            return nullptr;
        }
        return reinterpret_cast<GetDpiForMonitorFn>(
            ::GetProcAddress(shcore, "GetDpiForMonitor"));
    }();

    if (fn != nullptr) {
        UINT dpi_x = 96;
        UINT dpi_y = 96;
        if (SUCCEEDED(fn(monitor, kMdtEffectiveDpi, &dpi_x, &dpi_y)) && dpi_x > 0) {
            return dpi_x;
        }
    }
    return 96;
}

float query_monitor_refresh_hz(const wchar_t* device_name) noexcept {
    if (device_name == nullptr || device_name[0] == L'\0') {
        return 60.0f;
    }
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (::EnumDisplaySettingsW(device_name, ENUM_CURRENT_SETTINGS, &dm) != FALSE &&
        dm.dmDisplayFrequency > 1) {
        return static_cast<float>(dm.dmDisplayFrequency);
    }
    return 60.0f;
}

struct EnumContext {
    std::vector<DisplayInfo>* out = nullptr;
    CGDirectDisplayID next_secondary_id = kPrimaryDisplayId + 1;
};

BOOL CALLBACK enum_monitors_proc(
    HMONITOR monitor,
    HDC /*hdc*/,
    LPRECT /*clip_rect*/,
    LPARAM user_data) noexcept {
    auto* ctx = reinterpret_cast<EnumContext*>(user_data);
    if (ctx == nullptr || ctx->out == nullptr) {
        return FALSE;
    }

    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    if (::GetMonitorInfoW(monitor, &mi) == FALSE) {
        return TRUE;
    }

    DisplayInfo info;
    info.is_primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    info.display_id = info.is_primary ? kPrimaryDisplayId : ctx->next_secondary_id++;
    info.bounds = RectF{
        static_cast<float>(mi.rcMonitor.left),
        static_cast<float>(mi.rcMonitor.top),
        static_cast<float>(mi.rcMonitor.right - mi.rcMonitor.left),
        static_cast<float>(mi.rcMonitor.bottom - mi.rcMonitor.top),
    };
    info.work_area = RectF{
        static_cast<float>(mi.rcWork.left),
        static_cast<float>(mi.rcWork.top),
        static_cast<float>(mi.rcWork.right - mi.rcWork.left),
        static_cast<float>(mi.rcWork.bottom - mi.rcWork.top),
    };
    const UINT dpi = query_monitor_dpi(monitor);
    info.backing_scale = static_cast<float>(dpi) / 96.0f;
    info.refresh_hz = query_monitor_refresh_hz(mi.szDevice);

    ctx->out->push_back(info);
    return TRUE;
}

DisplayInfo make_fallback_display() noexcept {
    DisplayInfo fallback;
    fallback.display_id = kPrimaryDisplayId;
    fallback.bounds = RectF{0.0f, 0.0f, 1920.0f, 1080.0f};
    fallback.work_area = RectF{0.0f, 0.0f, 1920.0f, 1040.0f};
    fallback.backing_scale = 1.0f;
    fallback.refresh_hz = 60.0f;
    fallback.is_primary = true;
    return fallback;
}

} // namespace

bool DisplayMgr::refresh() {
    std::vector<DisplayInfo> found;
    EnumContext ctx;
    ctx.out = &found;

    const BOOL ok = ::EnumDisplayMonitors(
        nullptr,
        nullptr,
        enum_monitors_proc,
        reinterpret_cast<LPARAM>(&ctx));

    if (found.empty()) {
        found.push_back(make_fallback_display());
    }

    displays_ = std::move(found);
    return ok != FALSE;
}

const std::vector<DisplayInfo>& DisplayMgr::displays() const noexcept {
    return displays_;
}

DisplayInfo DisplayMgr::primary_display() const {
    for (const auto& d : displays_) {
        if (d.is_primary) {
            return d;
        }
    }
    if (!displays_.empty()) {
        return displays_.front();
    }
    return make_fallback_display();
}

DisplayInfo DisplayMgr::display_for_point(float x, float y) const {
    for (const auto& d : displays_) {
        if (d.bounds.contains(x, y)) {
            return d;
        }
    }
    return primary_display();
}

} // namespace winxnu::wm
