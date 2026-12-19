#include "pal/fs_win.h"
#include "pal/io_win.h"
#include "pal/veh_win.h"

#include "test_harness.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

fs::path make_temp_dir(const char* tag) {
    wchar_t tmp[MAX_PATH];
    const DWORD len = GetTempPathW(MAX_PATH, tmp);
    fs::path base(std::wstring(tmp, len));
    fs::path dir = base / (std::string("winxnu_test_") + tag + "_" + std::to_string(GetCurrentProcessId()));
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    return dir;
}

} // namespace

WINXNU_TEST(vfs_known_folders_and_isolation) {
    const fs::path root = make_temp_dir("vfs_init");

    winxnu::SessionConfig cfg{};
    cfg.root_path = root.string();
    cfg.isolate_library = true;

    winxnu::pal::UnifiedVfs vfs;
    REQUIRE(vfs.init(cfg).ok());
    REQUIRE(!vfs.windows_user().empty());

    const std::string home = "/Users/" + vfs.windows_user();

    auto desktop = vfs.resolve_darwin_to_win(home + "/Desktop");
    REQUIRE(desktop.ok());
    CHECK_EQ(desktop->kind, winxnu::pal::VfsTargetKind::HostPath);
    CHECK(!desktop->win_path.empty());

    auto home_res = vfs.resolve_darwin_to_win(home);
    REQUIRE(home_res.ok());
    CHECK_EQ(home_res->kind, winxnu::pal::VfsTargetKind::HostPath);
    CHECK(!home_res->win_path.empty());

    auto movies = vfs.resolve_darwin_to_win(home + "/Movies");
    REQUIRE(movies.ok());
    CHECK_EQ(movies->kind, winxnu::pal::VfsTargetKind::HostPath);
    CHECK(!movies->win_path.empty());

    auto lib = vfs.resolve_darwin_to_win(home + "/Library/Preferences/test.plist");
    REQUIRE(lib.ok());
    CHECK_EQ(lib->kind, winxnu::pal::VfsTargetKind::HostPath);
    CHECK(lib->win_path.find(root.string()) == 0);
    CHECK(lib->win_path.find("Library\\Preferences\\test.plist") != std::string::npos);

    auto vol_c = vfs.resolve_darwin_to_win("/Volumes/C/Windows");
    REQUIRE(vol_c.ok());
    CHECK_EQ(vol_c->win_path, std::string("C:\\Windows"));

    auto rev = vfs.resolve_win_to_darwin(lib->win_path);
    REQUIRE(rev.ok());
    CHECK_EQ(rev.value(), home + "/Library/Preferences/test.plist");

    auto rev_c = vfs.resolve_win_to_darwin("C:\\Windows");
    REQUIRE(rev_c.ok());
    CHECK_EQ(rev_c.value(), std::string("/Windows/C/Windows"));

    std::error_code ec;
    fs::remove_all(root, ec);
}

WINXNU_TEST(vfs_windows_drives_visibility_and_ro) {
    const fs::path root = make_temp_dir("vfs_drives");

    winxnu::SessionConfig cfg{};
    cfg.root_path = root.string();
    cfg.isolate_library = true;
    cfg.windows_drives.set_drive_policy('C', true, true); // C: visible, read-only

    winxnu::pal::UnifiedVfs vfs;
    REQUIRE(vfs.init(cfg).ok());

    auto win_root = vfs.resolve_darwin_to_win("/Windows");
    REQUIRE(win_root.ok());
    CHECK_EQ(win_root->kind, winxnu::pal::VfsTargetKind::WindowsRootDir);
    CHECK(win_root->read_only);

    auto wc_upper = vfs.resolve_darwin_to_win("/Windows/C/Windows");
    REQUIRE(wc_upper.ok());
    CHECK_EQ(wc_upper->kind, winxnu::pal::VfsTargetKind::HostPath);
    CHECK_EQ(wc_upper->win_path, std::string("C:\\Windows"));
    CHECK_EQ(wc_upper->drive_letter, 'C');
    CHECK(wc_upper->read_only);

    auto wc_lower = vfs.resolve_darwin_to_win("/Windows/c/Windows");
    REQUIRE(wc_lower.ok());
    CHECK_EQ(wc_lower->kind, winxnu::pal::VfsTargetKind::HostPath);
    CHECK_EQ(wc_lower->win_path, std::string("C:\\Windows"));
    CHECK(wc_lower->read_only);

    auto vc = vfs.resolve_darwin_to_win("/Volumes/C/Windows");
    REQUIRE(vc.ok());
    CHECK_EQ(vc->kind, winxnu::pal::VfsTargetKind::HostPath);
    CHECK(vc->read_only);

    // User profile Known Folder stays read-write even when C: is read-only.
    const std::string home = "/Users/" + vfs.windows_user();
    auto desktop = vfs.resolve_darwin_to_win(home + "/Desktop");
    REQUIRE(desktop.ok());
    CHECK(!desktop->read_only);
    CHECK_EQ(desktop->drive_letter, '\0');

    // Live update: hide C: and disable /Volumes exposure.
    winxnu::WindowsDrivesConfig updated = vfs.drives_config();
    updated.set_drive_visibility('C', false);
    updated.expose_in_volumes = false;
    REQUIRE(vfs.update_drives_config(updated).ok());

    auto hidden_wc = vfs.resolve_darwin_to_win("/Windows/C/Windows");
    REQUIRE(hidden_wc.ok());
    CHECK_EQ(hidden_wc->kind, winxnu::pal::VfsTargetKind::HiddenDrive);

    auto hidden_vc = vfs.resolve_darwin_to_win("/Volumes/C/Windows");
    REQUIRE(hidden_vc.ok());
    CHECK_EQ(hidden_vc->kind, winxnu::pal::VfsTargetKind::HiddenDrive);

    std::error_code ec;
    fs::remove_all(root, ec);
}

WINXNU_TEST(vfs_pua_escape_dev_and_dmg) {
    const fs::path root = make_temp_dir("vfs_pua");

    winxnu::SessionConfig cfg{};
    cfg.root_path = root.string();
    cfg.isolate_library = true;

    winxnu::pal::UnifiedVfs vfs;
    REQUIRE(vfs.init(cfg).ok());

    const std::string tricky = "a:b*c?d\"e<f>g|h";
    const std::string esc = winxnu::pal::UnifiedVfs::escape_pua_component(tricky);
    CHECK(esc != tricky);
    CHECK_EQ(winxnu::pal::UnifiedVfs::unescape_pua_component(esc), tricky);

    const std::string darwin_tricky = "/tmp/" + tricky;
    auto fwd = vfs.resolve_darwin_to_win(darwin_tricky);
    REQUIRE(fwd.ok());
    CHECK(fwd->win_path.find(esc) != std::string::npos);

    auto back = vfs.resolve_win_to_darwin(fwd->win_path);
    REQUIRE(back.ok());
    CHECK_EQ(back.value(), darwin_tricky);

    auto dev = vfs.resolve_darwin_to_win("/dev/null");
    REQUIRE(dev.ok());
    CHECK_EQ(dev->kind, winxnu::pal::VfsTargetKind::SyntheticDev);

    vfs.set_dmg_resolver([](std::string_view name, std::string_view sub, winxnu::pal::VfsResolution& out) {
        if (name == "TestInstaller") {
            out.darwin_path = std::string("/Volumes/TestInstaller") + std::string(sub);
            return true;
        }
        return false;
    });

    auto dmg = vfs.resolve_darwin_to_win("/Volumes/TestInstaller/App.app");
    REQUIRE(dmg.ok());
    CHECK_EQ(dmg->kind, winxnu::pal::VfsTargetKind::KernelDmg);

    std::error_code ec;
    fs::remove_all(root, ec);
}

WINXNU_TEST(vfs_ntfs_ads_xattr_and_meta) {
    const fs::path root = make_temp_dir("vfs_ads");
    const fs::path file = root / "sample.bin";
    {
        std::ofstream ofs(file, std::ios::binary);
        ofs << "hello";
    }
    const std::string path_str = file.string();

    const std::string payload = "com.apple.quarantine-value";
    REQUIRE(winxnu::pal::set_xattr(
        path_str, "com.apple.quarantine",
        reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size()).ok());

    auto got = winxnu::pal::get_xattr(path_str, "com.apple.quarantine");
    REQUIRE(got.ok());
    const std::string got_str(reinterpret_cast<const char*>(got->data()), got->size());
    CHECK_EQ(got_str, payload);

    auto names = winxnu::pal::list_xattr(path_str);
    REQUIRE(names.ok());
    bool found = false;
    for (const auto& n : names.value()) {
        if (n == "com.apple.quarantine") {
            found = true;
        }
    }
    CHECK(found);

    REQUIRE(winxnu::pal::remove_xattr(path_str, "com.apple.quarantine").ok());
    CHECK(!winxnu::pal::get_xattr(path_str, "com.apple.quarantine").ok());

    winxnu::pal::PosixMeta meta{};
    meta.mode = 0100755u;
    meta.uid = 502u;
    meta.gid = 20u;
    meta.flags = 0x10u;
    REQUIRE(winxnu::pal::set_posix_meta(path_str, meta).ok());

    auto meta_got = winxnu::pal::get_posix_meta(path_str);
    REQUIRE(meta_got.ok());
    CHECK_EQ(meta_got->mode, 0100755u);
    CHECK_EQ(meta_got->uid, 502u);
    CHECK_EQ(meta_got->gid, 20u);
    CHECK_EQ(meta_got->flags, 0x10u);

    std::error_code ec;
    fs::remove_all(root, ec);
}

WINXNU_TEST(event_loop_user_timer_vnode_proc) {
    winxnu::pal::EventLoop loop;
    REQUIRE(loop.init().ok());

    // UserEvent
    REQUIRE(loop.post_user(42, 0xABCDu, 7u).ok());
    winxnu::pal::EventItem item{};
    auto r = loop.poll_one(item, 500);
    REQUIRE(r.ok() && r.value());
    CHECK_EQ(item.kind, winxnu::pal::EventKind::User);
    CHECK_EQ(item.id, std::uint64_t{42});
    CHECK_EQ(item.userdata, std::uint64_t{0xABCDu});
    CHECK_EQ(item.flags, 7u);

    // TimerEvent (20 ms one-shot)
    auto tid = loop.add_timer(20'000'000ull, 0ull, 0x1234u);
    REQUIRE(tid.ok());
    r = loop.poll_one(item, 1000);
    REQUIRE(r.ok() && r.value());
    CHECK_EQ(item.kind, winxnu::pal::EventKind::Timer);
    CHECK_EQ(item.id, tid.value());
    CHECK_EQ(item.userdata, std::uint64_t{0x1234u});
    CHECK(loop.cancel_timer(tid.value()).ok());

    // VnodeEvent
    const fs::path dir = make_temp_dir("vnode_watch");
    auto vid = loop.watch_directory(dir.string(), false, 0, 0x5555u);
    REQUIRE(vid.ok());
    {
        std::ofstream ofs(dir / "created.txt");
        ofs << "hi";
    }
    r = loop.poll_one(item, 2000);
    REQUIRE(r.ok() && r.value());
    CHECK_EQ(item.kind, winxnu::pal::EventKind::Vnode);
    CHECK_EQ(item.id, vid.value());
    CHECK_EQ(item.userdata, std::uint64_t{0x5555u});
    CHECK(loop.cancel_directory_watch(vid.value()).ok());
    std::error_code ec;
    fs::remove_all(dir, ec);

    // ProcExitEvent (drain any leftover Vnode notifications before deadline)
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    wchar_t cmdline[] = L"cmd.exe /c exit 0";
    REQUIRE(CreateProcessW(nullptr, cmdline, nullptr, nullptr, FALSE,
                           CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi) != FALSE);
    auto pid_watch = loop.watch_process_exit(pi.hProcess, 0x9999u);
    REQUIRE(pid_watch.ok());
    bool got_proc_exit = false;
    for (int attempt = 0; attempt < 16; ++attempt) {
        r = loop.poll_one(item, 5000);
        REQUIRE(r.ok() && r.value());
        if (item.kind == winxnu::pal::EventKind::ProcExit) {
            got_proc_exit = true;
            break;
        }
    }
    REQUIRE(got_proc_exit);
    CHECK_EQ(item.kind, winxnu::pal::EventKind::ProcExit);
    CHECK_EQ(item.id, pid_watch.value());
    CHECK_EQ(item.userdata, std::uint64_t{0x9999u});
    CHECK(loop.cancel_process_watch(pid_watch.value()).ok());
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    loop.shutdown();
}

WINXNU_TEST(event_loop_af_unix_readiness) {
    const fs::path dir = make_temp_dir("af_unix");
    const std::string sock_path = (dir / "test.sock").string();

    auto srv = winxnu::pal::af_unix_listen(sock_path);
    REQUIRE(srv.ok());

    winxnu::pal::EventLoop loop;
    REQUIRE(loop.init().ok());

    auto watch_id = loop.watch_socket(srv.value(), winxnu::pal::SocketInterest::Read, 0x7777u);
    REQUIRE(watch_id.ok());

    std::atomic<bool> connected{false};
    std::thread client_thread([&]() {
        auto cli = winxnu::pal::af_unix_connect(sock_path);
        if (cli.ok()) {
            connected.store(true, std::memory_order_relaxed);
            winxnu::pal::af_unix_close(cli.value());
        }
    });

    winxnu::pal::EventItem item{};
    auto r = loop.poll_one(item, 2000);
    REQUIRE(r.ok() && r.value());
    CHECK_EQ(item.kind, winxnu::pal::EventKind::Socket);
    CHECK_EQ(item.id, watch_id.value());
    CHECK((item.flags & static_cast<std::uint32_t>(winxnu::pal::SocketInterest::Read)) != 0u);

    auto accepted = winxnu::pal::af_unix_accept(srv.value());
    if (accepted.ok()) {
        winxnu::pal::af_unix_close(accepted.value());
    }

    client_thread.join();
    CHECK(connected.load(std::memory_order_relaxed));

    CHECK(loop.cancel_socket_watch(watch_id.value()).ok());
    winxnu::pal::af_unix_close(srv.value());
    loop.shutdown();

    std::error_code ec;
    fs::remove_all(dir, ec);
}

WINXNU_TEST(veh_manager_access_violation_recovery) {
    auto& veh = winxnu::pal::VehManager::instance();
    REQUIRE(veh.install().ok());
    REQUIRE(veh.is_installed());

    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    const std::size_t page_size = si.dwPageSize;

    void* page = VirtualAlloc(nullptr, page_size, MEM_RESERVE | MEM_COMMIT, PAGE_NOACCESS);
    REQUIRE(page != nullptr);

    std::atomic<bool> handled{false};
    winxnu::pal::FaultKind seen_kind = winxnu::pal::FaultKind::Unknown;

    auto rid = veh.register_range(
        reinterpret_cast<std::uintptr_t>(page),
        page_size,
        [&](const winxnu::pal::FaultInfo& info) {
            seen_kind = info.kind;
            DWORD old_prot = 0;
            VirtualProtect(page, page_size, PAGE_READWRITE, &old_prot);
            handled.store(true, std::memory_order_relaxed);
            return winxnu::pal::VehAction::ContinueExecution;
        });
    REQUIRE(rid.ok());

    volatile std::uint32_t* ptr = static_cast<volatile std::uint32_t*>(page);
    *ptr = 0x12345678u;

    CHECK(handled.load(std::memory_order_relaxed));
    CHECK_EQ(seen_kind, winxnu::pal::FaultKind::AccessViolationWrite);
    CHECK_EQ(*ptr, 0x12345678u);

    CHECK(veh.unregister_range(rid.value()).ok());
    VirtualFree(page, 0, MEM_RELEASE);
    veh.uninstall();
}
