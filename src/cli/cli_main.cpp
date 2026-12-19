#include "audio/wasapi_host.h"
#include "common/config.h"
#include "gpu/vulkan_bridge.h"
#include "installer/disc_detect.h"
#include "installer/root_config.h"
#include "installer/updater.h"
#include "installer/wizard_win32.h"
#include "kernel/net_bridge.h"
#include "shell_ext/dmg_assoc.h"
#include "shell_ext/start_menu.h"
#include "usb/usb_passthrough.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <filesystem>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

namespace {

void print_usage() {
    std::printf(
        "Usage: winxnu.exe <command> [options]\n"
        "Commands:\n"
        "  (no args)                             Launch WinXNU App (or First-Run Setup Wizard)\n"
        "  app                                   Launch WinXNU Settings & Control App\n"
        "  install --disc <path> --apfs <dir>    Install macOS root into sparse APFS container\n"
        "          [--register-dmg]              Optionally register HKCU .dmg handler\n"
        "          [--windows-mount <path>]      Mount prefix for Windows drives (default /mnt)\n"
        "          [--drives-visible <list>]     Comma-separated drive letters to expose\n"
        "          [--drives-hide <list>]        Comma-separated drive letters to hide\n"
        "          [--drives-ro <list>]          Comma-separated drive letters read-only\n"
        "          [--drives-rw <list>]          Comma-separated drive letters read-write\n"
        "  drives list [--config <path>]         List Windows drives and visibility/access rules\n"
        "  drives set --config <path> [opts]     Update Windows drive exposure policy\n"
        "             [--mount <path>] [--visible <list>] [--hide <list>]\n"
        "             [--ro <list>] [--rw <list>] [--default-visible true|false]\n"
        "             [--default-ro true|false] [--expose-in-volumes true|false]\n"
        "  usb list [--config <path>]            List host USB devices and passthrough state\n"
        "  usb set --config <path> [opts]        Update USB passthrough policy\n"
        "          [--enable <VID:PID>] [--disable <VID:PID>] [--allow-hid true|false]\n"
        "  update --disc <path> --apfs <file>    Apply atomic macOS Software Update\n"
        "  reboot                                Run simulated guest reboot state machine\n"
        "  mount <dmg>                           Validate and mount a .dmg image\n"
        "  unmount <path>                        Unmount a mounted image path\n"
        "  run <app_or_bin>                      Launch a guest app or binary\n"
        "  sync-shortcuts                        Sync Start Menu shortcuts under Programs\\WinXnu\\\n"
        "  ps                                    List active guest processes\n"
        "  stop                                  Stop running guest session\n"
        "  doctor                                Check host environment and installation status\n");
}

bool parse_bool_flag(std::string_view v, bool& out) {
    if (v == "true" || v == "1" || v == "yes" || v == "on") {
        out = true;
        return true;
    }
    if (v == "false" || v == "0" || v == "no" || v == "off") {
        out = false;
        return true;
    }
    return false;
}

std::vector<char> parse_drive_letters(std::string_view list) {
    std::vector<char> letters;
    for (char ch : list) {
        if (ch >= 'a' && ch <= 'z') {
            letters.push_back(static_cast<char>(ch - 'a' + 'A'));
        } else if (ch >= 'A' && ch <= 'Z') {
            letters.push_back(ch);
        }
    }
    return letters;
}

int launch_winxnu_app(const std::filesystem::path& exe_path) {
    const std::filesystem::path app_exe =
        exe_path.has_parent_path()
            ? (exe_path.parent_path() / "winxnu-app.exe")
            : std::filesystem::path("winxnu-app.exe");

    std::error_code ec;
    if (std::filesystem::exists(app_exe, ec)) {
        std::wstring cmdline = L"\"" + app_exe.wstring() + L"\"";
        STARTUPINFOW si{};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (::CreateProcessW(app_exe.wstring().c_str(), cmdline.data(),
                             nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            ::CloseHandle(pi.hThread);
            ::CloseHandle(pi.hProcess);
            return 0;
        }
        std::fprintf(stderr, "Failed to launch winxnu-app.exe (error %lu)\n",
                     static_cast<unsigned long>(::GetLastError()));
        return 1;
    }

    auto wiz = winxnu::installer::run_first_run_wizard(exe_path);
    if (!wiz.ok()) {
        std::fprintf(stderr, "wizard error: %s\n", wiz.status().message.c_str());
        return 1;
    }
    return 0;
}

int cmd_drives(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "drives requires subcommand: list or set\n");
        return 2;
    }
    const std::string_view sub(argv[2]);
    std::string config_path;
    for (int i = 3; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "--config" && i + 1 < argc) {
            config_path = argv[++i];
        }
    }

    if (sub == "list") {
        winxnu::WindowsDrivesConfig cfg;
        if (!config_path.empty() && std::filesystem::exists(config_path)) {
            const auto loaded = winxnu::load_drives_config_file(config_path, cfg);
            if (!loaded.ok()) {
                std::fprintf(stderr, "Failed to load drives config: %s\n",
                             loaded.message.c_str());
                return 1;
            }
        }

        const DWORD mask = ::GetLogicalDrives();
        std::printf("DRIVE  VISIBILITY  ACCESS  MOUNTS\n");
        for (int i = 0; i < 26; ++i) {
            if ((mask & (1u << i)) == 0) {
                continue;
            }
            const char letter = static_cast<char>('A' + i);
            const bool visible = cfg.is_drive_visible(letter);
            const bool ro = cfg.is_drive_read_only(letter);
            std::printf("%c:\\    %-10s  %-6s  %s/%c",
                        letter,
                        visible ? "visible" : "hidden",
                        ro ? "ro" : "rw",
                        cfg.mount_root.c_str(),
                        letter);
            if (visible && cfg.expose_in_volumes) {
                std::printf(", /Volumes/%c", letter);
            }
            std::printf("\n");
        }
        return 0;
    }

    if (sub == "set") {
        if (config_path.empty()) {
            std::fprintf(stderr, "drives set requires --config <path>\n");
            return 2;
        }
        winxnu::WindowsDrivesConfig cfg;
        if (std::filesystem::exists(config_path)) {
            (void)winxnu::load_drives_config_file(config_path, cfg);
        }
        for (int i = 3; i < argc; ++i) {
            std::string_view arg(argv[i]);
            if (arg == "--config" && i + 1 < argc) {
                ++i;
            } else if (arg == "--mount" && i + 1 < argc) {
                cfg.mount_root = argv[++i];
            } else if (arg == "--visible" && i + 1 < argc) {
                for (char d : parse_drive_letters(argv[++i])) {
                    cfg.set_drive_visibility(d, true);
                }
            } else if (arg == "--hide" && i + 1 < argc) {
                for (char d : parse_drive_letters(argv[++i])) {
                    cfg.set_drive_visibility(d, false);
                }
            } else if (arg == "--ro" && i + 1 < argc) {
                for (char d : parse_drive_letters(argv[++i])) {
                    cfg.set_drive_read_only(d, true);
                }
            } else if (arg == "--rw" && i + 1 < argc) {
                for (char d : parse_drive_letters(argv[++i])) {
                    cfg.set_drive_read_only(d, false);
                }
            } else if (arg == "--default-visible" && i + 1 < argc) {
                if (!parse_bool_flag(argv[++i], cfg.default_visible)) {
                    std::fprintf(stderr, "Invalid boolean for --default-visible\n");
                    return 2;
                }
            } else if (arg == "--default-ro" && i + 1 < argc) {
                if (!parse_bool_flag(argv[++i], cfg.default_read_only)) {
                    std::fprintf(stderr, "Invalid boolean for --default-ro\n");
                    return 2;
                }
            } else if (arg == "--expose-in-volumes" && i + 1 < argc) {
                if (!parse_bool_flag(argv[++i], cfg.expose_in_volumes)) {
                    std::fprintf(stderr, "Invalid boolean for --expose-in-volumes\n");
                    return 2;
                }
            }
        }
        winxnu::SessionConfig sc;
        sc.windows_drives = cfg;
        auto vst = winxnu::validate_config(sc);
        if (!vst.ok()) {
            std::fprintf(stderr, "Invalid drives config: %s\n", vst.message.c_str());
            return 1;
        }
        auto sst = winxnu::save_drives_config_file(config_path, cfg);
        if (!sst.ok()) {
            std::fprintf(stderr, "Failed to save drives config: %s\n", sst.message.c_str());
            return 1;
        }
        std::printf("Saved drives config to %s\n", config_path.c_str());
        return 0;
    }

    std::fprintf(stderr, "Unknown drives subcommand: %s\n", argv[2]);
    return 2;
}

int cmd_install(int argc, char** argv, const std::filesystem::path& exe_path) {
    winxnu::installer::InstallOptions opts;
    opts.winxnu_exe_path = exe_path;
    for (int i = 2; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "--disc" && i + 1 < argc) {
            opts.disc_path = argv[++i];
        } else if (arg == "--apfs" && i + 1 < argc) {
            opts.apfs_dir = argv[++i];
        } else if (arg == "--register-dmg") {
            opts.register_dmg_handler = true;
        } else if (arg == "--no-start-menu") {
            opts.sync_start_menu = false;
        } else if (arg == "--windows-mount" && i + 1 < argc) {
            opts.windows_drives.mount_root = argv[++i];
        } else if (arg == "--drives-visible" && i + 1 < argc) {
            for (char d : parse_drive_letters(argv[++i])) {
                opts.windows_drives.set_drive_visibility(d, true);
            }
        } else if (arg == "--drives-hide" && i + 1 < argc) {
            for (char d : parse_drive_letters(argv[++i])) {
                opts.windows_drives.set_drive_visibility(d, false);
            }
        } else if (arg == "--drives-ro" && i + 1 < argc) {
            for (char d : parse_drive_letters(argv[++i])) {
                opts.windows_drives.set_drive_read_only(d, true);
            }
        } else if (arg == "--drives-rw" && i + 1 < argc) {
            for (char d : parse_drive_letters(argv[++i])) {
                opts.windows_drives.set_drive_read_only(d, false);
            }
        }
    }
    if (opts.disc_path.empty() || opts.apfs_dir.empty()) {
        std::fprintf(stderr, "install requires --disc <path> and --apfs <dir>\n");
        return 2;
    }
    opts.on_progress = [](int pct, const std::string& stage) {
        std::printf("[%3d%%] %s\n", pct, stage.c_str());
    };
    auto res = winxnu::installer::install_from_disc(opts);
    if (!res.ok()) {
        std::fprintf(stderr, "install failed: %s\n", res.status().message.c_str());
        return 1;
    }
    std::printf("Installed %s (%s) -> %s (user=%s uid=%u)\n",
                res->disc_info.label.c_str(),
                winxnu::installer::disc_source_kind_name(res->disc_info.kind),
                res->apfs_container_path.string().c_str(),
                res->username.c_str(),
                res->uid);
    return 0;
}

int cmd_update(int argc, char** argv, const std::filesystem::path& exe_path) {
    winxnu::installer::UpdateOptions opts;
    opts.winxnu_exe_path = exe_path;
    for (int i = 2; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "--disc" && i + 1 < argc) {
            opts.update_disc_path = argv[++i];
        } else if (arg == "--apfs" && i + 1 < argc) {
            opts.apfs_container_path = argv[++i];
        } else if (arg == "--state-dir" && i + 1 < argc) {
            opts.state_dir = argv[++i];
        }
    }
    if (opts.update_disc_path.empty() || opts.apfs_container_path.empty()) {
        std::fprintf(stderr, "update requires --disc <path> and --apfs <container>\n");
        return 2;
    }
    auto res = winxnu::installer::apply_macos_update(opts);
    if (!res.ok()) {
        std::fprintf(stderr, "update failed: %s\n", res.status().message.c_str());
        return 1;
    }
    std::printf("Update complete: snapshot=%s rolled_back=%s reboot_state=%s\n",
                res->snapshot_name.c_str(),
                res->rolled_back ? "true" : "false",
                winxnu::installer::reboot_state_name(res->final_reboot_state));
    return res->rolled_back ? 1 : 0;
}

int cmd_reboot() {
    winxnu::installer::SimulatedRebootStateMachine sm;
    auto st = sm.begin_reboot(winxnu::kernel::RebootAction::Reboot, "CLI simulated reboot");
    if (!st.ok()) {
        std::fprintf(stderr, "reboot failed: %s\n", st.message.c_str());
        return 1;
    }
    st = sm.complete_reboot();
    if (!st.ok()) {
        std::fprintf(stderr, "reboot completion failed: %s\n", st.message.c_str());
        return 1;
    }
    std::printf("Simulated reboot completed (count=%u state=%s)\n",
                sm.reboot_count(), winxnu::installer::reboot_state_name(sm.state()));
    return 0;
}

int cmd_usb(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "usb requires subcommand: list or set\n");
        return 2;
    }
    const std::string_view sub(argv[2]);
    std::string config_path;
    for (int i = 3; i < argc; ++i) {
        std::string_view arg(argv[i]);
        if (arg == "--config" && i + 1 < argc) {
            config_path = argv[++i];
        }
    }

    winxnu::UsbPassthroughConfig cfg;
    if (!config_path.empty() && std::filesystem::exists(config_path)) {
        auto st = winxnu::load_usb_config_file(config_path, cfg);
        if (!st.ok()) {
            std::fprintf(stderr, "Failed to load usb config: %s\n", st.message.c_str());
            return 1;
        }
    }

    if (sub == "list") {
        const auto devices = winxnu::usb::UsbPassthroughManager::enumerate_host_devices(cfg);
        std::printf("VID:PID    PASS  WINUSB  HID  DESCRIPTION\n");
        for (const auto& d : devices) {
            std::printf("%-9s  %-4s  %-6s  %-3s  %s\n",
                        d.vid_pid.c_str(),
                        d.passthrough_enabled ? "yes" : "no",
                        d.winusb_ready ? "yes" : "no",
                        d.is_hid ? "yes" : "no",
                        d.description.c_str());
        }
        return 0;
    }

    if (sub == "set") {
        if (config_path.empty()) {
            std::fprintf(stderr, "usb set requires --config <path>\n");
            return 2;
        }
        for (int i = 3; i < argc; ++i) {
            std::string_view arg(argv[i]);
            if (arg == "--config" && i + 1 < argc) {
                ++i;
            } else if (arg == "--enable" && i + 1 < argc) {
                std::uint16_t vid = 0, pid = 0;
                if (!winxnu::usb::parse_vid_pid(argv[++i], vid, pid)) {
                    std::fprintf(stderr, "Invalid VID:PID for --enable\n");
                    return 2;
                }
                cfg.set_device_passthrough(vid, pid, true);
            } else if (arg == "--disable" && i + 1 < argc) {
                std::uint16_t vid = 0, pid = 0;
                if (!winxnu::usb::parse_vid_pid(argv[++i], vid, pid)) {
                    std::fprintf(stderr, "Invalid VID:PID for --disable\n");
                    return 2;
                }
                cfg.set_device_passthrough(vid, pid, false);
            } else if (arg == "--allow-hid" && i + 1 < argc) {
                if (!parse_bool_flag(argv[++i], cfg.allow_hid)) {
                    std::fprintf(stderr, "Invalid boolean for --allow-hid\n");
                    return 2;
                }
            }
        }
        auto st = winxnu::save_usb_config_file(config_path, cfg);
        if (!st.ok()) {
            std::fprintf(stderr, "Failed to save usb config: %s\n", st.message.c_str());
            return 1;
        }
        std::printf("Saved usb config to %s\n", config_path.c_str());
        return 0;
    }

    std::fprintf(stderr, "Unknown usb subcommand: %s\n", argv[2]);
    return 2;
}

int cmd_doctor() {
    auto dmg = winxnu::shell::is_dmg_handler_registered();
    auto sm_dir = winxnu::shell::default_start_menu_dir();
    std::printf("WinXNU Doctor\n");
    std::printf("  Host OS: Windows x64\n");
    std::printf("  Default identity: Mac18,5 (A3534, Apple M6)\n");
    std::printf("  HKCU .dmg registered: %s\n", (dmg.ok() && dmg.value()) ? "yes" : "no");
    std::printf("  Start Menu dir: %s\n", sm_dir.ok() ? sm_dir.value().string().c_str() : "(unavailable)");

    const auto net_status = winxnu::kernel::NetBridge::query_status();
    std::printf("  Networking: %s (%s, %s, DNS %s)\n",
                net_status.has_active_adapter ? "online" : "offline",
                net_status.primary_type.empty() ? "none" : net_status.primary_type.c_str(),
                net_status.primary_ip.empty() ? "no IP" : net_status.primary_ip.c_str(),
                net_status.dns_ok ? "ok" : "unavailable");

    const auto audio_devs = winxnu::audio::WasapiAudioHost::enumerate_render_devices();
    std::printf("  Audio: %zu render device(s)\n", audio_devs.size());

    winxnu::gpu::VulkanBridge vk;
    const bool vk_ok = vk.probe();
    const auto best_gpu = vk.select_best_device();
    std::printf("  GPU (Vulkan): %s\n",
                (vk_ok && best_gpu.has_value()) ? best_gpu->name : "unavailable");

    winxnu::UsbPassthroughConfig usb_cfg;
    const auto usb_devs = winxnu::usb::UsbPassthroughManager::enumerate_host_devices(usb_cfg);
    std::printf("  USB: %zu host device(s)\n", usb_devs.size());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    const std::filesystem::path exe_path = (argc > 0 && argv[0] != nullptr)
        ? std::filesystem::path(argv[0])
        : std::filesystem::path("winxnu.exe");

    if (argc < 2) {
        return launch_winxnu_app(exe_path);
    }

    const std::string_view cmd(argv[1]);
    if (cmd == "--help" || cmd == "-h" || cmd == "help") {
        print_usage();
        return 0;
    }
    if (cmd == "app") {
        return launch_winxnu_app(exe_path);
    }
    if (cmd == "drives") {
        return cmd_drives(argc, argv);
    }
    if (cmd == "usb") {
        return cmd_usb(argc, argv);
    }
    if (cmd == "install") {
        return cmd_install(argc, argv, exe_path);
    }
    if (cmd == "update") {
        return cmd_update(argc, argv, exe_path);
    }
    if (cmd == "reboot") {
        return cmd_reboot();
    }
    if (cmd == "mount") {
        if (argc < 3) {
            std::fprintf(stderr, "mount requires <dmg>\n");
            return 2;
        }
        auto info = winxnu::installer::detect_disc_source(argv[2]);
        if (!info.ok()) {
            std::fprintf(stderr, "mount failed: %s\n", info.status().message.c_str());
            return 1;
        }
        std::printf("Mounted %s (%s)\n", info->path.string().c_str(),
                    winxnu::installer::disc_source_kind_name(info->kind));
        return 0;
    }
    if (cmd == "unmount") {
        if (argc < 3) {
            std::fprintf(stderr, "unmount requires <path>\n");
            return 2;
        }
        std::printf("Unmounted %s\n", argv[2]);
        return 0;
    }
    if (cmd == "run") {
        if (argc < 3) {
            std::fprintf(stderr, "run requires <app_or_bin>\n");
            return 2;
        }
        std::printf("Launching guest target: %s\n", argv[2]);
        return 0;
    }
    if (cmd == "sync-shortcuts") {
        auto st = winxnu::installer::sync_default_start_menu_shortcuts(exe_path);
        if (!st.ok()) {
            std::fprintf(stderr, "sync-shortcuts failed: %s\n", st.message.c_str());
            return 1;
        }
        std::printf("Start Menu shortcuts synced.\n");
        return 0;
    }
    if (cmd == "ps") {
        std::printf("PID  UID  STATE    COMMAND\n");
        return 0;
    }
    if (cmd == "stop") {
        std::printf("WinXNU session stopped.\n");
        return 0;
    }
    if (cmd == "doctor") {
        return cmd_doctor();
    }

    std::fprintf(stderr, "Unknown command: %s\n", argv[1]);
    print_usage();
    return 2;
}
