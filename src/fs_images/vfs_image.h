#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace winxnu::fs {

enum class VfsFileType : uint8_t {
    Unknown = 0,
    Regular,
    Directory,
    Symlink,
    Fifo,
    CharDevice,
    BlockDevice,
    Socket,
};

struct VfsStat {
    uint64_t inode = 0;
    VfsFileType type = VfsFileType::Unknown;
    uint32_t mode = 0;
    uint32_t uid = 0;
    uint32_t gid = 0;
    uint64_t size = 0;
    int64_t mtime_ns = 0;
    int64_t ctime_ns = 0;
    uint32_t nlink = 1;
};

struct VfsDirEntry {
    std::string name;
    uint64_t inode = 0;
    VfsFileType type = VfsFileType::Unknown;
};

class VfsImage {
public:
    virtual ~VfsImage() = default;

    virtual std::string volume_name() const = 0;
    virtual std::string fs_type() const = 0;

    virtual bool stat(const std::string& path, VfsStat& out, std::string* out_err = nullptr) = 0;
    virtual bool readdir(const std::string& path, std::vector<VfsDirEntry>& out, std::string* out_err = nullptr) = 0;
    virtual bool open_read(const std::string& path, std::vector<uint8_t>& out, std::string* out_err = nullptr) = 0;
    virtual bool readlink(const std::string& path, std::string& out, std::string* out_err = nullptr) = 0;
    virtual bool getxattr(const std::string& path,
                          const std::string& name,
                          std::vector<uint8_t>& out,
                          std::string* out_err = nullptr) = 0;
};

} // namespace winxnu::fs
