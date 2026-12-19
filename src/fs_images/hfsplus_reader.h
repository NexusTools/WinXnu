#pragma once

#include "fs_images/block_device.h"
#include "fs_images/vfs_image.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace winxnu::fs {

class HfsPlusReader final : public VfsImage {
public:
    static constexpr uint16_t kHfsPlusSignature = 0x482Bu; // "H+"
    static constexpr uint16_t kHfsXSignature = 0x4858u;    // "HX"
    static constexpr uint32_t kRootFolderId = 2;

    static std::shared_ptr<HfsPlusReader> open(std::shared_ptr<BlockDevice> device,
                                               std::string* out_err = nullptr);

    std::string volume_name() const override { return volume_name_; }
    std::string fs_type() const override { return is_hfsx_ ? "hfsx" : "hfs+"; }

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
    struct Extent {
        uint32_t start_block = 0;
        uint32_t block_count = 0;
    };

    struct ForkData {
        uint64_t logical_size = 0;
        std::vector<Extent> extents;
    };

    struct CatalogRecord {
        uint32_t cnid = 0;
        uint32_t parent_id = 0;
        std::string name;
        bool is_dir = false;
        uint32_t mode = 0;
        uint32_t uid = 0;
        uint32_t gid = 0;
        int64_t mtime_ns = 0;
        int64_t ctime_ns = 0;
        ForkData data_fork;
    };

    bool read_fork(const ForkData& fork, std::vector<uint8_t>& out, std::string* out_err);
    void parse_catalog_btree(const std::vector<uint8_t>& btree);
    void parse_attributes_btree(const std::vector<uint8_t>& btree);
    bool resolve_path(const std::string& path, uint32_t& out_cnid, std::string* out_err);

    std::shared_ptr<BlockDevice> dev_;
    uint32_t block_size_ = 4096;
    bool is_hfsx_ = false;
    std::string volume_name_;
    ForkData catalog_fork_;
    ForkData extents_fork_;
    ForkData attributes_fork_;

    std::unordered_map<uint32_t, CatalogRecord> records_;
    std::unordered_map<uint32_t, std::vector<VfsDirEntry>> children_;
    std::unordered_map<uint32_t, std::unordered_map<std::string, std::vector<uint8_t>>> xattrs_;
};

} // namespace winxnu::fs
