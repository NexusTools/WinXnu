#pragma once

#include "fs_images/block_device.h"
#include "fs_images/vfs_image.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace winxnu::fs {

class Iso9660Reader final : public VfsImage {
public:
    static constexpr uint32_t kSectorSize = 2048u;

    static std::shared_ptr<Iso9660Reader> open(std::shared_ptr<BlockDevice> device,
                                               std::string* out_err = nullptr);

    std::string volume_name() const override { return volume_name_; }
    std::string fs_type() const override { return is_joliet_ ? "iso9660-joliet" : "iso9660"; }

    bool stat(const std::string& path, VfsStat& out, std::string* out_err = nullptr) override;
    bool readdir(const std::string& path, std::vector<VfsDirEntry>& out, std::string* out_err = nullptr) override;
    bool open_read(const std::string& path, std::vector<uint8_t>& out, std::string* out_err = nullptr) override;
    bool readlink(const std::string& path, std::string& out, std::string* out_err = nullptr) override;
    bool getxattr(const std::string& path,
                  const std::string& name,
                  std::vector<uint8_t>& out,
                  std::string* out_err = nullptr) override;

    bool is_joliet() const noexcept { return is_joliet_; }

private:
    struct DirRec {
        std::string name;
        uint32_t extent_lba = 0;
        uint32_t data_length = 0;
        bool is_dir = false;
    };

    bool read_dir_records(uint32_t lba, uint32_t length, std::vector<DirRec>& out, std::string* out_err);
    bool resolve(const std::string& path, DirRec& out, std::string* out_err);

    std::shared_ptr<BlockDevice> dev_;
    bool is_joliet_ = false;
    uint32_t logical_block_size_ = kSectorSize;
    std::string volume_name_;
    DirRec root_{};
};

} // namespace winxnu::fs
