// SPDX-License-Identifier: GPL-3.0-or-later
#include "wm/display_mgr.h"
#include "wm/skylight_mig.h"
#include "wm/window_table.h"

#include <cstdio>

int main() {
    winxnu::wm::DisplayMgr display_mgr;
    display_mgr.refresh();

    winxnu::wm::WindowTable window_table;
    winxnu::wm::SkylightMigServer server(window_table);

    const auto primary = display_mgr.primary_display();
    std::printf(
        "WinXNU WindowServer (%s): %zu display(s), primary %.0fx%.0f @ %.1f Hz (scale %.2fx)\n",
        winxnu::wm::SkylightMigServer::kServiceName,
        display_mgr.displays().size(),
        primary.bounds.w,
        primary.bounds.h,
        primary.refresh_hz,
        primary.backing_scale);

    (void)server;
    return 0;
}
