#include "fs_images/hfsplus_reader.h"

#include <algorithm>
#include <cstring>

namespace winxnu::fs {

namespace {

uint16_t r16be(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t r32be(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint64_t r64be(const uint8_t* p) {
    return (static_cast<uint64_t>(r32be(p)) << 32) | static_cast<uint64_t>(r32be(p + 4));
}

std::string utf16be_to_utf8(const uint8_t* p, uint16_t char_count) {
    std::string out;
    out.reserve(char_count);
    for (uint16_t i = 0; i < char_count; ++i) {
        uint16_t ch = r16be(p + i * 2u);
        if (ch < 0x80) {
            out.push_back(static_cast<char>(ch));
        } else if (ch < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (ch >> 6)));
            out.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (ch >> 12)));
            out.push_back(static_cast<char>(0x80 | ((ch >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
        }
    }
    return out;
}

std::vector<std::string> split_path(const std::string& path) {
    std::vector<std::string> parts;
    size_t i = 0;
    while (i < path.size()) {
        while (i < path.size() && path[i] == '/') ++i;
        size_t j = i;
        while (j < path.size() && path[j] != '/') ++j;
        if (j > i) {
            std::string comp = path.substr(i, j - i);
            if (comp != ".") {
                parts.push_back(std::move(comp));
            }
        }
        i = j;
    }
    return parts;
}

constexpr int64_t kHfsEpochOffset = 2082844800LL; // seconds between 1904 and 1970

int64_t hfs_time_to_unix_ns(uint32_t t) {
    if (t == 0) return 0;
    return (static_cast<int64_t>(t) - kHfsEpochOffset) * 1000000000LL;
}

} // namespace

bool HfsPlusReader::read_fork(const ForkData& fork, std::vector<uint8_t>& out, std::string* out_err) {
    out.assign(static_cast<size_t>(fork.logical_size), 0);
    if (fork.logical_size == 0) {
        return true;
    }
    size_t pos = 0;
    for (const auto& ext : fork.extents) {
        if (ext.block_count == 0 || pos >= out.size()) {
            continue;
        }
        const uint64_t byte_off = static_cast<uint64_t>(ext.start_block) * block_size_;
        const uint64_t ext_bytes = static_cast<uint64_t>(ext.block_count) * block_size_;
        const size_t to_read = static_cast<size_t>(std::min<uint64_t>(ext_bytes, out.size() - pos));
        if (!dev_->read_exact(byte_off, out.data() + pos, to_read, out_err)) {
            return false;
        }
        pos += to_read;
    }
    return true;
}

void HfsPlusReader::parse_catalog_btree(const std::vector<uint8_t>& btree) {
    if (btree.size() < 256) {
        return;
    }
    // Header node is node 0 (record 0 starts at offset 14).
    const uint16_t node_size = r16be(btree.data() + 14 + 18);
    if (node_size == 0 || node_size > btree.size()) {
        return;
    }

    const size_t num_nodes = btree.size() / node_size;
    for (size_t n = 0; n < num_nodes; ++n) {
        const uint8_t* node = btree.data() + n * node_size;
        const int8_t kind = static_cast<int8_t>(node[8]);
        if (kind != -1) { // kBTLeafNode
            continue;
        }
        const uint16_t num_recs = r16be(node + 10);
        for (uint16_t r = 0; r < num_recs; ++r) {
            const uint16_t rec_off = r16be(node + node_size - 2u * (r + 1u));
            if (rec_off + 6u > node_size) {
                continue;
            }
            const uint8_t* k = node + rec_off;
            const uint16_t key_len = r16be(k);
            if (key_len < 6 || rec_off + 2u + key_len + 2u > node_size) {
                continue;
            }
            const uint32_t parent_id = r32be(k + 2);
            const uint16_t name_chars = r16be(k + 6);
            if (6u + name_chars * 2u > key_len) {
                continue;
            }
            std::string name = utf16be_to_utf8(k + 8, name_chars);

            const uint8_t* data = k + 2u + key_len;
            const uint16_t rec_type = r16be(data);

            if (rec_type == 1 && (data - node) + 88 <= node_size) { // kHFSPlusFolderRecord
                CatalogRecord rec{};
                rec.cnid = r32be(data + 8);
                rec.parent_id = parent_id;
                rec.name = name;
                rec.is_dir = true;
                rec.ctime_ns = hfs_time_to_unix_ns(r32be(data + 12));
                rec.mtime_ns = hfs_time_to_unix_ns(r32be(data + 16));
                rec.uid = r32be(data + 32);
                rec.gid = r32be(data + 36);
                rec.mode = r16be(data + 42);
                if (rec.mode == 0) rec.mode = 0040755;

                if (rec.cnid == kRootFolderId && volume_name_.empty()) {
                    volume_name_ = name;
                }
                records_[rec.cnid] = rec;
                if (parent_id != 0 && rec.cnid != kRootFolderId) {
                    children_[parent_id].push_back(VfsDirEntry{std::move(name), rec.cnid, VfsFileType::Directory});
                }
            } else if (rec_type == 2 && (data - node) + 168 <= node_size) { // kHFSPlusFileRecord
                CatalogRecord rec{};
                rec.cnid = r32be(data + 8);
                rec.parent_id = parent_id;
                rec.name = name;
                rec.is_dir = false;
                rec.ctime_ns = hfs_time_to_unix_ns(r32be(data + 12));
                rec.mtime_ns = hfs_time_to_unix_ns(r32be(data + 16));
                rec.uid = r32be(data + 32);
                rec.gid = r32be(data + 36);
                rec.mode = r16be(data + 42);
                if (rec.mode == 0) rec.mode = 0100644;

                // Data fork starts at offset 88 (80 bytes)
                const uint8_t* df = data + 88;
                rec.data_fork.logical_size = r64be(df + 0);
                for (int i = 0; i < 8; ++i) {
                    Extent ext{};
                    ext.start_block = r32be(df + 16 + i * 8);
                    ext.block_count = r32be(df + 16 + i * 8 + 4);
                    if (ext.block_count > 0) {
                        rec.data_fork.extents.push_back(ext);
                    }
                }

                const VfsFileType vt = ((rec.mode & 0xF000u) == 0xA000u)
                                           ? VfsFileType::Symlink
                                           : VfsFileType::Regular;
                records_[rec.cnid] = rec;
                children_[parent_id].push_back(VfsDirEntry{std::move(name), rec.cnid, vt});
            }
        }
    }
}

void HfsPlusReader::parse_attributes_btree(const std::vector<uint8_t>& btree) {
    if (btree.size() < 256) {
        return;
    }
    const uint16_t node_size = r16be(btree.data() + 14 + 18);
    if (node_size == 0 || node_size > btree.size()) {
        return;
    }
    const size_t num_nodes = btree.size() / node_size;
    for (size_t n = 0; n < num_nodes; ++n) {
        const uint8_t* node = btree.data() + n * node_size;
        if (static_cast<int8_t>(node[8]) != -1) {
            continue;
        }
        const uint16_t num_recs = r16be(node + 10);
        for (uint16_t r = 0; r < num_recs; ++r) {
            const uint16_t rec_off = r16be(node + node_size - 2u * (r + 1u));
            if (rec_off + 14u > node_size) continue;
            const uint8_t* k = node + rec_off;
            const uint16_t key_len = r16be(k);
            if (key_len < 12 || rec_off + 2u + key_len + 16u > node_size) continue;
            const uint32_t file_id = r32be(k + 4);
            const uint16_t attr_name_len = r16be(k + 12);
            if (12u + attr_name_len * 2u > key_len) continue;
            std::string attr_name = utf16be_to_utf8(k + 14, attr_name_len);

            const uint8_t* val = k + 2u + key_len;
            const uint32_t rec_type = r32be(val);
            if (rec_type == 0x10u) { // kHFSPlusAttrInlineData
                const uint32_t attr_size = r32be(val + 12);
                if ((val - node) + 16u + attr_size <= node_size) {
                    xattrs_[file_id][std::move(attr_name)].assign(val + 16, val + 16 + attr_size);
                }
            }
        }
    }
}

std::shared_ptr<HfsPlusReader> HfsPlusReader::open(std::shared_ptr<BlockDevice> device, std::string* out_err) {
    if (!device || device->size() < 1536) {
        if (out_err) *out_err = "HFS+ device too small";
        return nullptr;
    }

    uint8_t vh[512];
    if (!device->read_exact(1024, vh, sizeof(vh), out_err)) {
        return nullptr;
    }

    const uint16_t sig = r16be(vh + 0);
    if (sig != kHfsPlusSignature && sig != kHfsXSignature) {
        if (out_err) *out_err = "Invalid HFS+/HFSX volume header signature";
        return nullptr;
    }

    auto reader = std::make_shared<HfsPlusReader>();
    reader->dev_ = std::move(device);
    reader->is_hfsx_ = (sig == kHfsXSignature);
    reader->block_size_ = r32be(vh + 40);
    if (reader->block_size_ == 0) {
        reader->block_size_ = 4096;
    }

    auto parse_fork = [](const uint8_t* p, ForkData& f) {
        f.logical_size = r64be(p + 0);
        for (int i = 0; i < 8; ++i) {
            Extent e{};
            e.start_block = r32be(p + 16 + i * 8);
            e.block_count = r32be(p + 16 + i * 8 + 4);
            if (e.block_count > 0) {
                f.extents.push_back(e);
            }
        }
    };

    parse_fork(vh + 192, reader->extents_fork_);
    parse_fork(vh + 272, reader->catalog_fork_);
    parse_fork(vh + 352, reader->attributes_fork_);

    std::vector<uint8_t> cat_data;
    if (reader->catalog_fork_.logical_size > 0 && reader->read_fork(reader->catalog_fork_, cat_data, out_err)) {
        reader->parse_catalog_btree(cat_data);
    }

    std::vector<uint8_t> attr_data;
    if (reader->attributes_fork_.logical_size > 0 && reader->read_fork(reader->attributes_fork_, attr_data, nullptr)) {
        reader->parse_attributes_btree(attr_data);
    }

    return reader;
}

bool HfsPlusReader::resolve_path(const std::string& path, uint32_t& out_cnid, std::string* out_err) {
    out_cnid = kRootFolderId;
    auto parts = split_path(path);
    for (const auto& part : parts) {
        auto it = children_.find(out_cnid);
        if (it == children_.end()) {
            if (out_err) *out_err = "HFS+ path not found: " + path;
            return false;
        }
        bool found = false;
        for (const auto& de : it->second) {
            if (de.name == part) {
                out_cnid = static_cast<uint32_t>(de.inode);
                found = true;
                break;
            }
        }
        if (!found) {
            if (out_err) *out_err = "HFS+ path not found: " + path;
            return false;
        }
    }
    return true;
}

bool HfsPlusReader::stat(const std::string& path, VfsStat& out, std::string* out_err) {
    uint32_t cnid = 0;
    if (!resolve_path(path, cnid, out_err)) {
        return false;
    }
    auto it = records_.find(cnid);
    if (it == records_.end()) {
        if (out_err) *out_err = "HFS+ CNID not found: " + std::to_string(cnid);
        return false;
    }
    const auto& r = it->second;
    out.inode = r.cnid;
    out.type = r.is_dir ? VfsFileType::Directory
                        : (((r.mode & 0xF000u) == 0xA000u) ? VfsFileType::Symlink : VfsFileType::Regular);
    out.mode = r.mode;
    out.uid = r.uid;
    out.gid = r.gid;
    out.size = r.is_dir ? 0 : r.data_fork.logical_size;
    out.mtime_ns = r.mtime_ns;
    out.ctime_ns = r.ctime_ns;
    out.nlink = 1;
    return true;
}

bool HfsPlusReader::readdir(const std::string& path, std::vector<VfsDirEntry>& out, std::string* out_err) {
    out.clear();
    uint32_t cnid = 0;
    if (!resolve_path(path, cnid, out_err)) {
        return false;
    }
    auto it = children_.find(cnid);
    if (it != children_.end()) {
        out = it->second;
    }
    return true;
}

bool HfsPlusReader::open_read(const std::string& path, std::vector<uint8_t>& out, std::string* out_err) {
    out.clear();
    uint32_t cnid = 0;
    if (!resolve_path(path, cnid, out_err)) {
        return false;
    }
    auto it = records_.find(cnid);
    if (it == records_.end()) {
        if (out_err) *out_err = "HFS+ file not found: " + path;
        return false;
    }
    return read_fork(it->second.data_fork, out, out_err);
}

bool HfsPlusReader::readlink(const std::string& path, std::string& out, std::string* out_err) {
    std::vector<uint8_t> data;
    if (!open_read(path, data, out_err)) {
        return false;
    }
    out.assign(reinterpret_cast<const char*>(data.data()), data.size());
    return true;
}

bool HfsPlusReader::getxattr(const std::string& path,
                             const std::string& name,
                             std::vector<uint8_t>& out,
                             std::string* out_err) {
    out.clear();
    uint32_t cnid = 0;
    if (!resolve_path(path, cnid, out_err)) {
        return false;
    }
    auto it = xattrs_.find(cnid);
    if (it == xattrs_.end()) {
        if (out_err) *out_err = "HFS+ xattr not found: " + name;
        return false;
    }
    auto nit = it->second.find(name);
    if (nit == it->second.end()) {
        if (out_err) *out_err = "HFS+ xattr not found: " + name;
        return false;
    }
    out = nit->second;
    return true;
}

} // namespace winxnu::fs
