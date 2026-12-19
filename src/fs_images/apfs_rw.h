#pragma once

#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "common/status.h"

namespace winxnu::fs {

enum class ApfsVolumeRole : std::uint8_t {
    System = 0,
    Data = 1,
    Preboot = 2,
    Update = 3,
    Recovery = 4,
    User = 5,
};

enum class ApfsNodeType : std::uint8_t {
    File = 0,
    Directory = 1,
    Symlink = 2,
};

enum class ApfsRenameFlags : std::uint32_t {
    None = 0,
    Excl = 1u << 0, // RENAME_EXCL: fail if dst exists
    Swap = 1u << 1, // RENAME_SWAP: atomically swap src and dst
};

constexpr ApfsRenameFlags operator|(ApfsRenameFlags a, ApfsRenameFlags b) noexcept {
    return static_cast<ApfsRenameFlags>(static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}

constexpr bool has_flag(ApfsRenameFlags flags, ApfsRenameFlags bit) noexcept {
    return (static_cast<std::uint32_t>(flags) & static_cast<std::uint32_t>(bit)) != 0;
}

struct HostDriveSpace {
    std::uint64_t total_bytes = 0;
    std::uint64_t free_bytes = 0;
    std::uint64_t available_bytes = 0;
};

struct ApfsVolumeInfo {
    std::string name;
    std::uint64_t volume_id = 0;
    ApfsVolumeRole role = ApfsVolumeRole::User;
    bool case_sensitive = false;
    std::uint64_t snapshot_count = 0;
};

struct ApfsFirmlink {
    std::string source_volume;
    std::string source_path;
    std::string target_volume;
    std::string target_path;
};

struct ApfsStatInfo {
    std::uint64_t inode_id = 0;
    ApfsNodeType type = ApfsNodeType::File;
    std::uint32_t mode = 0644;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    std::uint32_t nlink = 1;
    std::uint64_t size = 0;
    std::int64_t atime_ns = 0;
    std::int64_t mtime_ns = 0;
    std::int64_t ctime_ns = 0;
    std::uint64_t block_count = 0;
    std::uint64_t extent_count = 0;
};

struct ApfsDirEntry {
    std::string name;
    std::uint64_t inode_id = 0;
    ApfsNodeType type = ApfsNodeType::File;
};

class ApfsRwContainer {
public:
    static constexpr std::uint32_t kBlockSize = 4096;

    ApfsRwContainer();
    ~ApfsRwContainer();

    ApfsRwContainer(const ApfsRwContainer&) = delete;
    ApfsRwContainer& operator=(const ApfsRwContainer&) = delete;
    ApfsRwContainer(ApfsRwContainer&&) noexcept;
    ApfsRwContainer& operator=(ApfsRwContainer&&) noexcept;

    // Creates a new single-file sparse RW APFS container at host_path (any NTFS drive/path).
    // Initializes default System/Data/Preboot/Update/Recovery volumes and firmlink table.
    static Result<ApfsRwContainer> create(const std::wstring& host_path);

    // Opens an existing sparse RW APFS container at host_path, recovering the latest
    // valid dual-superblock checkpoint.
    static Result<ApfsRwContainer> open(const std::wstring& host_path);

    // Commits all pending metadata changes atomically using dual-superblock ping-pong
    // with incrementing generation counter + FlushFileBuffers.
    Status commit();

    // Closes the container handle without committing uncommitted metadata changes.
    void close() noexcept;

    [[nodiscard]] bool is_open() const noexcept;
    [[nodiscard]] bool is_sparse() const noexcept;
    [[nodiscard]] std::uint64_t generation() const noexcept;
    [[nodiscard]] std::uint64_t allocated_block_count() const noexcept;
    [[nodiscard]] std::uint64_t trimmed_block_count() const noexcept;
    [[nodiscard]] std::wstring host_path() const;

    // Queries GetDiskFreeSpaceExW on the backing host drive.
    Result<HostDriveSpace> query_host_drive_space() const;

    // Multi-volume & firmlink management.
    Status create_volume(std::string_view name, ApfsVolumeRole role, bool case_sensitive);
    std::vector<ApfsVolumeInfo> list_volumes() const;
    Status add_firmlink(ApfsFirmlink firmlink);
    std::vector<ApfsFirmlink> list_firmlinks() const;

    // POSIX + APFS file operations scoped to a volume name.
    Status mkdir(std::string_view volume, std::string_view path, std::uint32_t mode = 0755);
    Status create_file(std::string_view volume, std::string_view path, std::uint32_t mode = 0644);
    Result<std::size_t> write_at(std::string_view volume,
                                 std::string_view path,
                                 std::uint64_t offset,
                                 std::span<const std::uint8_t> data);
    Result<std::vector<std::uint8_t>> read_at(std::string_view volume,
                                              std::string_view path,
                                              std::uint64_t offset,
                                              std::size_t length) const;
    Status truncate(std::string_view volume, std::string_view path, std::uint64_t new_size);
    Status unlink(std::string_view volume, std::string_view path);
    Status rmdir(std::string_view volume, std::string_view path);
    Status rename(std::string_view volume,
                  std::string_view old_path,
                  std::string_view new_path,
                  ApfsRenameFlags flags = ApfsRenameFlags::None);
    Status symlink(std::string_view volume, std::string_view target, std::string_view link_path);
    Result<std::string> readlink(std::string_view volume, std::string_view path) const;
    Status hardlink(std::string_view volume, std::string_view existing_path, std::string_view new_path);
    Status chmod(std::string_view volume, std::string_view path, std::uint32_t mode);
    Status chown(std::string_view volume, std::string_view path, std::uint32_t uid, std::uint32_t gid);
    Status utimens(std::string_view volume, std::string_view path, std::int64_t atime_ns, std::int64_t mtime_ns);
    Result<ApfsStatInfo> stat(std::string_view volume, std::string_view path) const;
    Result<std::vector<ApfsDirEntry>> readdir(std::string_view volume, std::string_view path) const;

    // O(1) Copy-on-Write clonefile (shares extents with refcounting, CoW splits on write).
    Status clonefile(std::string_view volume, std::string_view src_path, std::string_view dst_path);

    // Atomic named snapshots.
    Status create_snapshot(std::string_view volume, std::string_view snapshot_name);
    Result<std::vector<std::string>> list_snapshots(std::string_view volume) const;
    Status revert_snapshot(std::string_view volume, std::string_view snapshot_name);
    Status delete_snapshot(std::string_view volume, std::string_view snapshot_name);

    // Extended attributes (xattrs).
    Status setxattr(std::string_view volume,
                    std::string_view path,
                    std::string_view name,
                    std::span<const std::uint8_t> value);
    Result<std::vector<std::uint8_t>> getxattr(std::string_view volume,
                                               std::string_view path,
                                               std::string_view name) const;
    Result<std::vector<std::string>> listxattr(std::string_view volume, std::string_view path) const;
    Status removexattr(std::string_view volume, std::string_view path, std::string_view name);

private:
    struct Impl;
    Impl* impl_ = nullptr;
};

} // namespace winxnu::fs
