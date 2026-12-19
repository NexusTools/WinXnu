#include "app/app_settings.h"
#include "app/manager_window.h"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void expect_true(bool cond, const char* expr, const char* file, int line) {
    if (!cond) {
        std::cerr << "FAIL [" << file << ":" << line << "]: " << expr << "\n";
        ++g_failures;
    }
}

#define EXPECT_TRUE(x) expect_true((x), #x, __FILE__, __LINE__)

std::filesystem::path make_temp_dir(const std::string& name) {
    const auto dir = std::filesystem::temp_directory_path() / ("winxnu_app_test_" + name);
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

bool verify_bmp_non_blank(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        return false;
    }
    std::vector<unsigned char> data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (data.size() < 54 + 1024) {
        return false;
    }
    if (data[0] != 'B' || data[1] != 'M') {
        return false;
    }
    // Check that pixel data is not all identical (non-blank).
    const unsigned char b0 = data[54];
    const unsigned char g0 = data[55];
    const unsigned char r0 = data[56];
    for (std::size_t i = 58; i + 3 < data.size(); i += 400) {
        if (data[i] != b0 || data[i + 1] != g0 || data[i + 2] != r0) {
            return true;
        }
    }
    return false;
}

void test_app_settings_roundtrip_and_drives_sync() {
    const auto dir = make_temp_dir("settings_rt");
    const auto apfs_dir = dir / "apfs";
    const auto settings_file = dir / "settings.conf";

    winxnu::app::AppSettings s;
    s.apfs_dir = apfs_dir;
    s.session_name = "workstation";
    s.swap_ctrl_cmd = false;
    s.isolate_library = true;
    s.dmg_mount_and_open = false;
    s.native_frame = true;
    s.gpu_backend = winxnu::GpuBackend::Vulkan;
    s.windows_drives.mount_root = "/HostDrives";
    s.windows_drives.expose_in_volumes = false;
    s.windows_drives.set_drive_policy('D', false, true);
    s.usb_passthrough.allow_hid = true;
    s.usb_passthrough.set_device_passthrough(
        0x046D, 0xC52B, true, "USB\\VID_046D&PID_C52B\\1234", "Unifying Receiver");

    EXPECT_TRUE(winxnu::app::save_app_settings(settings_file, s).ok());
    EXPECT_TRUE(std::filesystem::exists(settings_file));
    EXPECT_TRUE(std::filesystem::exists(apfs_dir / "state" / "drives.conf"));
    EXPECT_TRUE(std::filesystem::exists(apfs_dir / "state" / "usb.conf"));

    auto loaded = winxnu::app::load_app_settings(settings_file);
    EXPECT_TRUE(loaded.ok());
    if (loaded.ok()) {
        const auto& r = loaded.value();
        EXPECT_TRUE(r.apfs_dir == apfs_dir);
        EXPECT_TRUE(r.session_name == "workstation");
        EXPECT_TRUE(r.swap_ctrl_cmd == false);
        EXPECT_TRUE(r.isolate_library == true);
        EXPECT_TRUE(r.dmg_mount_and_open == false);
        EXPECT_TRUE(r.native_frame == true);
        EXPECT_TRUE(r.gpu_backend == winxnu::GpuBackend::Vulkan);
        EXPECT_TRUE(r.windows_drives.mount_root == "/HostDrives");
        EXPECT_TRUE(r.windows_drives.expose_in_volumes == false);
        EXPECT_TRUE(!r.windows_drives.is_drive_visible('D'));
        EXPECT_TRUE(r.windows_drives.is_drive_read_only('D'));
        EXPECT_TRUE(r.usb_passthrough.allow_hid == true);
        EXPECT_TRUE(r.usb_passthrough.rules.size() == 1);
        if (r.usb_passthrough.rules.size() == 1) {
            EXPECT_TRUE(r.usb_passthrough.rules[0].vendor_id == 0x046D);
            EXPECT_TRUE(r.usb_passthrough.rules[0].product_id == 0xC52B);
            EXPECT_TRUE(r.usb_passthrough.rules[0].passthrough == true);
        }
    }

    const auto drives = winxnu::app::enumerate_host_drives(s.windows_drives);
    EXPECT_TRUE(!drives.empty());

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void test_app_install_reinstall_and_reboot() {
    const auto dir = make_temp_dir("install_reboot");
    const auto apfs_dir = dir / "apfs";
    const auto start_menu_dir = dir / "start_menu";
    const auto settings_file = dir / "settings.conf";
    const auto pkg_file = dir / "InstallAssistant.pkg";

    {
        std::ofstream out(pkg_file, std::ios::binary | std::ios::trunc);
        out << "xar!synthetic-pkg-payload";
    }

    winxnu::app::AppSettings settings;
    winxnu::installer::InstallOptions opts;
    opts.disc_path = pkg_file;
    opts.apfs_dir = apfs_dir;
    opts.winxnu_exe_path = dir / "winxnu.exe";
    opts.winxnu_app_exe_path = dir / "winxnu-app.exe";
    opts.start_menu_dir_override = start_menu_dir;
    opts.register_dmg_handler = false;
    opts.sync_start_menu = true;

    auto install_res = winxnu::app::perform_install_or_reinstall(opts, false, settings, settings_file);
    EXPECT_TRUE(install_res.ok());
    EXPECT_TRUE(winxnu::app::is_installed(settings));
    EXPECT_TRUE(std::filesystem::exists(apfs_dir / "state" / "drives.conf"));
    EXPECT_TRUE(std::filesystem::exists(start_menu_dir / "WinXNU Settings.lnk"));
    EXPECT_TRUE(std::filesystem::exists(start_menu_dir / "Finder.lnk"));

    auto reinstall_res = winxnu::app::perform_install_or_reinstall(opts, true, settings, settings_file);
    EXPECT_TRUE(reinstall_res.ok());
    EXPECT_TRUE(winxnu::app::is_installed(settings));

    std::string reboot_log;
    auto reboot_res = winxnu::app::perform_kernel_reboot(settings, &reboot_log);
    EXPECT_TRUE(reboot_res.ok());
    EXPECT_TRUE(!reboot_log.empty());

    const auto diag = winxnu::app::build_diagnostics_report(settings);
    EXPECT_TRUE(diag.find("WinXNU Diagnostics Report") != std::string::npos);

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

void test_app_window_all_tabs_layout_and_screenshots() {
    const auto dir = make_temp_dir("window_ui");
    const auto settings_file = dir / "settings.conf";

    std::filesystem::path shot_dir = dir;
    if (const char* env_dir = std::getenv("WINXNU_SCREENSHOT_DIR")) {
        if (env_dir[0] != '\0') {
            shot_dir = std::filesystem::path(env_dir);
        }
    }

    winxnu::app::ManagerWindowOptions opts;
    opts.winxnu_exe_path = dir / "winxnu.exe";
    opts.winxnu_app_exe_path = dir / "winxnu-app.exe";
    opts.settings_path_override = settings_file;
    opts.start_menu_dir_override = dir / "start_menu";
    opts.initial_tab = 0;
    opts.show_window = true;

    const char* dark_shots[5] = {
        "winxnu_app_dark_tab0_setup.bmp",
        "winxnu_app_dark_tab1_drives.bmp",
        "winxnu_app_dark_tab2_general.bmp",
        "winxnu_app_dark_tab3_devices.bmp",
        "winxnu_app_dark_tab4_kernel.bmp",
    };

    opts.theme = winxnu::app::ThemeMode::Dark;
    winxnu::app::WinXnuManagerWindow win;
    const auto st = win.create(opts);
    EXPECT_TRUE(st.ok());
    if (!st.ok()) {
        std::cerr << "Create failed: " << st.message << "\n";
        return;
    }

    for (int t = 0; t < 5; ++t) {
        win.select_tab(t);
        EXPECT_TRUE(win.active_tab() == t);

        std::string diag;
        const bool layout_ok = win.check_active_tab_layout_no_overlaps(&diag);
        if (!layout_ok) {
            std::cerr << "Dark Tab " << t << " layout issues:\n" << diag << "\n";
        }
        EXPECT_TRUE(layout_ok);

        const auto shot_path = shot_dir / dark_shots[t];
        const auto cap_st = win.capture_screenshot_bmp(shot_path);
        EXPECT_TRUE(cap_st.ok());
        EXPECT_TRUE(verify_bmp_non_blank(shot_path));
    }
    win.destroy();

    opts.theme = winxnu::app::ThemeMode::Light;
    winxnu::app::WinXnuManagerWindow light_win;
    const auto lst = light_win.create(opts);
    EXPECT_TRUE(lst.ok());
    if (lst.ok()) {
        const struct { int tab; const char* name; } light_shots[3] = {
            {0, "winxnu_app_light_tab0_setup.bmp"},
            {1, "winxnu_app_light_tab1_drives.bmp"},
            {3, "winxnu_app_light_tab3_devices.bmp"},
        };
        for (const auto& ls : light_shots) {
            light_win.select_tab(ls.tab);
            EXPECT_TRUE(light_win.active_tab() == ls.tab);
            const auto shot_path = shot_dir / ls.name;
            EXPECT_TRUE(light_win.capture_screenshot_bmp(shot_path).ok());
            EXPECT_TRUE(verify_bmp_non_blank(shot_path));
        }
        light_win.destroy();
    }

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

} // namespace

int main() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    test_app_settings_roundtrip_and_drives_sync();
    test_app_install_reinstall_and_reboot();
    test_app_window_all_tabs_layout_and_screenshots();

    if (g_failures > 0) {
        std::cerr << g_failures << " failure(s).\n";
        return 1;
    }
    std::cout << "All winxnu-app tests passed.\n";
    return 0;
}
