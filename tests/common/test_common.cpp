#include "common/config.h"
#include "common/log.h"
#include "common/protocol.h"
#include "common/status.h"
#include "test_harness.h"

#include <cstdint>
#include <string>

WINXNU_TEST(status_and_result_ok) {
    winxnu::Status ok = winxnu::Status::Ok();
    CHECK(ok.ok());
    CHECK(static_cast<bool>(ok));
    CHECK_EQ(ok.code, winxnu::ErrorCode::Ok);

    winxnu::Result<int> r(42);
    REQUIRE(r.ok());
    CHECK(static_cast<bool>(r));
    CHECK_EQ(r.value(), 42);
    CHECK_EQ(*r, 42);

    winxnu::Result<std::string> s(std::string("winxnu"));
    REQUIRE(s.ok());
    CHECK_EQ(s->size(), std::size_t{6});
}

WINXNU_TEST(status_and_result_error) {
    winxnu::Status err = winxnu::Status::Error(winxnu::ErrorCode::InvalidArgument, "bad arg", 87u);
    CHECK(!err.ok());
    CHECK_EQ(err.code, winxnu::ErrorCode::InvalidArgument);
    CHECK_EQ(err.os_error, 87u);
    CHECK_EQ(err.message, std::string("bad arg"));

    winxnu::Result<int> r(err);
    CHECK(!r.ok());
    CHECK_EQ(r.status().code, winxnu::ErrorCode::InvalidArgument);
    CHECK_EQ(r.status().os_error, 87u);
}

WINXNU_TEST(log_mask_filtering) {
    const std::uint32_t saved = winxnu::log_get_mask();
    winxnu::log_set_console_enabled(false);

    winxnu::log_set_mask(winxnu::log_bit(winxnu::LogChannel::Error));
    CHECK(winxnu::log_enabled(winxnu::LogChannel::Error));
    CHECK(!winxnu::log_enabled(winxnu::LogChannel::Info));
    CHECK(!winxnu::log_enabled(winxnu::LogChannel::Jit));

    WINXNU_LOG(winxnu::LogChannel::Info, "suppressed %d", 1);
    WINXNU_LOG(winxnu::LogChannel::Error, "captured %s", "msg");

    winxnu::log_set_mask(winxnu::log_bit(winxnu::LogChannel::All));
    CHECK(winxnu::log_enabled(winxnu::LogChannel::MenuBar));
    CHECK(winxnu::log_enabled(winxnu::LogChannel::Dmg));

    winxnu::log_set_mask(saved);
    winxnu::log_set_console_enabled(true);
}

WINXNU_TEST(config_defaults_and_parse) {
    winxnu::SessionConfig defaults;
    CHECK_EQ(defaults.session_name, std::string("default"));
    CHECK(defaults.isolate_library);
    CHECK(defaults.dmg_mount_and_open);
    CHECK(!defaults.native_frame);
    CHECK_EQ(defaults.gpu_backend, winxnu::GpuBackend::SoftwareDComp);
    CHECK(winxnu::validate_config(defaults).ok());

    const char* argv[] = {
        "winxnu",
        "--root", "work/session",
        "--session=app-1",
        "--no-isolate-library",
        "--no-dmg-mount-and-open",
        "--native-frame",
        "--gpu=vulkan",
    };
    auto res = winxnu::parse_session_args(static_cast<int>(sizeof(argv) / sizeof(argv[0])), argv);
    REQUIRE(res.ok());
    CHECK_EQ(res->root_path, std::string("work/session"));
    CHECK_EQ(res->session_name, std::string("app-1"));
    CHECK(!res->isolate_library);
    CHECK(!res->dmg_mount_and_open);
    CHECK(res->native_frame);
    CHECK_EQ(res->gpu_backend, winxnu::GpuBackend::Vulkan);
}

WINXNU_TEST(config_rejects_invalid_args) {
    const char* bad_opt[] = {"winxnu", "--unknown"};
    CHECK(!winxnu::parse_session_args(2, bad_opt).ok());

    const char* bad_gpu[] = {"winxnu", "--gpu=metal"};
    CHECK(!winxnu::parse_session_args(2, bad_gpu).ok());

    const char* bad_session[] = {"winxnu", "--session", "bad/name"};
    CHECK(!winxnu::parse_session_args(3, bad_session).ok());
}

WINXNU_TEST(protocol_wire_layouts) {
    CHECK_EQ(winxnu::kProtocolMagic, 0x554E5857u);
    CHECK_EQ(winxnu::kProtocolVersion, std::uint16_t{1});
    CHECK_EQ(sizeof(winxnu::BrokerMsgHeader), std::size_t{16});
    CHECK_EQ(sizeof(winxnu::WmMsgHeader), std::size_t{24});
    CHECK_EQ(sizeof(winxnu::DmgMountReq), std::size_t{24});
    CHECK_EQ(sizeof(winxnu::DmgMountResp), std::size_t{32});
    CHECK_EQ(sizeof(winxnu::GpuMsgHeader), std::size_t{24});
    CHECK_EQ(sizeof(winxnu::AudioMsgHeader), std::size_t{24});

    winxnu::BrokerMsgHeader hdr{};
    hdr.magic = winxnu::kProtocolMagic;
    hdr.version = winxnu::kProtocolVersion;
    hdr.kind = 7;
    hdr.payload_size = 64;
    hdr.sequence_id = 42;
    CHECK_EQ(hdr.magic, winxnu::kProtocolMagic);
    CHECK_EQ(hdr.sequence_id, 42u);
}

WINXNU_TEST(drives_config_parse_serialize_and_cli) {
    winxnu::WindowsDrivesConfig dcfg;
    const std::string text =
        "# Sample drives.conf\n"
        "mount_root = /WinDrives\n"
        "expose_in_volumes = false\n"
        "default_visible = true\n"
        "default_read_only = false\n"
        "drive.c = ro\n"
        "drive.D = rw\n"
        "drive.e = hidden,ro\n";
    REQUIRE(winxnu::parse_drives_config(text, dcfg).ok());
    CHECK_EQ(dcfg.mount_root, std::string("/WinDrives"));
    CHECK(!dcfg.expose_in_volumes);
    CHECK(dcfg.is_drive_visible('C'));
    CHECK(dcfg.is_drive_read_only('c'));
    CHECK(dcfg.is_drive_visible('D'));
    CHECK(!dcfg.is_drive_read_only('D'));
    CHECK(!dcfg.is_drive_visible('E'));
    CHECK(dcfg.is_drive_read_only('E'));

    const std::string serialized = winxnu::serialize_drives_config(dcfg);
    winxnu::WindowsDrivesConfig roundtrip;
    REQUIRE(winxnu::parse_drives_config(serialized, roundtrip).ok());
    CHECK_EQ(roundtrip.mount_root, dcfg.mount_root);
    CHECK_EQ(roundtrip.expose_in_volumes, dcfg.expose_in_volumes);
    CHECK(roundtrip.is_drive_read_only('C'));
    CHECK(!roundtrip.is_drive_visible('E'));

    const char* argv[] = {
        "winxnu",
        "--windows-mount=/Win",
        "--no-volumes-drives",
        "--drives-hide=E,F",
        "--drives-ro=C,E",
        "--drives-rw=D",
        "--no-swap-ctrl-cmd",
    };
    auto res = winxnu::parse_session_args(static_cast<int>(sizeof(argv) / sizeof(argv[0])), argv);
    REQUIRE(res.ok());
    CHECK_EQ(res->windows_drives.mount_root, std::string("/Win"));
    CHECK(!res->windows_drives.expose_in_volumes);
    CHECK(!res->swap_ctrl_cmd);
    CHECK(!res->windows_drives.is_drive_visible('E'));
    CHECK(res->windows_drives.is_drive_read_only('C'));
    CHECK(!res->windows_drives.is_drive_read_only('D'));

    winxnu::SessionConfig bad_root;
    bad_root.windows_drives.mount_root = "/";
    CHECK(!winxnu::validate_config(bad_root).ok());
    bad_root.windows_drives.mount_root = "Windows";
    CHECK(!winxnu::validate_config(bad_root).ok());
    bad_root.windows_drives.mount_root = "/Win\\Bad";
    CHECK(!winxnu::validate_config(bad_root).ok());
}
