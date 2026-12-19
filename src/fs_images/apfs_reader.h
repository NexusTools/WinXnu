#pragma once

#include "fs_images/block_device.h"
#include "fs_images/vfs_image.h"

#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace winxnu::fs {

class ApfsReader final : public VfsImage {
public:
    static constexpr uint32_t kNxMagic = 0x4253584Eu;   // "NXSB"
    static constexpr uint32_t kApsbMagic = 0x42535041u; // "APSB"
    static constexpr uint64_t kRootDirInode = 2;

    static std::shared_ptr<ApfsReader> open(std::shared_ptr<BlockDevice> device,
                                            uint32_t volume_index = 0,
                                            std::string* out_err = nullptr);

    std::string volume_name() const override { return volume_name_; }
    std::string fs_type() const override { return "apfs"; }

    bool stat(const std::string& path, VfsStat& out, std::string* out_err = nullptr) override;
    bool readdir(const std::string& path, std::vector<VfsDirEntry>& out, std::string* out_err = nullptr) override;
    bool open_read(const std::string& path, std::vector<uint8_t>& out, std::string* out_err = nullptr) override;
    bool readlink(const std::string& path, std::string& out, std::string* out_err = nullptr) override;
    bool getxattr(const std::string& path,
                  const std::string& name,
                  std::vector<uint8_t>& out,
                  std::string* out_err = nullptr) override;

    uint32_t block_size() const noexcept { return block_size_; }

private:
    struct InodeInfo {
        uint64_t inode = 0;
        uint64_t parent_id = 0;
        uint64_t private_id = 0;
        uint64_t size = 0;
        uint32_t mode = 0;
        uint32_t uid = 0;
        uint32_t gid = 0;
        uint32_t nlink = 1;
        int64_t mtime_ns = 0;
        int64_t ctime_ns = 0;
    };

    struct ExtentInfo {
        uint64_t logical_addr = 0;
        uint64_t phys_block = 0;
        uint64_t length = 0;
    };

    bool read_block(uint64_t paddr, std::vector<uint8_t>& out, std::string* out_err);
    uint64_t omap_lookup(uint64_t omap_paddr, uint64_t oid, std::string* out_err);
    void index_fs_btree(uint64_t paddr, std::string* out_err);
    bool resolve_path(const std::string& path, uint64_t& out_inode, std::string* out_err);
    bool decode_decmpfs(const std::vector<uint8_t>& xattr_val,
                        uint64_t inode,
                        std::vector<uint8_t>& out,
                        std::string* out_err);

    std::shared_ptr<BlockDevice> dev_;
    uint32_t block_size_ = 4096;
    std::string volume_name_;
    uint64_t fs_omap_paddr_ = 0;
    uint64_t fs_root_oid_ = 0;
    bool indexed_ = false;

    std::unordered_map<uint64_t, InodeInfo> inodes_;
    std::unordered_map<uint64_t, std::vector<VfsDirEntry>> dir_entries_;
    std::unordered_map<uint64_t, std::vector<ExtentInfo>> extents_;
    std::unordered_map<uint64_t, std::unordered_map<std::string, std::vector<uint8_t>>> xattrs_;
};

} // namespace winxnu::fs
