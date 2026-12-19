// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "common/status.h"
#include "fs_images/block_device.h"
#include "fs_images/vfs_image.h"

namespace winxnu::pal {
class ShmArena;
} // namespace winxnu::pal

namespace winxnu::kernel {

struct DmgMountInfo {
    std::uint32_t mount_id = 0;
    std::uint32_t disk_number = 0;      // N in /dev/diskN
    std::uint32_t owner_win_pid = 0;    // WinXNU macOS process that owns the mount
    std::string volume_name;            // e.g. "MyApp"
    std::string mount_point;            // e.g. "/Volumes/MyApp"
    std::string dev_path;               // e.g. "/dev/disk2"
    std::string raw_dev_path;           // e.g. "/dev/rdisk2"
    std::string host_path;              // UTF-8 host path to .dmg/.iso
    std::string fs_type;                // "apfs", "hfs+", "hfsx", "iso9660", etc.
    std::uint64_t image_size = 0;       // logical byte size of backing block device
};

// Mac-apps-only kernel DMG VFS.
// Mounts .dmg/.iso images via src/fs_images/ strictly inside WinXNU macOS processes
// (never mounted as a Windows drive letter). Unmounting immediately releases the
// host file handle so the .dmg/.iso can be moved, deleted, or rewritten on Windows.
class DmgVfs {
public:
    explicit DmgVfs(pal::ShmArena* shm = nullptr);
    ~DmgVfs();

    DmgVfs(const DmgVfs&) = delete;
    DmgVfs& operator=(const DmgVfs&) = delete;

    // Mount a host .dmg / .sparseimage / .iso file at /Volumes/<VolumeName> + /dev/diskN.
    [[nodiscard]] Result<DmgMountInfo> mount_dmg(std::string_view host_path,
                                                 std::string_view requested_name = {},
                                                 std::string_view passphrase = {});

    // Mount from an already-opened BlockDevice (useful for synthetic/in-memory images).
    [[nodiscard]] Result<DmgMountInfo> mount_device(std::shared_ptr<fs::BlockDevice> device,
                                                    std::string_view host_path,
                                                    std::string_view requested_name = {});

    // Unmount by mount_point ("/Volumes/Name"), volume_name ("Name"), or dev_path ("/dev/diskN").
    // Releases the backing VfsImage and BlockDevice immediately, closing the host file handle.
    [[nodiscard]] Status unmount_dmg(std::string_view target);

    // Unmount all mounted DMGs.
    void unmount_all();

    [[nodiscard]] std::vector<DmgMountInfo> list_mounts() const;
    [[nodiscard]] bool find_mount_by_name(std::string_view volume_name, DmgMountInfo& out) const;
    [[nodiscard]] bool find_mount_by_dev(std::string_view dev_path, DmgMountInfo& out) const;
    [[nodiscard]] bool is_volume_mounted(std::string_view volume_name) const;

    // VFS operations against a mounted volume name and volume-relative path (e.g. "/foo/bar").
    [[nodiscard]] bool stat(std::string_view volume_name,
                            std::string_view rel_path,
                            fs::VfsStat& out,
                            std::string* out_err = nullptr) const;
    [[nodiscard]] bool readdir(std::string_view volume_name,
                               std::string_view rel_path,
                               std::vector<fs::VfsDirEntry>& out,
                               std::string* out_err = nullptr) const;
    [[nodiscard]] bool read_file(std::string_view volume_name,
                                 std::string_view rel_path,
                                 std::vector<std::uint8_t>& out,
                                 std::string* out_err = nullptr) const;
    [[nodiscard]] bool readlink(std::string_view volume_name,
                                std::string_view rel_path,
                                std::string& out,
                                std::string* out_err = nullptr) const;
    [[nodiscard]] bool getxattr(std::string_view volume_name,
                                std::string_view rel_path,
                                std::string_view xattr_name,
                                std::vector<std::uint8_t>& out,
                                std::string* out_err = nullptr) const;

    // Raw block device read for synthetic /dev/diskN and /dev/rdiskN.
    [[nodiscard]] std::size_t read_dev(std::string_view dev_path,
                                       std::uint64_t offset,
                                       void* out,
                                       std::size_t count,
                                       std::string* out_err = nullptr) const;

private:
    struct MountRecord {
        DmgMountInfo info;
        std::shared_ptr<fs::BlockDevice> raw_device;
        std::shared_ptr<fs::BlockDevice> partition_device;
        std::shared_ptr<fs::VfsImage> image;
    };

    void register_shm_slot(const DmgMountInfo& info);
    void unregister_shm_slot(std::uint32_t mount_id);

    static std::string derive_volume_name(std::string_view host_path,
                                          std::string_view image_name,
                                          std::string_view requested_name);
    static std::shared_ptr<fs::VfsImage> open_best_fs_image(
        const std::shared_ptr<fs::BlockDevice>& disk,
        std::shared_ptr<fs::BlockDevice>& out_part_dev,
        std::string* out_err);

    pal::ShmArena* shm_ = nullptr;
    mutable std::mutex mutex_;
    std::vector<MountRecord> mounts_;
    std::uint32_t next_mount_id_ = 1;
    std::uint32_t next_disk_num_ = 2; // disk0/disk1 reserved for system/APFS root
};

} // namespace winxnu::kernel
