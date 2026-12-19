#include "test_harness.h"

#include "fs_images/apfs_rw.h"
#include "installer/cache_prep.h"
#include "installer/disc_detect.h"
#include "installer/registry_prep.h"
#include "installer/root_config.h"
#include "installer/updater.h"
#include "shell_ext/start_menu.h"

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::filesystem::path make_temp_dir(const char* name) {
    auto dir = std::filesystem::temp_directory_path() / "winxnu_installer_tests" / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

void write_binary(const std::filesystem::path& path, const std::vector<unsigned char>& data) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

} // namespace

WINXNU_TEST(disc_detect_all_formats) {
    auto dir = make_temp_dir("disc_detect");

    // .pkg (XAR header)
    auto pkg_path = dir / "InstallAssistant.pkg";
    write_binary(pkg_path, {'x', 'a', 'r', '!', 0, 28, 0, 1});
    auto r_pkg = winxnu::installer::detect_disc_source(pkg_path);
    REQUIRE(r_pkg.ok());
    CHECK_EQ(r_pkg->kind, winxnu::installer::DiscSourceKind::Pkg);
    CHECK(r_pkg->has_xar_header);

    // .dmg (UDIF koly trailer)
    auto dmg_path = dir / "macOS.dmg";
    std::vector<unsigned char> dmg_bytes(1024, 0);
    std::memcpy(dmg_bytes.data() + 512, "koly", 4);
    write_binary(dmg_path, dmg_bytes);
    auto r_dmg = winxnu::installer::detect_disc_source(dmg_path);
    REQUIRE(r_dmg.ok());
    CHECK_EQ(r_dmg->kind, winxnu::installer::DiscSourceKind::Dmg);
    CHECK(r_dmg->has_koly_trailer);

    // .iso (ISO 9660 PVD at sector 16)
    auto iso_path = dir / "macOS.iso";
    std::vector<unsigned char> iso_bytes(17u * 2048u, 0);
    std::memcpy(iso_bytes.data() + 16u * 2048u + 1u, "CD001", 5);
    write_binary(iso_path, iso_bytes);
    auto r_iso = winxnu::installer::detect_disc_source(iso_path);
    REQUIRE(r_iso.ok());
    CHECK_EQ(r_iso->kind, winxnu::installer::DiscSourceKind::Iso);
    CHECK(r_iso->has_iso_pvd);

    // .ipsw (ZIP signature)
    auto ipsw_path = dir / "UniversalMac.ipsw";
    write_binary(ipsw_path, {'P', 'K', 0x03, 0x04, 0x14, 0x00});
    auto r_ipsw = winxnu::installer::detect_disc_source(ipsw_path);
    REQUIRE(r_ipsw.ok());
    CHECK_EQ(r_ipsw->kind, winxnu::installer::DiscSourceKind::Ipsw);
    CHECK(r_ipsw->has_zip_signature);

    // .app bundle directory
    auto app_dir = dir / "Install macOS.app" / "Contents" / "SharedSupport";
    std::filesystem::create_directories(app_dir);
    auto r_app = winxnu::installer::detect_disc_source(dir / "Install macOS.app");
    REQUIRE(r_app.ok());
    CHECK_EQ(r_app->kind, winxnu::installer::DiscSourceKind::AppBundle);

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

WINXNU_TEST(registry_and_identity_m6_mac_mini) {
    auto dir = make_temp_dir("registry");
    auto id = winxnu::installer::default_m6_mac_mini_identity();
    CHECK_EQ(id.model, std::string("Mac18,5"));
    CHECK_EQ(id.model_number, std::string("A3534"));
    CHECK_EQ(id.soc, std::string("Apple M6"));
    CHECK_EQ(id.form_factor, std::string("desktop"));
    CHECK_EQ(id.syscfg_header, std::string("syscfg-v2-data"));

    auto st = winxnu::installer::write_registry_and_identity(dir, id);
    REQUIRE(st.ok());
    CHECK(std::filesystem::exists(dir / "registry.bin"));
    CHECK(std::filesystem::exists(dir / "identity.kv"));

    std::ifstream in(dir / "registry.bin", std::ios::binary);
    char hdr[16]{};
    in.read(hdr, 16);
    CHECK_EQ(std::string(hdr, 14), std::string("syscfg-v2-data"));

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

WINXNU_TEST(cache_prep_validates_and_writes_manifest) {
    auto dir = make_temp_dir("cache_prep");
    std::vector<unsigned char> cache_bytes(128, 0);
    std::memcpy(cache_bytes.data(), "dyld_v1  arm64e", 15);
    cache_bytes[16] = 0x40; // mapping_offset = 64
    cache_bytes[20] = 0x03; // mapping_count = 3
    for (int i = 0; i < 16; ++i) {
        cache_bytes[88 + i] = static_cast<unsigned char>(i + 1);
    }
    auto cache_path = dir / "dyld_shared_cache_arm64e";
    write_binary(cache_path, cache_bytes);

    auto manifest_path = dir / "dyld_manifest.kv";
    auto st = winxnu::installer::prepare_dyld_cache(cache_path, manifest_path);
    REQUIRE(st.ok());
    CHECK(std::filesystem::exists(manifest_path));

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

WINXNU_TEST(install_update_rollback_and_simulated_reboot) {
    auto dir = make_temp_dir("install_update");
    auto pkg_path = dir / "InstallAssistant.pkg";
    write_binary(pkg_path, {'x', 'a', 'r', '!', 0, 28, 0, 1});
    auto apfs_dir = dir / "apfs";
    auto sm_dir = dir / "start_menu";

    winxnu::installer::InstallOptions iopts;
    iopts.disc_path = pkg_path;
    iopts.apfs_dir = apfs_dir;
    iopts.winxnu_exe_path = "winxnu.exe";
    iopts.start_menu_dir_override = sm_dir;
    iopts.username = "tester";
    iopts.register_dmg_handler = false;
    iopts.sync_start_menu = true;
    iopts.windows_drives.mount_root = "/mnt";
    iopts.windows_drives.set_drive_visibility('D', false);
    iopts.windows_drives.set_drive_read_only('C', true);

    auto ires = winxnu::installer::install_from_disc(iopts);
    REQUIRE(ires.ok());
    CHECK(std::filesystem::exists(ires->apfs_container_path));
    CHECK(std::filesystem::exists(ires->state_dir / "registry.bin"));
    CHECK(std::filesystem::exists(ires->state_dir / "identity.kv"));
    CHECK(std::filesystem::exists(ires->state_dir / "drives.conf"));
    CHECK(ires->start_menu_synced);

    winxnu::WindowsDrivesConfig loaded_drives;
    auto loaded_st = winxnu::load_drives_config_file((ires->state_dir / "drives.conf").string(), loaded_drives);
    REQUIRE(loaded_st.ok());
    CHECK_EQ(loaded_drives.mount_root, std::string("/mnt"));
    CHECK(!loaded_drives.is_drive_visible('D'));
    CHECK(loaded_drives.is_drive_read_only('C'));

    winxnu::shell::StartMenuManager mgr("winxnu.exe", sm_dir);
    auto shortcuts = mgr.list_shortcuts();
    REQUIRE(shortcuts.ok());
    CHECK(shortcuts->size() >= 1);
    CHECK(std::filesystem::exists(sm_dir / L"WinXNU Settings.lnk"));

    // Simulated reboot + rollback on injected failure
    winxnu::installer::SimulatedRebootStateMachine sm;
    winxnu::installer::UpdateOptions uopts;
    uopts.apfs_container_path = ires->apfs_container_path;
    uopts.state_dir = ires->state_dir;
    uopts.update_disc_path = pkg_path;
    uopts.start_menu_dir_override = sm_dir;
    uopts.inject_failure_for_rollback = true;
    uopts.snapshot_name = "pre-update-rb";

    auto rb_res = winxnu::installer::apply_macos_update(uopts, &sm);
    REQUIRE(rb_res.ok());
    CHECK(rb_res->rolled_back);
    CHECK_EQ(rb_res->final_reboot_state, winxnu::installer::RebootState::Failed);

    // Successful update + simulated reboot
    winxnu::installer::SimulatedRebootStateMachine sm_ok;
    uopts.inject_failure_for_rollback = false;
    uopts.snapshot_name = "pre-update-ok";
    uopts.new_identity.os_build = "26D99";
    auto ok_res = winxnu::installer::apply_macos_update(uopts, &sm_ok);
    REQUIRE(ok_res.ok());
    CHECK(!ok_res->rolled_back);
    CHECK_EQ(ok_res->final_reboot_state, winxnu::installer::RebootState::Booted);
    CHECK_EQ(sm_ok.reboot_count(), 1u);

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}
