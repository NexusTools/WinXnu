#include "fs_images/partition_map.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace winxnu::fs {

namespace {

uint16_t read_be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

uint32_t read_be32(const uint8_t* p) {
    return (static_cast<uint32_t>(p[0]) << 24) |
           (static_cast<uint32_t>(p[1]) << 16) |
           (static_cast<uint32_t>(p[2]) << 8) |
           static_cast<uint32_t>(p[3]);
}

uint32_t read_le32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t read_le64(const uint8_t* p) {
    return static_cast<uint64_t>(read_le32(p)) |
           (static_cast<uint64_t>(read_le32(p + 4)) << 32);
}

std::string format_guid(const uint8_t g[16]) {
    char buf[40] = {};
    std::snprintf(buf, sizeof(buf),
                  "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                  g[3], g[2], g[1], g[0],
                  g[5], g[4],
                  g[7], g[6],
                  g[8], g[9],
                  g[10], g[11], g[12], g[13], g[14], g[15]);
    return std::string(buf);
}

std::string utf16le_to_utf8(const uint8_t* data, size_t byte_len) {
    std::string out;
    out.reserve(byte_len / 2);
    for (size_t i = 0; i + 1 < byte_len; i += 2) {
        uint16_t ch = static_cast<uint16_t>(data[i] | (data[i + 1] << 8));
        if (ch == 0) {
            break;
        }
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

std::string cstr_trim(const uint8_t* data, size_t max_len) {
    size_t n = 0;
    while (n < max_len && data[n] != 0) {
        ++n;
    }
    return std::string(reinterpret_cast<const char*>(data), n);
}

bool try_parse_gpt(const std::shared_ptr<BlockDevice>& disk, uint32_t sector_size, PartitionTable& out) {
    if (disk->size() < static_cast<uint64_t>(sector_size) * 2u) {
        return false;
    }

    std::vector<uint8_t> hdr(sector_size);
    if (!disk->read_exact(sector_size, hdr.data(), 92, nullptr)) {
        return false;
    }
    if (std::memcmp(hdr.data(), "EFI PART", 8) != 0) {
        return false;
    }

    const uint64_t entry_lba = read_le64(hdr.data() + 72);
    const uint32_t num_entries = read_le32(hdr.data() + 80);
    const uint32_t entry_size = read_le32(hdr.data() + 84);

    if (entry_size < 128 || num_entries == 0 || num_entries > 4096) {
        return false;
    }

    out.scheme = PartitionScheme::Gpt;
    out.block_size = sector_size;
    out.partitions.clear();

    const uint64_t table_off = entry_lba * sector_size;
    std::vector<uint8_t> entry(entry_size);

    for (uint32_t i = 0; i < num_entries; ++i) {
        const uint64_t off = table_off + static_cast<uint64_t>(i) * entry_size;
        if (off + entry_size > disk->size()) {
            break;
        }
        if (!disk->read_exact(off, entry.data(), entry_size, nullptr)) {
            break;
        }

        bool is_zero = true;
        for (int b = 0; b < 16; ++b) {
            if (entry[b] != 0) {
                is_zero = false;
                break;
            }
        }
        if (is_zero) {
            continue;
        }

        const uint64_t first_lba = read_le64(entry.data() + 32);
        const uint64_t last_lba = read_le64(entry.data() + 40);
        if (last_lba < first_lba) {
            continue;
        }

        PartitionInfo p{};
        p.index = i;
        std::memcpy(p.type_guid.data(), entry.data(), 16);
        p.type_name = format_guid(entry.data());
        p.name = utf16le_to_utf8(entry.data() + 56, 72);
        p.start_offset = first_lba * sector_size;
        p.length = (last_lba - first_lba + 1u) * sector_size;
        out.partitions.push_back(std::move(p));
    }

    return true;
}

bool try_parse_apm(const std::shared_ptr<BlockDevice>& disk, PartitionTable& out) {
    if (disk->size() < 1024) {
        return false;
    }

    uint8_t drvr[512];
    if (!disk->read_exact(0, drvr, sizeof(drvr), nullptr)) {
        return false;
    }
    if (read_be16(drvr) != 0x4552u) { // "ER"
        return false;
    }

    uint32_t blk_size = read_be16(drvr + 2);
    if (blk_size == 0) {
        blk_size = 512;
    }

    if (disk->size() < static_cast<uint64_t>(blk_size) * 2u) {
        return false;
    }

    std::vector<uint8_t> pm(blk_size);
    if (!disk->read_exact(blk_size, pm.data(), pm.size(), nullptr)) {
        return false;
    }
    if (read_be16(pm.data()) != 0x504Du) { // "PM"
        return false;
    }

    const uint32_t map_blk_cnt = read_be32(pm.data() + 4);
    if (map_blk_cnt == 0 || map_blk_cnt > 1024) {
        return false;
    }

    out.scheme = PartitionScheme::Apm;
    out.block_size = blk_size;
    out.partitions.clear();

    for (uint32_t i = 0; i < map_blk_cnt; ++i) {
        const uint64_t off = static_cast<uint64_t>(i + 1u) * blk_size;
        if (off + blk_size > disk->size()) {
            break;
        }
        if (!disk->read_exact(off, pm.data(), pm.size(), nullptr)) {
            break;
        }
        if (read_be16(pm.data()) != 0x504Du) {
            break;
        }

        PartitionInfo p{};
        p.index = i;
        const uint32_t start_blk = read_be32(pm.data() + 8);
        const uint32_t blk_cnt = read_be32(pm.data() + 12);
        p.name = cstr_trim(pm.data() + 16, 32);
        p.type_name = cstr_trim(pm.data() + 48, 32);
        p.start_offset = static_cast<uint64_t>(start_blk) * blk_size;
        p.length = static_cast<uint64_t>(blk_cnt) * blk_size;
        out.partitions.push_back(std::move(p));
    }

    return !out.partitions.empty();
}

} // namespace

std::shared_ptr<BlockDevice> PartitionTable::open_partition(
    const std::shared_ptr<BlockDevice>& disk,
    size_t idx) const {
    if (!disk || idx >= partitions.size()) {
        return nullptr;
    }
    const auto& p = partitions[idx];
    return std::make_shared<SliceBlockDevice>(disk, p.start_offset, p.length, block_size);
}

PartitionTable parse_partition_map(const std::shared_ptr<BlockDevice>& disk, std::string* out_err) {
    PartitionTable table{};
    if (!disk) {
        if (out_err) *out_err = "Null block device";
        return table;
    }

    // Try GPT with 512-byte sectors, then 4096-byte sectors.
    if (try_parse_gpt(disk, 512, table)) {
        return table;
    }
    if (try_parse_gpt(disk, 4096, table)) {
        return table;
    }

    // Try Apple Partition Map.
    if (try_parse_apm(disk, table)) {
        return table;
    }

    // Raw partitionless fallback.
    table.scheme = PartitionScheme::Raw;
    table.block_size = disk->block_size();
    table.partitions.push_back(PartitionInfo{
        0,
        "raw",
        "raw",
        {},
        0,
        disk->size(),
    });
    return table;
}

} // namespace winxnu::fs
