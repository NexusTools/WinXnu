#include "fs_images/iso9660_reader.h"

#include <algorithm>
#include <cstring>

namespace winxnu::fs {

namespace {

uint16_t r16le(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

uint32_t r32le(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

std::string trim_spaces(std::string s) {
    while (!s.empty() && (s.back() == ' ' || s.back() == '\0')) {
        s.pop_back();
    }
    return s;
}

std::string decode_utf16be(const uint8_t* p, size_t byte_len) {
    std::string out;
    out.reserve(byte_len / 2);
    for (size_t i = 0; i + 1 < byte_len; i += 2) {
        uint16_t ch = static_cast<uint16_t>((static_cast<uint16_t>(p[i]) << 8) | p[i + 1]);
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

std::string strip_iso_version(std::string name) {
    size_t semi = name.find(';');
    if (semi != std::string::npos) {
        name.resize(semi);
    }
    if (!name.empty() && name.back() == '.') {
        name.pop_back();
    }
    return name;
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

bool eq_case_insensitive(const std::string& a, const std::string& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        char ca = (a[i] >= 'A' && a[i] <= 'Z') ? static_cast<char>(a[i] - 'A' + 'a') : a[i];
        char cb = (b[i] >= 'A' && b[i] <= 'Z') ? static_cast<char>(b[i] - 'A' + 'a') : b[i];
        if (ca != cb) return false;
    }
    return true;
}

} // namespace

std::shared_ptr<Iso9660Reader> Iso9660Reader::open(std::shared_ptr<BlockDevice> device, std::string* out_err) {
    if (!device || device->size() < 17u * kSectorSize) {
        if (out_err) *out_err = "ISO 9660 image too small";
        return nullptr;
    }

    auto reader = std::make_shared<Iso9660Reader>();
    reader->dev_ = std::move(device);

    bool found_pvd = false;
    uint8_t sec[kSectorSize];

    for (uint32_t lba = 16; lba < 32; ++lba) {
        const uint64_t off = static_cast<uint64_t>(lba) * kSectorSize;
        if (off + kSectorSize > reader->dev_->size()) {
            break;
        }
        if (!reader->dev_->read_exact(off, sec, kSectorSize, out_err)) {
            return nullptr;
        }
        if (std::memcmp(sec + 1, "CD001", 5) != 0) {
            break;
        }

        const uint8_t type = sec[0];
        if (type == 255) { // Volume Descriptor Set Terminator
            break;
        }

        if (type == 1 && !found_pvd) {
            // Primary Volume Descriptor
            found_pvd = true;
            reader->is_joliet_ = false;
            reader->volume_name_ = trim_spaces(std::string(reinterpret_cast<const char*>(sec + 40), 32));
            reader->logical_block_size_ = r16le(sec + 128);
            if (reader->logical_block_size_ == 0) reader->logical_block_size_ = kSectorSize;
            reader->root_.name = "/";
            reader->root_.extent_lba = r32le(sec + 156 + 2);
            reader->root_.data_length = r32le(sec + 156 + 10);
            reader->root_.is_dir = true;
        } else if (type == 2) {
            // Supplementary Volume Descriptor: check Joliet escape sequences (UCS-2 Level 1/2/3).
            if (sec[88] == 0x25 && sec[89] == 0x2F &&
                (sec[90] == 0x40 || sec[90] == 0x43 || sec[90] == 0x45)) {
                found_pvd = true;
                reader->is_joliet_ = true;
                reader->volume_name_ = trim_spaces(decode_utf16be(sec + 40, 32));
                reader->logical_block_size_ = r16le(sec + 128);
                if (reader->logical_block_size_ == 0) reader->logical_block_size_ = kSectorSize;
                reader->root_.name = "/";
                reader->root_.extent_lba = r32le(sec + 156 + 2);
                reader->root_.data_length = r32le(sec + 156 + 10);
                reader->root_.is_dir = true;
            }
        }
    }

    if (!found_pvd) {
        if (out_err) *out_err = "No ISO 9660 volume descriptor found";
        return nullptr;
    }

    return reader;
}

bool Iso9660Reader::read_dir_records(uint32_t lba, uint32_t length, std::vector<DirRec>& out, std::string* out_err) {
    out.clear();
    std::vector<uint8_t> buf;
    if (!dev_->read_bytes(static_cast<uint64_t>(lba) * logical_block_size_, length, buf, out_err)) {
        return false;
    }

    size_t pos = 0;
    while (pos < buf.size()) {
        const uint8_t rec_len = buf[pos];
        if (rec_len == 0) {
            // Advance to next logical block boundary.
            size_t next = ((pos / logical_block_size_) + 1u) * logical_block_size_;
            if (next <= pos) break;
            pos = next;
            continue;
        }
        if (pos + rec_len > buf.size() || rec_len < 34) {
            break;
        }

        const uint8_t* r = buf.data() + pos;
        const uint32_t ext_lba = r32le(r + 2);
        const uint32_t data_len = r32le(r + 10);
        const uint8_t flags = r[25];
        const uint8_t id_len = r[32];

        if (33u + id_len <= rec_len) {
            // Skip "." (0x00) and ".." (0x01)
            if (!(id_len == 1 && (r[33] == 0x00 || r[33] == 0x01))) {
                DirRec dr{};
                dr.extent_lba = ext_lba;
                dr.data_length = data_len;
                dr.is_dir = (flags & 0x02u) != 0;
                if (is_joliet_) {
                    dr.name = strip_iso_version(decode_utf16be(r + 33, id_len));
                } else {
                    dr.name = strip_iso_version(std::string(reinterpret_cast<const char*>(r + 33), id_len));
                }
                out.push_back(std::move(dr));
            }
        }
        pos += rec_len;
    }
    return true;
}

bool Iso9660Reader::resolve(const std::string& path, DirRec& out, std::string* out_err) {
    out = root_;
    auto parts = split_path(path);
    std::vector<DirRec> entries;
    for (const auto& part : parts) {
        if (!out.is_dir) {
            if (out_err) *out_err = "ISO 9660 component is not a directory: " + path;
            return false;
        }
        if (!read_dir_records(out.extent_lba, out.data_length, entries, out_err)) {
            return false;
        }
        bool found = false;
        for (const auto& e : entries) {
            if (e.name == part || (!is_joliet_ && eq_case_insensitive(e.name, part))) {
                out = e;
                found = true;
                break;
            }
        }
        if (!found) {
            if (out_err) *out_err = "ISO 9660 path not found: " + path;
            return false;
        }
    }
    return true;
}

bool Iso9660Reader::stat(const std::string& path, VfsStat& out, std::string* out_err) {
    DirRec dr{};
    if (!resolve(path, dr, out_err)) {
        return false;
    }
    out = VfsStat{};
    out.inode = dr.extent_lba;
    out.type = dr.is_dir ? VfsFileType::Directory : VfsFileType::Regular;
    out.mode = dr.is_dir ? 0040555u : 0100444u;
    out.size = dr.data_length;
    out.nlink = 1;
    return true;
}

bool Iso9660Reader::readdir(const std::string& path, std::vector<VfsDirEntry>& out, std::string* out_err) {
    out.clear();
    DirRec dr{};
    if (!resolve(path, dr, out_err)) {
        return false;
    }
    if (!dr.is_dir) {
        if (out_err) *out_err = "ISO 9660 path is not a directory: " + path;
        return false;
    }
    std::vector<DirRec> entries;
    if (!read_dir_records(dr.extent_lba, dr.data_length, entries, out_err)) {
        return false;
    }
    for (auto& e : entries) {
        out.push_back(VfsDirEntry{std::move(e.name), e.extent_lba,
                                  e.is_dir ? VfsFileType::Directory : VfsFileType::Regular});
    }
    return true;
}

bool Iso9660Reader::open_read(const std::string& path, std::vector<uint8_t>& out, std::string* out_err) {
    out.clear();
    DirRec dr{};
    if (!resolve(path, dr, out_err)) {
        return false;
    }
    if (dr.is_dir) {
        if (out_err) *out_err = "ISO 9660 path is a directory: " + path;
        return false;
    }
    return dev_->read_bytes(static_cast<uint64_t>(dr.extent_lba) * logical_block_size_, dr.data_length, out, out_err);
}

bool Iso9660Reader::readlink(const std::string& /*path*/, std::string& /*out*/, std::string* out_err) {
    if (out_err) *out_err = "ISO 9660 does not support symlinks without Rock Ridge";
    return false;
}

bool Iso9660Reader::getxattr(const std::string& /*path*/,
                             const std::string& /*name*/,
                             std::vector<uint8_t>& /*out*/,
                             std::string* out_err) {
    if (out_err) *out_err = "ISO 9660 does not support extended attributes";
    return false;
}

} // namespace winxnu::fs
