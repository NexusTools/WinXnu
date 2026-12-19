#include "installer/root_config.h"

#include "fs_images/block_device.h"
#include "fs_images/pbzx_cpio.h"
#include "fs_images/xar_pkg.h"
#include "shell_ext/dmg_assoc.h"
#include "shell_ext/start_menu.h"

#include <cstdlib>
#include <fstream>
#include <span>
#include <string_view>
#include <vector>

namespace winxnu::installer {

namespace {

void report_progress(const InstallOptions& opts, int percent, const std::string& stage) {
    if (opts.on_progress) {
        opts.on_progress(percent, stage);
    }
}

Status ensure_apfs_dir(fs::ApfsRwContainer& apfs, std::string_view volume, std::string_view path) {
    if (path.empty() || path == "/") {
        return Status::Ok();
    }
    std::string cur;
    std::size_t pos = 0;
    while (pos < path.size()) {
        while (pos < path.size() && path[pos] == '/') {
            ++pos;
        }
        if (pos >= path.size()) {
            break;
        }
        const std::size_t end = path.find('/', pos);
        const std::string_view part = (end == std::string_view::npos)
            ? path.substr(pos)
            : path.substr(pos, end - pos);
        cur.push_back('/');
        cur.append(part);
        auto st = apfs.mkdir(volume, cur, 0755);
        if (!st.ok() && st.code != ErrorCode::AlreadyExists) {
            return st;
        }
        pos = (end == std::string_view::npos) ? path.size() : end + 1;
    }
    return Status::Ok();
}

Status write_apfs_file(fs::ApfsRwContainer& apfs,
                       std::string_view volume,
                       std::string_view path,
                       std::span<const std::uint8_t> data,
                       std::uint32_t mode = 0644) {
    const auto slash = path.rfind('/');
    if (slash != std::string_view::npos && slash > 0) {
        auto dir_st = ensure_apfs_dir(apfs, volume, path.substr(0, slash));
        if (!dir_st.ok()) {
            return dir_st;
        }
    }
    auto cr = apfs.create_file(volume, path, mode);
    if (!cr.ok() && cr.code != ErrorCode::AlreadyExists) {
        return cr;
    }
    auto tr = apfs.truncate(volume, path, 0);
    if (!tr.ok()) {
        return tr;
    }
    if (!data.empty()) {
        auto wr = apfs.write_at(volume, path, 0, data);
        if (!wr.ok()) {
            return wr.status();
        }
    }
    return Status::Ok();
}

Status write_apfs_text(fs::ApfsRwContainer& apfs,
                       std::string_view volume,
                       std::string_view path,
                       std::string_view text,
                       std::uint32_t mode = 0644) {
    const auto* ptr = reinterpret_cast<const std::uint8_t*>(text.data());
    return write_apfs_file(apfs, volume, path, std::span<const std::uint8_t>(ptr, text.size()), mode);
}

std::string build_pruned_launchd_plist() {
    return R"(<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
    <key>DisabledServices</key>
    <array>
        <string>com.apple.WindowServer</string>
        <string>com.apple.Dock.agent</string>
        <string>com.apple.loginwindow</string>
    </array>
    <key>WinXNUOverrides</key>
    <dict>
        <key>com.apple.WindowServer</key>
        <string>winxnu-compositor</string>
        <key>com.apple.Dock.agent</key>
        <string>winxnu-taskbar-bridge</string>
        <key>com.apple.loginwindow</key>
        <string>winxnu-session-bridge</string>
    </dict>
</dict>
</plist>
)";
}

std::size_t unpack_xar_pkg_into_apfs(const std::filesystem::path& pkg_path,
                                     fs::ApfsRwContainer& apfs) {
    std::string err;
    auto dev = fs::FileBlockDevice::open(pkg_path.wstring(), 512, &err);
    if (!dev) {
        return 0;
    }
    auto xar = fs::XarArchive::open(dev, &err);
    if (!xar) {
        return 0;
    }
    constexpr std::uint64_t kMaxInMemoryXarEntryBytes = 64ull * 1024ull * 1024ull;
    std::string large_entries_manifest;
    std::size_t unpacked = 0;
    for (const auto& entry : xar->entries()) {
        if (entry.is_directory) {
            continue;
        }
        if (entry.decoded_size > kMaxInMemoryXarEntryBytes ||
            entry.encoded_size > kMaxInMemoryXarEntryBytes) {
            large_entries_manifest +=
                entry.name +
                " offset=" + std::to_string(entry.data_offset) +
                " encoded_size=" + std::to_string(entry.encoded_size) +
                " decoded_size=" + std::to_string(entry.decoded_size) + "\n";
            continue;
        }
        std::vector<uint8_t> raw;
        if (!xar->read_entry(entry, raw, &err)) {
            continue;
        }
        if (entry.name == "Payload" && raw.size() >= 4 &&
            raw[0] == 'p' && raw[1] == 'b' && raw[2] == 'z' && raw[3] == 'x') {
            auto mem = std::make_shared<fs::MemoryBlockDevice>(std::move(raw));
            std::vector<uint8_t> cpio_buf;
            if (fs::decompress_pbzx(mem, cpio_buf, &err)) {
                fs::parse_cpio_stream(cpio_buf, [&](const fs::CpioEntry& ce) {
                    if (!ce.path.empty() && ce.path != ".") {
                        std::string apfs_path = ce.path;
                        if (apfs_path.front() != '/') {
                            apfs_path.insert(apfs_path.begin(), '/');
                        }
                        if (write_apfs_file(apfs, "System", apfs_path, ce.data, ce.mode).ok()) {
                            ++unpacked;
                        }
                    }
                    return true;
                }, &err);
            }
        } else {
            const std::string dst = "/System/Library/Installer/" + entry.name;
            if (write_apfs_file(apfs, "System", dst, raw, 0644).ok()) {
                ++unpacked;
            }
        }
    }
    if (!large_entries_manifest.empty()) {
        (void)write_apfs_text(apfs, "System",
                              "/System/Library/Installer/large_entries.txt",
                              large_entries_manifest, 0644);
    }
    return unpacked;
}

} // namespace

std::string current_windows_username() {
    char* buf = nullptr;
    std::size_t len = 0;
    if (_dupenv_s(&buf, &len, "USERNAME") == 0 && buf != nullptr && len > 0) {
        std::string user(buf);
        std::free(buf);
        if (!user.empty()) {
            return user;
        }
    }
    if (buf != nullptr) {
        std::free(buf);
    }
    return "user";
}

Status sync_default_start_menu_shortcuts(
    const std::filesystem::path& winxnu_exe_path,
    const std::optional<std::filesystem::path>& start_menu_dir_override,
    const std::filesystem::path& winxnu_app_exe_path) {
    const std::filesystem::path resolved_app_exe =
        winxnu_app_exe_path.empty()
            ? (winxnu_exe_path.has_parent_path()
                   ? (winxnu_exe_path.parent_path() / "winxnu-app.exe")
                   : std::filesystem::path("winxnu-app.exe"))
            : winxnu_app_exe_path;

    shell::StartMenuManager mgr(winxnu_exe_path, start_menu_dir_override);
    std::vector<shell::StartMenuAppEntry> apps = {
        {"com.apple.finder", L"Finder", "/System/Library/CoreServices/Finder.app", {}, {}, L""},
        {"com.apple.Safari", L"Safari", "/System/Applications/Safari.app", {}, {}, L""},
        {"com.apple.Terminal", L"Terminal", "/System/Applications/Utilities/Terminal.app", {}, {}, L""},
        {"com.apple.TextEdit", L"TextEdit", "/System/Applications/TextEdit.app", {}, {}, L""},
        {"com.apple.Preview", L"Preview", "/System/Applications/Preview.app", {}, {}, L""},
        {"com.apple.systempreferences", L"System Settings", "/System/Applications/System Settings.app", {}, {}, L""},
        {"org.winxnu.settings", L"WinXNU Settings", "", resolved_app_exe, resolved_app_exe, L""},
    };
    return mgr.sync_apps(apps);
}

Result<InstallResult> install_from_disc(const InstallOptions& options) {
    if (options.apfs_dir.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "Target APFS directory is empty");
    }

    report_progress(options, 5, "Detecting installer source");
    auto disc_res = detect_disc_source(options.disc_path);
    if (!disc_res.ok()) {
        return disc_res.status();
    }

    std::error_code ec;
    std::filesystem::create_directories(options.apfs_dir, ec);
    if (ec) {
        return Status::Error(ErrorCode::IoError,
                             "Failed to create APFS directory: " + ec.message());
    }

    const auto container_path = options.apfs_dir / "winxnu-root.apfs";
    const auto state_dir = options.apfs_dir / "state";
    std::filesystem::create_directories(state_dir, ec);

    report_progress(options, 20, "Creating sparse APFS container");
    auto apfs_res = fs::ApfsRwContainer::create(container_path.wstring());
    if (!apfs_res.ok()) {
        return apfs_res.status();
    }
    auto apfs = std::move(apfs_res.value());

    // Ensure Cryptex volume exists alongside default System/Data/Preboot/Update/Recovery.
    auto cryptex_st = apfs.create_volume("Cryptex", fs::ApfsVolumeRole::System, false);
    if (!cryptex_st.ok() && cryptex_st.code != ErrorCode::AlreadyExists) {
        return cryptex_st;
    }

    report_progress(options, 40, "Unpacking macOS installer payload");
    std::size_t unpacked = 0;
    if (disc_res.value().kind == DiscSourceKind::Pkg) {
        unpacked = unpack_xar_pkg_into_apfs(options.disc_path, apfs);
    }

    // Populate baseline System/Cryptex/Data/Update directory trees.
    const std::string user = options.username.empty() ? current_windows_username() : options.username;
    auto st = ensure_apfs_dir(apfs, "System", "/System/Library/CoreServices/Finder.app");
    if (!st.ok()) return st;
    st = ensure_apfs_dir(apfs, "System", "/System/Applications/Utilities/Terminal.app");
    if (!st.ok()) return st;
    st = ensure_apfs_dir(apfs, "Cryptex", "/OS/System/Library");
    if (!st.ok()) return st;
    st = ensure_apfs_dir(apfs, "Update", "/Staging");
    if (!st.ok()) return st;
    st = ensure_apfs_dir(apfs, "Data", "/Users/" + user + "/Library");
    if (!st.ok()) return st;
    st = ensure_apfs_dir(apfs, "Data", "/Applications");
    if (!st.ok()) return st;

    report_progress(options, 65, "Writing identity, registry, and launchd overrides");
    st = write_registry_and_identity(state_dir, options.identity);
    if (!st.ok()) {
        return st;
    }

    st = save_drives_config_file((state_dir / "drives.conf").string(), options.windows_drives);
    if (!st.ok()) {
        return st;
    }

    const auto kv_text = format_identity_kv(options.identity);
    st = write_apfs_text(apfs, "System", "/System/Library/CoreServices/WinXNUIdentity.kv", kv_text);
    if (!st.ok()) return st;
    st = write_apfs_text(apfs, "Data", "/private/var/db/.AppleSetupDone", "1\n");
    if (!st.ok()) return st;
    st = write_apfs_text(apfs, "System", "/Library/LaunchDaemons/com.winxnu.overrides.plist",
                         build_pruned_launchd_plist());
    if (!st.ok()) return st;

    st = apfs.commit();
    if (!st.ok()) {
        return st;
    }

    InstallResult result;
    result.apfs_container_path = container_path;
    result.state_dir = state_dir;
    result.disc_info = disc_res.value();
    result.username = user;
    result.uid = 501;
    result.entries_unpacked = unpacked;

    if (options.register_dmg_handler) {
        report_progress(options, 80, "Registering HKCU .dmg file association");
        shell::DmgAssocOptions dmg_opts;
        dmg_opts.winxnu_exe_path = options.winxnu_exe_path;
        dmg_opts.classes_root_subkey = options.dmg_classes_root_subkey;
        dmg_opts.notify_shell = false;
        auto dmg_st = shell::register_dmg_handler(dmg_opts);
        if (!dmg_st.ok()) {
            return dmg_st;
        }
        result.dmg_registered = true;
    }

    if (options.sync_start_menu) {
        report_progress(options, 90, "Syncing Start Menu shortcuts");
        auto sm_st = sync_default_start_menu_shortcuts(
            options.winxnu_exe_path, options.start_menu_dir_override, options.winxnu_app_exe_path);
        if (!sm_st.ok()) {
            return sm_st;
        }
        result.start_menu_synced = true;
    }

    report_progress(options, 100, "Installation complete");
    return result;
}

} // namespace winxnu::installer
