// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_harness.h"

#include "common/config.h"
#include "fs_images/apfs_rw.h"
#include "kernel/bsd.h"
#include "kernel/darwin.h"
#include "kernel/dmg_vfs.h"
#include "kernel/kernel_ctx.h"
#include "kernel/vfs_router.h"
#include "pal/fs_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using namespace winxnu;
using namespace winxnu::kernel;

namespace {

std::filesystem::path make_temp_dir(const char* suffix) {
    auto p = std::filesystem::temp_directory_path() / suffix;
    std::filesystem::create_directories(p);
    return p;
}

// Builds a minimal valid ISO9660 image containing /HELLO.TXT with the given contents.
std::vector<std::uint8_t> build_test_iso(const std::string& vol_id, const std::string& file_data) {
    constexpr std::size_t kSec = 2048;
    constexpr std::uint32_t kPvdLba = 16;
    constexpr std::uint32_t kTermLba = 17;
    constexpr std::uint32_t kRootDirLba = 18;
    constexpr std::uint32_t kFileLba = 19;
    constexpr std::uint32_t kTotalSectors = 20;

    std::vector<std::uint8_t> img(kTotalSectors * kSec, 0);

    auto write_le_be_u32 = [](std::uint8_t* p, std::uint32_t v) {
        std::memcpy(p, &v, 4);
        p[4] = static_cast<std::uint8_t>((v >> 24) & 0xFF);
        p[5] = static_cast<std::uint8_t>((v >> 16) & 0xFF);
        p[6] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
        p[7] = static_cast<std::uint8_t>(v & 0xFF);
    };
    auto write_le_be_u16 = [](std::uint8_t* p, std::uint16_t v) {
        std::memcpy(p, &v, 2);
        p[2] = static_cast<std::uint8_t>((v >> 8) & 0xFF);
        p[3] = static_cast<std::uint8_t>(v & 0xFF);
    };

    // Primary Volume Descriptor at LBA 16
    std::uint8_t* pvd = img.data() + kPvdLba * kSec;
    pvd[0] = 1; // Primary
    std::memcpy(pvd + 1, "CD001", 5);
    pvd[6] = 1; // Version
    std::memset(pvd + 40, ' ', 32);
    std::memcpy(pvd + 40, vol_id.data(), std::min<std::size_t>(vol_id.size(), 32));
    write_le_be_u32(pvd + 80, kTotalSectors);
    write_le_be_u16(pvd + 128, static_cast<std::uint16_t>(kSec));

    // Root directory record at offset 156 (34 bytes)
    std::uint8_t* rrec = pvd + 156;
    rrec[0] = 34;
    write_le_be_u32(rrec + 2, kRootDirLba);
    write_le_be_u32(rrec + 10, static_cast<std::uint32_t>(kSec));
    rrec[25] = 0x02; // directory
    rrec[32] = 1;
    rrec[33] = 0;

    // Volume Descriptor Set Terminator at LBA 17
    std::uint8_t* term = img.data() + kTermLba * kSec;
    term[0] = 255;
    std::memcpy(term + 1, "CD001", 5);
    term[6] = 1;

    // Root directory sector at LBA 18
    std::uint8_t* dir = img.data() + kRootDirLba * kSec;
    std::size_t off = 0;

    // "."
    dir[off + 0] = 34;
    write_le_be_u32(dir + off + 2, kRootDirLba);
    write_le_be_u32(dir + off + 10, static_cast<std::uint32_t>(kSec));
    dir[off + 25] = 0x02;
    dir[off + 32] = 1;
    dir[off + 33] = 0;
    off += 34;

    // ".."
    dir[off + 0] = 34;
    write_le_be_u32(dir + off + 2, kRootDirLba);
    write_le_be_u32(dir + off + 10, static_cast<std::uint32_t>(kSec));
    dir[off + 25] = 0x02;
    dir[off + 32] = 1;
    dir[off + 33] = 1;
    off += 34;

    // "HELLO.TXT;1"
    const std::string fname = "HELLO.TXT;1";
    const std::uint8_t reclen = static_cast<std::uint8_t>(33 + fname.size() + ((fname.size() % 2 == 0) ? 1 : 0));
    dir[off + 0] = reclen;
    write_le_be_u32(dir + off + 2, kFileLba);
    write_le_be_u32(dir + off + 10, static_cast<std::uint32_t>(file_data.size()));
    dir[off + 25] = 0x00; // regular file
    dir[off + 32] = static_cast<std::uint8_t>(fname.size());
    std::memcpy(dir + off + 33, fname.data(), fname.size());

    // File contents at LBA 19
    std::memcpy(img.data() + kFileLba * kSec, file_data.data(), std::min(file_data.size(), kSec));
    return img;
}

} // namespace

WINXNU_TEST(VfsRouter_OverlayAndLibraryFallthrough) {
    pal::UnifiedVfs vfs;
    SessionConfig cfg;
    const auto dir = make_temp_dir("winxnu_test_vfs_router");
    cfg.root_path = dir.string();
    REQUIRE(vfs.init(cfg).ok());

    const std::string user = vfs.windows_user();
    REQUIRE(!user.empty());

    VfsRouter router(&vfs, nullptr, nullptr);

    // Desktop overlay
    const auto desk = router.route("/Users/" + user + "/Desktop/notes.txt");
    CHECK_EQ(static_cast<int>(desk.kind), static_cast<int>(VfsRouteKind::HostOverlay));
    CHECK(!desk.win_path.empty());

    // ~/Library MUST fall through to APFS Data volume!
    const auto lib = router.route("/Users/" + user + "/Library/Preferences/com.apple.plist");
    CHECK_EQ(static_cast<int>(lib.kind), static_cast<int>(VfsRouteKind::Apfs));
    CHECK_EQ(lib.apfs_volume, std::string("Data"));

    // /Volumes/C maps to HostOverlay
    const auto vol_c = router.route("/Volumes/C/Windows");
    CHECK_EQ(static_cast<int>(vol_c.kind), static_cast<int>(VfsRouteKind::HostOverlay));

    // /dev/null maps to SyntheticDev
    const auto dev_null = router.route("/dev/null");
    CHECK_EQ(static_cast<int>(dev_null.kind), static_cast<int>(VfsRouteKind::SyntheticDev));

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

WINXNU_TEST(Bsd_ApfsOpenWriteReadCloneAndStatfs) {
    const auto dir = make_temp_dir("winxnu_test_bsd_apfs");
    const auto apfs_path = dir / "root.apfs";
    std::error_code ec;
    std::filesystem::remove(apfs_path, ec);

    auto apfs_res = fs::ApfsRwContainer::create(apfs_path.wstring());
    REQUIRE(apfs_res.ok());
    auto apfs = std::move(apfs_res.value());

    VfsRouter router(nullptr, nullptr, &apfs);
    BsdSubsystem bsd;
    KernelContext ctx;
    ctx.apfs = &apfs;
    ctx.vfs_router = &router;
    ctx.bsd = &bsd;

    // Create /tmp and write /tmp/hello.txt
    CHECK_EQ(bsd.sys_mkdir(ctx, "/tmp", 0755).err, 0);
    auto open_w = bsd.sys_open(ctx, "/tmp/hello.txt", darwin::O_RDWR_ | darwin::O_CREAT_ | darwin::O_TRUNC_, 0644);
    REQUIRE_EQ(open_w.err, 0);
    const int fd = static_cast<int>(open_w.v0);

    const char* msg = "Hello APFS from WinXNU!";
    auto wr = bsd.sys_write(ctx, fd, msg, std::strlen(msg));
    CHECK_EQ(wr.err, 0);
    CHECK_EQ(wr.v0, std::strlen(msg));
    CHECK_EQ(bsd.sys_close(fd).err, 0);

    // Clonefileat
    auto cl = bsd.sys_clonefileat(ctx, darwin::AT_FDCWD_, "/tmp/hello.txt", darwin::AT_FDCWD_, "/tmp/clone.txt", 0);
    CHECK_EQ(cl.err, 0);

    // Read clone back
    auto open_r = bsd.sys_open(ctx, "/tmp/clone.txt", darwin::O_RDONLY_, 0);
    REQUIRE_EQ(open_r.err, 0);
    char buf[64]{};
    auto rd = bsd.sys_read(ctx, static_cast<int>(open_r.v0), buf, sizeof(buf) - 1);
    CHECK_EQ(rd.err, 0);
    CHECK_EQ(std::string(buf), std::string(msg));
    CHECK_EQ(bsd.sys_close(static_cast<int>(open_r.v0)).err, 0);

    // statfs64 reports "apfs" + real host drive space
    darwin::DarwinStatfs64 sfs{};
    CHECK_EQ(bsd.sys_statfs64(ctx, "/", &sfs).err, 0);
    CHECK_EQ(std::string(sfs.f_fstypename), std::string("apfs"));
    CHECK(sfs.f_blocks > 0);
    CHECK(sfs.f_bsize == 4096);

    apfs.close();
    std::filesystem::remove_all(dir, ec);
}

WINXNU_TEST(DmgVfs_MountReadUnmountReleasesLock) {
    const auto dir = make_temp_dir("winxnu_test_dmg_vfs");
    const auto iso_path = dir / "test_vol.iso";
    const std::string payload = "WinXNU DMG VFS payload";
    const auto bytes = build_test_iso("TESTVOL", payload);
    {
        std::ofstream ofs(iso_path, std::ios::binary | std::ios::trunc);
        REQUIRE(ofs.is_open());
        ofs.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    DmgVfs dmg;
    VfsRouter router(nullptr, &dmg, nullptr);
    BsdSubsystem bsd;
    KernelContext ctx;
    ctx.dmg_vfs = &dmg;
    ctx.vfs_router = &router;
    ctx.bsd = &bsd;

    auto mres = dmg.mount_dmg(iso_path.string());
    REQUIRE(mres.ok());
    CHECK_EQ(mres.value().mount_point, std::string("/Volumes/TESTVOL"));
    CHECK(dmg.is_volume_mounted("TESTVOL"));

    // Read file through BSD syscall routed via VfsRouter -> DmgVfs
    auto ores = bsd.sys_open(ctx, "/Volumes/TESTVOL/HELLO.TXT", darwin::O_RDONLY_, 0);
    REQUIRE_EQ(ores.err, 0);
    char buf[64]{};
    auto rres = bsd.sys_read(ctx, static_cast<int>(ores.v0), buf, sizeof(buf) - 1);
    CHECK_EQ(rres.err, 0);
    CHECK_EQ(std::string(buf), payload);
    CHECK_EQ(bsd.sys_close(static_cast<int>(ores.v0)).err, 0);

    // Unmount MUST release the host file handle immediately so DeleteFile succeeds.
    REQUIRE(dmg.unmount_dmg("TESTVOL").ok());
    CHECK(!dmg.is_volume_mounted("TESTVOL"));
    CHECK(std::filesystem::remove(iso_path));

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

WINXNU_TEST(Bsd_SysctlM6Identity) {
    BsdSubsystem bsd;
    char str[128]{};
    std::size_t len = sizeof(str);

    CHECK_EQ(bsd.sys_sysctlbyname("hw.model", str, &len, nullptr, 0).err, 0);
    CHECK_EQ(std::string(str), std::string("Mac18,5"));

    len = sizeof(str);
    CHECK_EQ(bsd.sys_sysctlbyname("hw.targettype", str, &len, nullptr, 0).err, 0);
    CHECK_EQ(std::string(str), std::string("A3534"));

    len = sizeof(str);
    CHECK_EQ(bsd.sys_sysctlbyname("machdep.cpu.brand_string", str, &len, nullptr, 0).err, 0);
    CHECK_EQ(std::string(str), std::string("Apple M6"));

    len = sizeof(str);
    CHECK_EQ(bsd.sys_sysctlbyname("kern.ostype", str, &len, nullptr, 0).err, 0);
    CHECK_EQ(std::string(str), std::string("Darwin"));

    len = sizeof(str);
    CHECK_EQ(bsd.sys_sysctlbyname("kern.osproductversion", str, &len, nullptr, 0).err, 0);
    CHECK_EQ(std::string(str), std::string("27.3"));

    std::uint32_t pagesize = 0;
    len = sizeof(pagesize);
    CHECK_EQ(bsd.sys_sysctlbyname("hw.pagesize", &pagesize, &len, nullptr, 0).err, 0);
    CHECK_EQ(pagesize, 16384u);
}

WINXNU_TEST(Bsd_SocketsAndRebootCallback) {
    BsdSubsystem bsd;
    KernelContext ctx;
    ctx.bsd = &bsd;

    // socketpair loopback (AF_UNIX)
    int sv[2]{-1, -1};
    REQUIRE_EQ(bsd.sys_socketpair(darwin::AF_UNIX_, darwin::SOCK_STREAM_, 0, sv).err, 0);
    const char* ping = "ping";
    CHECK_EQ(bsd.sys_write(ctx, sv[0], ping, 4).err, 0);
    char pong[8]{};
    auto r = bsd.sys_read(ctx, sv[1], pong, 4);
    CHECK_EQ(r.err, 0);
    CHECK_EQ(std::string(pong, 4), std::string("ping"));
    bsd.sys_close(sv[0]);
    bsd.sys_close(sv[1]);

    // reboot(2) syscall 55 -> ctx.on_reboot
    bool reboot_called = false;
    RebootAction seen_action = RebootAction::None;
    ctx.on_reboot = [&](RebootAction action, std::string_view) {
        reboot_called = true;
        seen_action = action;
    };
    const std::uint64_t args[6]{0, 0, 0, 0, 0, 0};
    auto rb = bsd.dispatch_syscall(ctx, 55, args);
    CHECK_EQ(rb.err, 0);
    CHECK(reboot_called);
    CHECK_EQ(static_cast<int>(seen_action), static_cast<int>(RebootAction::Reboot));
    CHECK(ctx.exit_requested);
}

WINXNU_TEST(VfsRouterAndBsd_WindowsDrivesHiddenAndReadOnly) {
    constexpr std::uint32_t kMntRdOnly = 0x00000001u;
    const auto dir = make_temp_dir("winxnu_test_win_drives");

    // Helper to parse DarwinDirent stream returned by getdirentries64.
    auto read_dir_names = [](BsdSubsystem& bsd, KernelContext& ctx, const char* path) {
        std::vector<std::string> names;
        auto ores = bsd.sys_open(ctx, path, darwin::O_RDONLY_, 0);
        if (ores.err != 0) {
            return names;
        }
        const int fd = static_cast<int>(ores.v0);
        std::vector<std::uint8_t> buf(4096);
        std::int64_t basep = 0;
        for (;;) {
            auto r = bsd.sys_getdirentries64(ctx, fd, buf.data(), buf.size(), &basep);
            if (r.err != 0 || r.v0 == 0) {
                break;
            }
            std::size_t off = 0;
            while (off + 21 <= static_cast<std::size_t>(r.v0)) {
                const auto* d = reinterpret_cast<const darwin::DarwinDirent*>(buf.data() + off);
                if (d->d_reclen == 0) {
                    break;
                }
                names.emplace_back(d->d_name, d->d_namlen);
                off += d->d_reclen;
            }
        }
        bsd.sys_close(fd);
        return names;
    };

    // Configure C as read-only and Z as hidden.
    SessionConfig cfg;
    cfg.root_path = dir.string();
    cfg.windows_drives.mount_root = "/Windows";
    cfg.windows_drives.expose_in_volumes = true;
    cfg.windows_drives.set_drive_read_only('C', true);
    cfg.windows_drives.set_drive_visibility('Z', false);

    pal::UnifiedVfs vfs;
    REQUIRE(vfs.init(cfg).ok());

    DmgVfs dmg;
    const auto iso_path = dir / "ro_vol.iso";
    const auto iso_bytes = build_test_iso("DMGVOL", "hello");
    {
        std::ofstream ofs(iso_path, std::ios::binary | std::ios::trunc);
        REQUIRE(ofs.is_open());
        ofs.write(reinterpret_cast<const char*>(iso_bytes.data()),
                  static_cast<std::streamsize>(iso_bytes.size()));
    }
    REQUIRE(dmg.mount_dmg(iso_path.string()).ok());

    VfsRouter router(&vfs, &dmg, nullptr);
    BsdSubsystem bsd;
    KernelContext ctx;
    ctx.vfs = &vfs;
    ctx.dmg_vfs = &dmg;
    ctx.vfs_router = &router;
    ctx.bsd = &bsd;

    // 1. /Windows enumeration includes C and excludes hidden Z.
    const auto win_names = read_dir_names(bsd, ctx, "/Windows");
    bool has_c = false;
    bool has_z = false;
    for (const auto& n : win_names) {
        if (n == "C") has_c = true;
        if (n == "Z") has_z = true;
    }
    CHECK(has_c);
    CHECK(!has_z);

    // 2. /Volumes enumeration shows both mounted DMG and visible drive C (not Z).
    const auto vol_names = read_dir_names(bsd, ctx, "/Volumes");
    bool vol_has_dmg = false;
    bool vol_has_c = false;
    bool vol_has_z = false;
    for (const auto& n : vol_names) {
        if (n == "DMGVOL") vol_has_dmg = true;
        if (n == "C") vol_has_c = true;
        if (n == "Z") vol_has_z = true;
    }
    CHECK(vol_has_dmg);
    CHECK(vol_has_c);
    CHECK(!vol_has_z);

    // 3. Hidden drive Z returns ENOENT_ on both /Windows/Z and /Volumes/Z (no APFS fallthrough).
    CHECK_EQ(static_cast<int>(router.route("/Windows/Z/secret.txt").kind),
             static_cast<int>(VfsRouteKind::Hidden));
    CHECK_EQ(static_cast<int>(router.route("/Volumes/Z/secret.txt").kind),
             static_cast<int>(VfsRouteKind::Hidden));
    CHECK_EQ(bsd.sys_open(ctx, "/Windows/Z/secret.txt", darwin::O_RDONLY_, 0).err, darwin::ENOENT_);
    CHECK_EQ(bsd.sys_open(ctx, "/Volumes/Z/secret.txt", darwin::O_RDONLY_, 0).err, darwin::ENOENT_);
    darwin::DarwinStat64 st{};
    CHECK_EQ(bsd.sys_stat64(ctx, "/Windows/Z", &st).err, darwin::ENOENT_);
    CHECK_EQ(bsd.sys_access(ctx, "/Windows/Z", 0).err, darwin::ENOENT_);

    // 4. Read-only drive C: stat64 masks write bits, statfs64/getfsstat64 set MNT_RDONLY.
    CHECK_EQ(bsd.sys_stat64(ctx, "/Windows/C", &st).err, 0);
    CHECK_EQ(static_cast<std::uint16_t>(st.st_mode & 0222u), static_cast<std::uint16_t>(0u));

    darwin::DarwinStatfs64 sfs{};
    CHECK_EQ(bsd.sys_statfs64(ctx, "/Windows/C", &sfs).err, 0);
    CHECK_EQ(std::string(sfs.f_fstypename), std::string("winfs"));
    CHECK((sfs.f_flags & kMntRdOnly) != 0);

    auto count_res = bsd.sys_getfsstat64(ctx, nullptr, 0, 0);
    REQUIRE(count_res.v0 >= 2);
    std::vector<darwin::DarwinStatfs64> all_fs(static_cast<std::size_t>(count_res.v0));
    auto filled = bsd.sys_getfsstat64(ctx, all_fs.data(),
                                      static_cast<int>(all_fs.size() * sizeof(darwin::DarwinStatfs64)), 0);
    CHECK_EQ(filled.v0, count_res.v0);
    bool found_ro_c = false;
    for (const auto& entry : all_fs) {
        if (std::string(entry.f_mntonname) == "/Windows/C") {
            found_ro_c = (entry.f_flags & kMntRdOnly) != 0;
        }
    }
    CHECK(found_ro_c);

    // 5. Mutating syscalls on read-only drive C MUST fail with EROFS_.
    CHECK_EQ(bsd.sys_open(ctx, "/Windows/C/ro_test.txt",
                          darwin::O_WRONLY_ | darwin::O_CREAT_, 0644).err, darwin::EROFS_);
    CHECK_EQ(bsd.sys_mkdir(ctx, "/Windows/C/ro_dir", 0755).err, darwin::EROFS_);
    CHECK_EQ(bsd.sys_unlink(ctx, "/Windows/C/ro_test.txt").err, darwin::EROFS_);
    CHECK_EQ(bsd.sys_rename(ctx, "/Windows/C/a", "/Windows/C/b").err, darwin::EROFS_);
    CHECK_EQ(bsd.sys_chmod(ctx, "/Windows/C/ro_test.txt", 0777).err, darwin::EROFS_);
    CHECK_EQ(bsd.sys_chown(ctx, "/Windows/C/ro_test.txt", 0, 0).err, darwin::EROFS_);
    CHECK_EQ(bsd.sys_setxattr(ctx, "/Windows/C/ro_test.txt", "user.k", "v", 1, 0, 0).err, darwin::EROFS_);
    CHECK_EQ(bsd.sys_removexattr(ctx, "/Windows/C/ro_test.txt", "user.k", 0).err, darwin::EROFS_);
    CHECK_EQ(bsd.sys_access(ctx, "/Windows/C", 2).err, darwin::EROFS_);

    (void)dmg.unmount_dmg("DMGVOL");
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}
