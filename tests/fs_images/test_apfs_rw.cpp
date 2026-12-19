#include "fs_images/apfs_rw.h"
#include "test_harness.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace {

using winxnu::fs::ApfsRenameFlags;
using winxnu::fs::ApfsRwContainer;
using winxnu::fs::ApfsVolumeRole;

std::wstring make_temp_apfs_path(const wchar_t* tag) {
    const auto dir = std::filesystem::temp_directory_path();
    const DWORD pid = GetCurrentProcessId();
    return (dir / (std::wstring(L"winxnu_apfs_") + tag + L"_" + std::to_wstring(pid) + L".apfs")).wstring();
}

void cleanup_file(const std::wstring& path) {
    DeleteFileW(path.c_str());
}

} // namespace

WINXNU_TEST(apfs_sparse_and_host_drive_space) {
    const std::wstring path = make_temp_apfs_path(L"sparse");
    cleanup_file(path);

    auto created = ApfsRwContainer::create(path);
    REQUIRE(created.ok());
    auto& c = *created;

    CHECK(c.is_open());
    CHECK(c.is_sparse());
    CHECK_EQ(c.generation(), std::uint64_t{1});

    auto space = c.query_host_drive_space();
    REQUIRE(space.ok());

    const std::wstring parent = std::filesystem::path(path).parent_path().wstring();
    ULARGE_INTEGER avail{};
    ULARGE_INTEGER total{};
    ULARGE_INTEGER free_b{};
    REQUIRE(GetDiskFreeSpaceExW(parent.c_str(), &avail, &total, &free_b) != 0);

    CHECK_EQ(space->total_bytes, static_cast<std::uint64_t>(total.QuadPart));
    CHECK(space->free_bytes > 0);
    CHECK(space->available_bytes > 0);

    c.close();
    cleanup_file(path);
}

WINXNU_TEST(apfs_multivolume_firmlinks_utf8_posix_xattrs) {
    const std::wstring path = make_temp_apfs_path(L"posix");
    cleanup_file(path);

    auto created = ApfsRwContainer::create(path);
    REQUIRE(created.ok());
    auto& c = *created;

    const auto vols = c.list_volumes();
    CHECK(vols.size() >= 5);
    auto has_vol = [&](const std::string& name) {
        return std::any_of(vols.begin(), vols.end(), [&](const auto& v) { return v.name == name; });
    };
    CHECK(has_vol("System"));
    CHECK(has_vol("Data"));
    CHECK(has_vol("Preboot"));
    CHECK(has_vol("Update"));
    CHECK(has_vol("Recovery"));

    const auto fls = c.list_firmlinks();
    REQUIRE(!fls.empty());
    CHECK_EQ(fls[0].source_path, std::string("/System/Volumes/Data"));
    CHECK_EQ(fls[0].target_volume, std::string("Data"));

    // Arbitrary UTF-8 and Windows-forbidden characters (:*?"<>|) are valid inside APFS.
    const std::string weird_name = "bad:name*with?chars\"<>|.txt";
    const std::string weird_path = "/dir/" + weird_name;
    REQUIRE(c.mkdir("Data", "/dir", 0750).ok());
    REQUIRE(c.create_file("Data", weird_path, 0640).ok());

    const std::string payload = "hello apfs utf8";
    const std::span<const std::uint8_t> bytes(
        reinterpret_cast<const std::uint8_t*>(payload.data()), payload.size());
    auto w = c.write_at("Data", weird_path, 0, bytes);
    REQUIRE(w.ok());
    CHECK_EQ(*w, payload.size());

    REQUIRE(c.chmod("Data", weird_path, 0600).ok());
    REQUIRE(c.chown("Data", weird_path, 501, 20).ok());
    REQUIRE(c.utimens("Data", weird_path, 123456789LL, 987654321LL).ok());

    auto st = c.stat("Data", weird_path);
    REQUIRE(st.ok());
    CHECK_EQ(st->mode, std::uint32_t{0600});
    CHECK_EQ(st->uid, std::uint32_t{501});
    CHECK_EQ(st->gid, std::uint32_t{20});
    CHECK_EQ(st->atime_ns, std::int64_t{123456789LL});
    CHECK_EQ(st->mtime_ns, std::int64_t{987654321LL});
    CHECK_EQ(st->size, static_cast<std::uint64_t>(payload.size()));

    // Symlink & hardlink.
    REQUIRE(c.symlink("Data", weird_path, "/dir/link_sym").ok());
    auto target = c.readlink("Data", "/dir/link_sym");
    REQUIRE(target.ok());
    CHECK_EQ(*target, weird_path);

    REQUIRE(c.hardlink("Data", weird_path, "/dir/link_hard").ok());
    auto st_hl = c.stat("Data", weird_path);
    REQUIRE(st_hl.ok());
    CHECK_EQ(st_hl->nlink, std::uint32_t{2});

    // Extended attributes.
    const std::string xv = "quarantine-value";
    REQUIRE(c.setxattr("Data", weird_path, "com.apple.quarantine",
                       std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(xv.data()), xv.size())).ok());
    auto got_x = c.getxattr("Data", weird_path, "com.apple.quarantine");
    REQUIRE(got_x.ok());
    CHECK_EQ(std::string(got_x->begin(), got_x->end()), xv);
    auto xlist = c.listxattr("Data", weird_path);
    REQUIRE(xlist.ok());
    CHECK_EQ(xlist->size(), std::size_t{1});
    REQUIRE(c.removexattr("Data", weird_path, "com.apple.quarantine").ok());

    // RENAME_EXCL and RENAME_SWAP.
    REQUIRE(c.create_file("Data", "/dir/a", 0644).ok());
    REQUIRE(c.create_file("Data", "/dir/b", 0644).ok());
    CHECK(!c.rename("Data", "/dir/a", "/dir/b", ApfsRenameFlags::Excl).ok());
    const std::string sa = "AAA";
    const std::string sb = "BBB";
    REQUIRE(c.write_at("Data", "/dir/a", 0, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(sa.data()), sa.size())).ok());
    REQUIRE(c.write_at("Data", "/dir/b", 0, std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(sb.data()), sb.size())).ok());
    REQUIRE(c.rename("Data", "/dir/a", "/dir/b", ApfsRenameFlags::Swap).ok());
    auto ra = c.read_at("Data", "/dir/a", 0, 3);
    REQUIRE(ra.ok());
    CHECK_EQ(std::string(ra->begin(), ra->end()), sb);

    c.close();
    cleanup_file(path);
}

WINXNU_TEST(apfs_cow_clonefile_1mib) {
    const std::wstring path = make_temp_apfs_path(L"clone");
    cleanup_file(path);

    auto created = ApfsRwContainer::create(path);
    REQUIRE(created.ok());
    auto& c = *created;

    constexpr std::size_t kOneMiB = 1024u * 1024u;
    std::vector<std::uint8_t> data(kOneMiB, 0x5A);
    REQUIRE(c.create_file("Data", "/orig.bin", 0644).ok());
    auto w = c.write_at("Data", "/orig.bin", 0, data);
    REQUIRE(w.ok());
    CHECK_EQ(*w, kOneMiB);

    const std::uint64_t blocks_before = c.allocated_block_count();
    REQUIRE(blocks_before == kOneMiB / ApfsRwContainer::kBlockSize);

    // O(1) CoW clone: zero additional blocks allocated.
    REQUIRE(c.clonefile("Data", "/orig.bin", "/clone.bin").ok());
    CHECK_EQ(c.allocated_block_count(), blocks_before);

    // Mutate one block of the clone: CoW split allocates exactly 1 new block.
    std::vector<std::uint8_t> patch(16, 0xC3);
    REQUIRE(c.write_at("Data", "/clone.bin", 4096, patch).ok());
    CHECK_EQ(c.allocated_block_count(), blocks_before + 1);

    // Original remains completely intact.
    auto orig_read = c.read_at("Data", "/orig.bin", 4096, 16);
    REQUIRE(orig_read.ok());
    CHECK(std::all_of(orig_read->begin(), orig_read->end(), [](std::uint8_t b) { return b == 0x5A; }));

    auto clone_read = c.read_at("Data", "/clone.bin", 4096, 16);
    REQUIRE(clone_read.ok());
    CHECK(std::all_of(clone_read->begin(), clone_read->end(), [](std::uint8_t b) { return b == 0xC3; }));

    c.close();
    cleanup_file(path);
}

WINXNU_TEST(apfs_snapshot_revert_trim_and_persistence) {
    const std::wstring path = make_temp_apfs_path(L"snap");
    cleanup_file(path);

    {
        auto created = ApfsRwContainer::create(path);
        REQUIRE(created.ok());
        auto& c = *created;

        const std::string v1 = "version-one-data";
        REQUIRE(c.create_file("Data", "/doc.txt", 0644).ok());
        REQUIRE(c.write_at("Data", "/doc.txt", 0,
                           std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(v1.data()), v1.size())).ok());
        REQUIRE(c.create_snapshot("Data", "snap-v1").ok());

        const std::string v2 = "version-two-modified";
        REQUIRE(c.write_at("Data", "/doc.txt", 0,
                           std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(v2.data()), v2.size())).ok());

        // Revert back to snap-v1.
        REQUIRE(c.revert_snapshot("Data", "snap-v1").ok());
        auto r1 = c.read_at("Data", "/doc.txt", 0, v1.size());
        REQUIRE(r1.ok());
        CHECK_EQ(std::string(r1->begin(), r1->end()), v1);

        // Delete snapshot and commit for persistence check.
        REQUIRE(c.delete_snapshot("Data", "snap-v1").ok());

        // Verify sparse TRIM reclamation on unlink.
        std::vector<std::uint8_t> big(64 * 1024, 0x77);
        REQUIRE(c.create_file("Data", "/trim_me.bin", 0644).ok());
        REQUIRE(c.write_at("Data", "/trim_me.bin", 0, big).ok());
        const std::uint64_t trim_before = c.trimmed_block_count();
        REQUIRE(c.unlink("Data", "/trim_me.bin").ok());
        CHECK(c.trimmed_block_count() > trim_before);

        REQUIRE(c.commit().ok());
        c.close();
    }

    // Reopen and verify full persistence across restarts.
    {
        auto reopened = ApfsRwContainer::open(path);
        REQUIRE(reopened.ok());
        auto& c = *reopened;
        CHECK(c.generation() >= 2);
        auto r = c.read_at("Data", "/doc.txt", 0, 16);
        REQUIRE(r.ok());
        CHECK_EQ(std::string(r->begin(), r->end()), std::string("version-one-data"));
        c.close();
    }

    cleanup_file(path);
}
