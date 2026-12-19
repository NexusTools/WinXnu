#include "fs_images/pbzx_cpio.h"
#include "fs_images/codecs.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace winxnu::fs {

namespace {

uint16_t read_le16(const uint8_t* p) {
    return static_cast<uint16_t>(static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8));
}

uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | static_cast<uint16_t>(p[1]));
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint64_t read_be64(const uint8_t* p) {
    return (static_cast<uint64_t>(read_be32(p)) << 32) |
           static_cast<uint64_t>(read_be32(p + 4));
}

uint64_t parse_octal(const uint8_t* p, size_t n) {
    char tmp[32] = {};
    const size_t take = std::min(n, sizeof(tmp) - 1);
    std::memcpy(tmp, p, take);
    return static_cast<uint64_t>(std::strtoull(tmp, nullptr, 8));
}

uint64_t parse_hex(const uint8_t* p, size_t n) {
    char tmp[32] = {};
    const size_t take = std::min(n, sizeof(tmp) - 1);
    std::memcpy(tmp, p, take);
    return static_cast<uint64_t>(std::strtoull(tmp, nullptr, 16));
}

size_t align4(size_t v) {
    return (v + 3u) & ~size_t{3};
}

size_t align2(size_t v) {
    return (v + 1u) & ~size_t{1};
}

} // namespace

bool stream_pbzx(const std::shared_ptr<BlockDevice>& source,
                 const std::function<bool(const uint8_t* data, size_t len)>& on_chunk,
                 std::string* out_err) {
    if (!source || source->size() < 12) {
        if (out_err) {
            *out_err = "pbzx source too small";
        }
        return false;
    }

    uint8_t hdr[12];
    if (!source->read_exact(0, hdr, sizeof(hdr), out_err)) {
        return false;
    }

    if (std::memcmp(hdr, "pbzx", 4) != 0) {
        if (out_err) {
            *out_err = "Invalid pbzx magic";
        }
        return false;
    }

    uint64_t flags = read_be64(hdr + 4);
    uint64_t off = 12;
    std::vector<uint8_t> comp_buf;
    std::vector<uint8_t> raw_buf;

    // Bit 24 (0x01000000) indicates more chunks follow.
    while ((flags & 0x01000000ull) != 0) {
        if (off + 16 > source->size()) {
            if (out_err) {
                *out_err = "pbzx truncated chunk header";
            }
            return false;
        }

        uint8_t chdr[16];
        if (!source->read_exact(off, chdr, sizeof(chdr), out_err)) {
            return false;
        }
        off += 16;

        flags = read_be64(chdr + 0);
        const uint64_t chunk_len = read_be64(chdr + 8);
        if (off + chunk_len > source->size()) {
            if (out_err) {
                *out_err = "pbzx chunk exceeds source size";
            }
            return false;
        }

        if (!source->read_bytes(off, static_cast<size_t>(chunk_len), comp_buf, out_err)) {
            return false;
        }
        off += chunk_len;

        // XZ magic: FD 37 7A 58 5A 00
        if (comp_buf.size() >= 6 &&
            comp_buf[0] == 0xFD && comp_buf[1] == 0x37 && comp_buf[2] == 0x7A &&
            comp_buf[3] == 0x58 && comp_buf[4] == 0x5A && comp_buf[5] == 0x00) {
            if (!decompress_xz_or_lzma(comp_buf.data(), comp_buf.size(), raw_buf, 0, out_err)) {
                return false;
            }
            if (!raw_buf.empty() && !on_chunk(raw_buf.data(), raw_buf.size())) {
                return false;
            }
        } else {
            if (!comp_buf.empty() && !on_chunk(comp_buf.data(), comp_buf.size())) {
                return false;
            }
        }

        if (off >= source->size()) {
            break;
        }
    }

    return true;
}

bool decompress_pbzx(const std::shared_ptr<BlockDevice>& source,
                     std::vector<uint8_t>& out,
                     std::string* out_err) {
    out.clear();
    return stream_pbzx(
        source,
        [&](const uint8_t* data, size_t len) {
            out.insert(out.end(), data, data + len);
            return true;
        },
        out_err);
}

bool parse_cpio_stream(const uint8_t* data,
                       size_t len,
                       const std::function<bool(const CpioEntry& entry)>& on_entry,
                       std::string* out_err) {
    size_t pos = 0;

    while (pos < len) {
        if (pos + 6 > len) {
            if (out_err) {
                *out_err = "Truncated cpio header";
            }
            return false;
        }

        CpioEntry entry{};
        size_t name_size = 0;
        size_t data_pos = 0;
        size_t next_pos = 0;

        if (std::memcmp(data + pos, "070707", 6) == 0) {
            // odc (portable ASCII octal) - 76 byte header
            if (pos + 76 > len) {
                if (out_err) {
                    *out_err = "Truncated odc cpio header";
                }
                return false;
            }
            entry.mode = static_cast<uint32_t>(parse_octal(data + pos + 18, 6));
            entry.uid = static_cast<uint32_t>(parse_octal(data + pos + 24, 6));
            entry.gid = static_cast<uint32_t>(parse_octal(data + pos + 30, 6));
            entry.mtime = parse_octal(data + pos + 48, 11);
            name_size = static_cast<size_t>(parse_octal(data + pos + 59, 6));
            entry.size = parse_octal(data + pos + 65, 11);

            const size_t name_pos = pos + 76;
            if (name_pos + name_size > len) {
                if (out_err) {
                    *out_err = "Truncated odc cpio name";
                }
                return false;
            }
            entry.path.assign(reinterpret_cast<const char*>(data + name_pos),
                              name_size > 0 && data[name_pos + name_size - 1] == '\0' ? name_size - 1 : name_size);
            data_pos = name_pos + name_size;
            next_pos = data_pos + static_cast<size_t>(entry.size);
        } else if (std::memcmp(data + pos, "070701", 6) == 0 || std::memcmp(data + pos, "070702", 6) == 0) {
            // newc / crc (SVR4 ASCII hex) - 110 byte header
            if (pos + 110 > len) {
                if (out_err) {
                    *out_err = "Truncated newc cpio header";
                }
                return false;
            }
            entry.mode = static_cast<uint32_t>(parse_hex(data + pos + 14, 8));
            entry.uid = static_cast<uint32_t>(parse_hex(data + pos + 22, 8));
            entry.gid = static_cast<uint32_t>(parse_hex(data + pos + 30, 8));
            entry.mtime = parse_hex(data + pos + 46, 8);
            entry.size = parse_hex(data + pos + 54, 8);
            name_size = static_cast<size_t>(parse_hex(data + pos + 94, 8));

            const size_t name_pos = pos + 110;
            if (name_pos + name_size > len) {
                if (out_err) {
                    *out_err = "Truncated newc cpio name";
                }
                return false;
            }
            entry.path.assign(reinterpret_cast<const char*>(data + name_pos),
                              name_size > 0 && data[name_pos + name_size - 1] == '\0' ? name_size - 1 : name_size);
            data_pos = pos + align4(110 + name_size);
            next_pos = data_pos + align4(static_cast<size_t>(entry.size));
        } else {
            // Binary cpio (070707 octal = 0x71C7) - 26 byte header
            const uint16_t magic_le = read_le16(data + pos);
            const uint16_t magic_be = read_be16(data + pos);
            if (magic_le != 0x71C7u && magic_be != 0x71C7u) {
                if (out_err) {
                    *out_err = "Invalid cpio magic at offset " + std::to_string(pos);
                }
                return false;
            }
            const bool is_be = (magic_be == 0x71C7u && magic_le != 0x71C7u);
            auto r16 = is_be ? read_be16 : read_le16;

            if (pos + 26 > len) {
                if (out_err) {
                    *out_err = "Truncated binary cpio header";
                }
                return false;
            }

            entry.mode = r16(data + pos + 6);
            entry.uid = r16(data + pos + 8);
            entry.gid = r16(data + pos + 10);
            entry.mtime = (static_cast<uint64_t>(r16(data + pos + 16)) << 16) | r16(data + pos + 18);
            name_size = r16(data + pos + 20);
            entry.size = (static_cast<uint64_t>(r16(data + pos + 22)) << 16) | r16(data + pos + 24);

            const size_t name_pos = pos + 26;
            if (name_pos + name_size > len) {
                if (out_err) {
                    *out_err = "Truncated binary cpio name";
                }
                return false;
            }
            entry.path.assign(reinterpret_cast<const char*>(data + name_pos),
                              name_size > 0 && data[name_pos + name_size - 1] == '\0' ? name_size - 1 : name_size);
            data_pos = pos + align2(26 + name_size);
            next_pos = data_pos + align2(static_cast<size_t>(entry.size));
        }

        if (entry.path == "TRAILER!!!") {
            return true;
        }

        if (data_pos + entry.size > len) {
            if (out_err) {
                *out_err = "Truncated cpio entry data for " + entry.path;
            }
            return false;
        }

        entry.data.assign(data + data_pos, data + data_pos + static_cast<size_t>(entry.size));
        if (!on_entry(entry)) {
            return false;
        }
        pos = next_pos;
    }

    return true;
}

} // namespace winxnu::fs
