#include "fs_images/apfs_reader.h"
#include "fs_images/codecs.h"

#include <algorithm>
#include <cstring>

namespace winxnu::fs {

namespace {

uint16_t r16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t r32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t r64(const uint8_t* p) {
    return static_cast<uint64_t>(r32(p)) | (static_cast<uint64_t>(r32(p + 4)) << 32);
}

VfsFileType mode_to_vfs_type(uint32_t mode) {
    switch (mode & 0xF000u) {
        case 0x4000u: return VfsFileType::Directory;
        case 0x8000u: return VfsFileType::Regular;
        case 0xA000u: return VfsFileType::Symlink;
        case 0x1000u: return VfsFileType::Fifo;
        case 0x2000u: return VfsFileType::CharDevice;
        case 0x6000u: return VfsFileType::BlockDevice;
        case 0xC000u: return VfsFileType::Socket;
        default: return VfsFileType::Unknown;
    }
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

constexpr uint8_t kApfsTypeInode = 3;
constexpr uint8_t kApfsTypeXattr = 4;
constexpr uint8_t kApfsTypeFileExtent = 8;
constexpr uint8_t kApfsTypeDirRec = 9;
constexpr uint16_t kBtNodeRoot = 0x0001u;
constexpr uint16_t kBtNodeLeaf = 0x0002u;
constexpr uint16_t kBtNodeFixedKv = 0x0004u;
constexpr uint32_t kDecmpfsMagic = 0x66706D63u; // "cmpf"

} // namespace

bool ApfsReader::read_block(uint64_t paddr, std::vector<uint8_t>& out, std::string* out_err) {
    const uint64_t off = paddr * block_size_;
    if (off + block_size_ > dev_->size()) {
        if (out_err) *out_err = "APFS block out of bounds: " + std::to_string(paddr);
        return false;
    }
    return dev_->read_bytes(off, block_size_, out, out_err);
}

uint64_t ApfsReader::omap_lookup(uint64_t omap_paddr, uint64_t oid, std::string* out_err) {
    if (omap_paddr == 0) {
        return oid;
    }
    std::vector<uint8_t> omap_blk;
    if (!read_block(omap_paddr, omap_blk, out_err) || omap_blk.size() < 56) {
        return 0;
    }
    const uint64_t tree_paddr = r64(omap_blk.data() + 48);
    if (tree_paddr == 0) {
        return 0;
    }

    uint64_t cur_paddr = tree_paddr;
    std::vector<uint8_t> node;
    for (int depth = 0; depth < 16; ++depth) {
        if (!read_block(cur_paddr, node, out_err) || node.size() < 56) {
            return 0;
        }
        const uint16_t flags = r16(node.data() + 32);
        const uint32_t nkeys = r32(node.data() + 36);
        const uint16_t toc_off = r16(node.data() + 40);
        const uint16_t toc_len = r16(node.data() + 42);
        const uint16_t free_off = r16(node.data() + 44);
        const uint16_t free_len = r16(node.data() + 46);

        const size_t key_area = 56u + toc_off + toc_len;
        const size_t val_area_end = node.size() - ((flags & kBtNodeRoot) ? 40u : 0u);
        (void)free_off;
        (void)free_len;

        uint64_t best_child = 0;
        bool is_leaf = (flags & kBtNodeLeaf) != 0;
        bool is_fixed = (flags & kBtNodeFixedKv) != 0;

        for (uint32_t i = 0; i < nkeys; ++i) {
            size_t k_off = 0, v_off = 0;
            if (is_fixed) {
                const size_t e = 56u + toc_off + i * 4u;
                if (e + 4 > node.size()) break;
                k_off = r16(node.data() + e);
                v_off = r16(node.data() + e + 2);
            } else {
                const size_t e = 56u + toc_off + i * 8u;
                if (e + 8 > node.size()) break;
                k_off = r16(node.data() + e);
                v_off = r16(node.data() + e + 4);
            }

            if (key_area + k_off + 8 > node.size()) continue;
            const uint64_t k_oid = r64(node.data() + key_area + k_off);
            if (val_area_end < v_off) continue;
            const size_t vp = val_area_end - v_off;

            if (is_leaf) {
                if (k_oid == oid && vp + 16 <= node.size()) {
                    return r64(node.data() + vp + 8); // paddr
                }
            } else {
                if (k_oid <= oid && vp + 8 <= node.size()) {
                    best_child = r64(node.data() + vp);
                }
            }
        }

        if (is_leaf || best_child == 0) {
            return 0;
        }
        cur_paddr = best_child;
    }
    return 0;
}

void ApfsReader::index_fs_btree(uint64_t paddr, std::string* out_err) {
    if (paddr == 0) {
        return;
    }
    std::vector<uint8_t> node;
    if (!read_block(paddr, node, out_err) || node.size() < 56) {
        return;
    }

    const uint16_t flags = r16(node.data() + 32);
    const uint32_t nkeys = r32(node.data() + 36);
    const uint16_t toc_off = r16(node.data() + 40);
    const uint16_t toc_len = r16(node.data() + 42);
    const bool is_root = (flags & kBtNodeRoot) != 0;
    const bool is_leaf = (flags & kBtNodeLeaf) != 0;
    const bool is_fixed = (flags & kBtNodeFixedKv) != 0;

    const size_t key_area = 56u + toc_off + toc_len;
    const size_t val_area_end = node.size() - (is_root ? 40u : 0u);

    for (uint32_t i = 0; i < nkeys; ++i) {
        size_t k_off = 0, k_len = 0, v_off = 0, v_len = 0;
        if (is_fixed) {
            const size_t e = 56u + toc_off + i * 4u;
            if (e + 4 > node.size()) break;
            k_off = r16(node.data() + e);
            v_off = r16(node.data() + e + 2);
            k_len = 8;
            v_len = 8;
        } else {
            const size_t e = 56u + toc_off + i * 8u;
            if (e + 8 > node.size()) break;
            k_off = r16(node.data() + e);
            k_len = r16(node.data() + e + 2);
            v_off = r16(node.data() + e + 4);
            v_len = r16(node.data() + e + 6);
        }

        const size_t kp = key_area + k_off;
        if (kp + k_len > node.size() || kp + 8 > node.size() || v_off > val_area_end) {
            continue;
        }
        const size_t vp = val_area_end - v_off;
        if (vp + v_len > node.size()) {
            continue;
        }

        if (!is_leaf) {
            if (v_len >= 8) {
                const uint64_t child_oid = r64(node.data() + vp);
                const uint64_t child_paddr = omap_lookup(fs_omap_paddr_, child_oid, nullptr);
                index_fs_btree(child_paddr != 0 ? child_paddr : child_oid, out_err);
            }
            continue;
        }

        const uint64_t obj_id_and_type = r64(node.data() + kp);
        const uint64_t obj_id = obj_id_and_type & 0x0FFFFFFFFFFFFFFFull;
        const uint8_t obj_type = static_cast<uint8_t>((obj_id_and_type >> 60) & 0x0Fu);

        if (obj_type == kApfsTypeInode && v_len >= 92) {
            const uint8_t* v = node.data() + vp;
            InodeInfo info{};
            info.inode = obj_id;
            info.parent_id = r64(v + 0);
            info.private_id = r64(v + 8);
            info.ctime_ns = static_cast<int64_t>(r64(v + 16));
            info.mtime_ns = static_cast<int64_t>(r64(v + 24));
            info.nlink = r32(v + 48);
            info.uid = r32(v + 76);
            info.gid = r32(v + 80);
            info.mode = r16(v + 84);
            // Check for uncompressed size in xfield or fallback.
            info.size = (v_len >= 100) ? r64(v + 92) : 0;
            inodes_[obj_id] = info;
        } else if (obj_type == kApfsTypeDirRec && k_len >= 12 && v_len >= 18) {
            const uint16_t name_len = r16(node.data() + kp + 8);
            if (10u + name_len <= k_len) {
                std::string name(reinterpret_cast<const char*>(node.data() + kp + 10),
                                 name_len > 0 && node[kp + 10 + name_len - 1] == '\0' ? name_len - 1 : name_len);
                const uint8_t* v = node.data() + vp;
                VfsDirEntry de{};
                de.name = std::move(name);
                de.inode = r64(v + 0);
                const uint16_t dt = r16(v + 16) & 0x0Fu;
                switch (dt) {
                    case 4: de.type = VfsFileType::Directory; break;
                    case 8: de.type = VfsFileType::Regular; break;
                    case 10: de.type = VfsFileType::Symlink; break;
                    default: de.type = VfsFileType::Unknown; break;
                }
                dir_entries_[obj_id].push_back(std::move(de));
            }
        } else if (obj_type == kApfsTypeFileExtent && k_len >= 16 && v_len >= 24) {
            ExtentInfo ext{};
            ext.logical_addr = r64(node.data() + kp + 8);
            ext.length = r64(node.data() + vp + 0) & 0x00FFFFFFFFFFFFFFull;
            ext.phys_block = r64(node.data() + vp + 8);
            extents_[obj_id].push_back(ext);
        } else if (obj_type == kApfsTypeXattr && k_len >= 10 && v_len >= 4) {
            const uint16_t name_len = r16(node.data() + kp + 8);
            if (10u + name_len <= k_len) {
                std::string name(reinterpret_cast<const char*>(node.data() + kp + 10),
                                 name_len > 0 && node[kp + 10 + name_len - 1] == '\0' ? name_len - 1 : name_len);
                const uint16_t xdata_len = r16(node.data() + vp + 2);
                if (4u + xdata_len <= v_len) {
                    std::vector<uint8_t> val(node.data() + vp + 4, node.data() + vp + 4 + xdata_len);
                    xattrs_[obj_id][std::move(name)] = std::move(val);
                }
            }
        }
    }
}

std::shared_ptr<ApfsReader> ApfsReader::open(std::shared_ptr<BlockDevice> device,
                                             uint32_t volume_index,
                                             std::string* out_err) {
    if (!device || device->size() < 4096) {
        if (out_err) *out_err = "APFS device too small";
        return nullptr;
    }

    uint8_t nx_hdr[256];
    if (!device->read_exact(0, nx_hdr, sizeof(nx_hdr), out_err)) {
        return nullptr;
    }

    if (r32(nx_hdr + 32) != kNxMagic) {
        if (out_err) *out_err = "Invalid APFS NXSB magic";
        return nullptr;
    }

    auto reader = std::make_shared<ApfsReader>();
    reader->dev_ = std::move(device);
    reader->block_size_ = r32(nx_hdr + 36);
    if (reader->block_size_ == 0) {
        reader->block_size_ = 4096;
    }

    const uint64_t nx_omap_paddr = r64(nx_hdr + 160);
    const uint64_t vol_oid = r64(nx_hdr + 184 + static_cast<size_t>(volume_index) * 8u);
    if (vol_oid == 0) {
        if (out_err) *out_err = "APFS volume index not found";
        return nullptr;
    }

    uint64_t vol_paddr = reader->omap_lookup(nx_omap_paddr, vol_oid, out_err);
    if (vol_paddr == 0) {
        vol_paddr = vol_oid; // Direct physical block fallback for minimal synthetic images
    }

    std::vector<uint8_t> apsb;
    if (!reader->read_block(vol_paddr, apsb, out_err) || apsb.size() < 256) {
        return nullptr;
    }

    if (r32(apsb.data() + 32) != kApsbMagic) {
        if (out_err) *out_err = "Invalid APFS APSB magic";
        return nullptr;
    }

    reader->fs_omap_paddr_ = r64(apsb.data() + 128);
    reader->fs_root_oid_ = r64(apsb.data() + 136);

    // Volume name at offset 704 (256 bytes) if block is large enough, else check 176.
    if (apsb.size() >= 704 + 256 && apsb[704] != 0) {
        reader->volume_name_ = reinterpret_cast<const char*>(apsb.data() + 704);
    } else if (apsb.size() >= 176 + 64 && apsb[176] != 0) {
        reader->volume_name_ = reinterpret_cast<const char*>(apsb.data() + 176);
    }

    uint64_t root_paddr = reader->omap_lookup(reader->fs_omap_paddr_, reader->fs_root_oid_, nullptr);
    if (root_paddr == 0) {
        root_paddr = reader->fs_root_oid_;
    }

    reader->index_fs_btree(root_paddr, out_err);
    reader->indexed_ = true;
    return reader;
}

bool ApfsReader::resolve_path(const std::string& path, uint64_t& out_inode, std::string* out_err) {
    out_inode = kRootDirInode;
    auto parts = split_path(path);
    for (const auto& part : parts) {
        auto it = dir_entries_.find(out_inode);
        if (it == dir_entries_.end()) {
            if (out_err) *out_err = "APFS path not found: " + path;
            return false;
        }
        bool found = false;
        for (const auto& de : it->second) {
            if (de.name == part) {
                out_inode = de.inode;
                found = true;
                break;
            }
        }
        if (!found) {
            if (out_err) *out_err = "APFS path not found: " + path;
            return false;
        }
    }
    return true;
}

bool ApfsReader::stat(const std::string& path, VfsStat& out, std::string* out_err) {
    uint64_t ino = 0;
    if (!resolve_path(path, ino, out_err)) {
        return false;
    }
    auto it = inodes_.find(ino);
    if (it == inodes_.end()) {
        if (ino == kRootDirInode) {
            out = VfsStat{};
            out.inode = kRootDirInode;
            out.type = VfsFileType::Directory;
            out.mode = 0040755;
            return true;
        }
        if (out_err) *out_err = "APFS inode not found: " + std::to_string(ino);
        return false;
    }

    const auto& info = it->second;
    out.inode = info.inode;
    out.type = mode_to_vfs_type(info.mode);
    out.mode = info.mode;
    out.uid = info.uid;
    out.gid = info.gid;
    out.size = info.size;
    out.mtime_ns = info.mtime_ns;
    out.ctime_ns = info.ctime_ns;
    out.nlink = info.nlink;
    return true;
}

bool ApfsReader::readdir(const std::string& path, std::vector<VfsDirEntry>& out, std::string* out_err) {
    out.clear();
    uint64_t ino = 0;
    if (!resolve_path(path, ino, out_err)) {
        return false;
    }
    auto it = dir_entries_.find(ino);
    if (it != dir_entries_.end()) {
        out = it->second;
    }
    return true;
}

bool ApfsReader::decode_decmpfs(const std::vector<uint8_t>& xattr_val,
                                uint64_t /*inode*/,
                                std::vector<uint8_t>& out,
                                std::string* out_err) {
    if (xattr_val.size() < 16 || r32(xattr_val.data()) != kDecmpfsMagic) {
        if (out_err) *out_err = "Invalid decmpfs header";
        return false;
    }
    const uint32_t comp_type = r32(xattr_val.data() + 4);
    const uint64_t uncomp_size = r64(xattr_val.data() + 8);
    const uint8_t* payload = xattr_val.data() + 16;
    const size_t payload_len = xattr_val.size() - 16;

    if (comp_type == 3) {
        // Inline zlib
        if (payload_len > 0 && payload[0] == 0xFF) {
            out.assign(payload + 1, payload + payload_len);
            return true;
        }
        return decompress_zlib(payload, payload_len, out, static_cast<size_t>(uncomp_size), out_err);
    }
    if (comp_type == 7) {
        // Inline LZVN
        if (payload_len > 0 && payload[0] == 0x06) {
            out.assign(payload + 1, payload + payload_len);
            return true;
        }
        return decompress_lzvn(payload, payload_len, out, static_cast<size_t>(uncomp_size), out_err);
    }
    if (comp_type == 11) {
        // Inline LZFSE
        return decompress_lzfse(payload, payload_len, out, static_cast<size_t>(uncomp_size), out_err);
    }
    if (out_err) *out_err = "Unsupported decmpfs type: " + std::to_string(comp_type);
    return false;
}

bool ApfsReader::open_read(const std::string& path, std::vector<uint8_t>& out, std::string* out_err) {
    out.clear();
    uint64_t ino = 0;
    if (!resolve_path(path, ino, out_err)) {
        return false;
    }

    // Check for decmpfs inline compressed data first.
    auto xit = xattrs_.find(ino);
    if (xit != xattrs_.end()) {
        auto dit = xit->second.find("com.apple.decmpfs");
        if (dit != xit->second.end()) {
            return decode_decmpfs(dit->second, ino, out, out_err);
        }
    }

    auto eit = extents_.find(ino);
    if (eit == extents_.end() || eit->second.empty()) {
        return true; // Empty file
    }

    std::vector<ExtentInfo> exts = eit->second;
    std::sort(exts.begin(), exts.end(), [](const ExtentInfo& a, const ExtentInfo& b) {
        return a.logical_addr < b.logical_addr;
    });

    uint64_t total_size = 0;
    auto iit = inodes_.find(ino);
    if (iit != inodes_.end() && iit->second.size > 0) {
        total_size = iit->second.size;
    } else {
        for (const auto& e : exts) {
            total_size = std::max(total_size, e.logical_addr + e.length);
        }
    }

    out.assign(static_cast<size_t>(total_size), 0);
    for (const auto& e : exts) {
        if (e.logical_addr >= total_size) continue;
        const size_t to_read = static_cast<size_t>(std::min<uint64_t>(e.length, total_size - e.logical_addr));
        if (!dev_->read_exact(e.phys_block * block_size_, out.data() + e.logical_addr, to_read, out_err)) {
            return false;
        }
    }

    return true;
}

bool ApfsReader::readlink(const std::string& path, std::string& out, std::string* out_err) {
    std::vector<uint8_t> data;
    if (!getxattr(path, "com.apple.fs.symlink", data, nullptr)) {
        if (!open_read(path, data, out_err)) {
            return false;
        }
    }
    while (!data.empty() && data.back() == 0) {
        data.pop_back();
    }
    out.assign(reinterpret_cast<const char*>(data.data()), data.size());
    return true;
}

bool ApfsReader::getxattr(const std::string& path,
                          const std::string& name,
                          std::vector<uint8_t>& out,
                          std::string* out_err) {
    out.clear();
    uint64_t ino = 0;
    if (!resolve_path(path, ino, out_err)) {
        return false;
    }
    auto xit = xattrs_.find(ino);
    if (xit == xattrs_.end()) {
        if (out_err) *out_err = "APFS xattr not found: " + name;
        return false;
    }
    auto nit = xit->second.find(name);
    if (nit == xit->second.end()) {
        if (out_err) *out_err = "APFS xattr not found: " + name;
        return false;
    }
    out = nit->second;
    return true;
}

} // namespace winxnu::fs
