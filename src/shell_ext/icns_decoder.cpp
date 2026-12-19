#include "shell_ext/icns_decoder.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <unordered_map>

namespace winxnu::shell {
namespace {

constexpr std::uint32_t make_fourcc(char a, char b, char c, char d) noexcept {
    return (static_cast<std::uint32_t>(static_cast<std::uint8_t>(a)) << 24) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(b)) << 16) |
           (static_cast<std::uint32_t>(static_cast<std::uint8_t>(c)) << 8) |
           static_cast<std::uint32_t>(static_cast<std::uint8_t>(d));
}

constexpr std::uint32_t kIcnsMagic = make_fourcc('i', 'c', 'n', 's');

constexpr std::uint32_t kTypeIc10 = make_fourcc('i', 'c', '1', '0'); // 1024 (512@2x) PNG
constexpr std::uint32_t kTypeIc09 = make_fourcc('i', 'c', '0', '9'); // 512 PNG
constexpr std::uint32_t kTypeIc08 = make_fourcc('i', 'c', '0', '8'); // 256 PNG
constexpr std::uint32_t kTypeIc07 = make_fourcc('i', 'c', '0', '7'); // 128 PNG
constexpr std::uint32_t kTypeIcp6 = make_fourcc('i', 'c', 'p', '6'); // 64 PNG
constexpr std::uint32_t kTypeIcp5 = make_fourcc('i', 'c', 'p', '5'); // 32 PNG
constexpr std::uint32_t kTypeIcp4 = make_fourcc('i', 'c', 'p', '4'); // 16 PNG

constexpr std::uint32_t kTypeIs32 = make_fourcc('i', 's', '3', '2'); // 16x16 24-bit RGB
constexpr std::uint32_t kTypeIl32 = make_fourcc('i', 'l', '3', '2'); // 32x32 24-bit RGB
constexpr std::uint32_t kTypeIt32 = make_fourcc('i', 't', '3', '2'); // 128x128 24-bit RGB

constexpr std::uint32_t kTypeS8mk = make_fourcc('s', '8', 'm', 'k'); // 16x16 8-bit mask
constexpr std::uint32_t kTypeL8mk = make_fourcc('l', '8', 'm', 'k'); // 32x32 8-bit mask
constexpr std::uint32_t kTypeT8mk = make_fourcc('t', '8', 'm', 'k'); // 128x128 8-bit mask

constexpr std::array<std::uint8_t, 8> kPngSignature = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};

std::uint32_t read_be32(const std::uint8_t* p) noexcept {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

void write_le16(std::vector<std::uint8_t>& out, std::uint16_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
}

void write_le32(std::vector<std::uint8_t>& out, std::uint32_t v) {
    out.push_back(static_cast<std::uint8_t>(v & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFF));
    out.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFF));
}

bool has_png_signature(std::span<const std::uint8_t> data) noexcept {
    if (data.size() < kPngSignature.size()) {
        return false;
    }
    return std::memcmp(data.data(), kPngSignature.data(), kPngSignature.size()) == 0;
}

std::uint32_t png_chunk_size(std::uint32_t type) noexcept {
    switch (type) {
        case kTypeIc10: return 1024;
        case kTypeIc09: return 512;
        case kTypeIc08: return 256;
        case kTypeIc07: return 128;
        case kTypeIcp6: return 64;
        case kTypeIcp5: return 32;
        case kTypeIcp4: return 16;
        default: return 0;
    }
}

// Decodes Apple's ICNS PackBits-like per-channel RGB stream (R..., G..., B...).
// For it32, a leading 4-byte zero header may be present.
bool decode_legacy_rgb_to_bgra(std::uint32_t dim,
                               std::span<const std::uint8_t> rgb_data,
                               std::span<const std::uint8_t> mask_data,
                               std::vector<std::uint8_t>& out_bgra) {
    const std::size_t pixel_count = static_cast<std::size_t>(dim) * static_cast<std::size_t>(dim);
    if (dim == 128 && rgb_data.size() >= 4 &&
        rgb_data[0] == 0 && rgb_data[1] == 0 && rgb_data[2] == 0 && rgb_data[3] == 0) {
        rgb_data = rgb_data.subspan(4);
    }

    std::vector<std::uint8_t> channels(pixel_count * 3, 0);
    if (rgb_data.size() == pixel_count * 3) {
        // Uncompressed planar RGB.
        std::memcpy(channels.data(), rgb_data.data(), pixel_count * 3);
    } else {
        // Run-length encoded planar RGB.
        std::size_t src = 0;
        std::size_t dst = 0;
        const std::size_t dst_limit = pixel_count * 3;
        while (src < rgb_data.size() && dst < dst_limit) {
            const std::uint8_t code = rgb_data[src++];
            if (code >= 0x80) {
                const std::size_t run = static_cast<std::size_t>(code) - 125;
                if (src >= rgb_data.size() || dst + run > dst_limit) {
                    return false;
                }
                const std::uint8_t val = rgb_data[src++];
                std::memset(channels.data() + dst, val, run);
                dst += run;
            } else {
                const std::size_t lit = static_cast<std::size_t>(code) + 1;
                if (src + lit > rgb_data.size() || dst + lit > dst_limit) {
                    return false;
                }
                std::memcpy(channels.data() + dst, rgb_data.data() + src, lit);
                src += lit;
                dst += lit;
            }
        }
        if (dst != dst_limit) {
            return false;
        }
    }

    out_bgra.resize(pixel_count * 4);
    const bool has_mask = (mask_data.size() == pixel_count);
    for (std::size_t i = 0; i < pixel_count; ++i) {
        out_bgra[i * 4 + 0] = channels[pixel_count * 2 + i]; // B
        out_bgra[i * 4 + 1] = channels[pixel_count * 1 + i]; // G
        out_bgra[i * 4 + 2] = channels[pixel_count * 0 + i]; // R
        out_bgra[i * 4 + 3] = has_mask ? mask_data[i] : 0xFF; // A
    }
    return true;
}

std::vector<std::uint8_t> build_dib_from_bgra(const IcnsImageEntry& entry) {
    const std::uint32_t w = entry.size;
    const std::uint32_t h = entry.size;
    const std::size_t xor_bytes = static_cast<std::size_t>(w) * h * 4;
    const std::size_t and_stride = ((static_cast<std::size_t>(w) + 31) / 32) * 4;
    const std::size_t and_bytes = and_stride * h;

    std::vector<std::uint8_t> dib;
    dib.reserve(sizeof(BITMAPINFOHEADER) + xor_bytes + and_bytes);

    BITMAPINFOHEADER bih{};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = static_cast<LONG>(w);
    bih.biHeight = static_cast<LONG>(h * 2); // XOR + AND mask height
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = static_cast<DWORD>(xor_bytes);

    const auto* bih_bytes = reinterpret_cast<const std::uint8_t*>(&bih);
    dib.insert(dib.end(), bih_bytes, bih_bytes + sizeof(BITMAPINFOHEADER));

    // Bottom-up XOR BGRA pixels.
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint32_t src_row = h - 1 - y;
        const std::uint8_t* row_ptr = entry.data.data() + static_cast<std::size_t>(src_row) * w * 4;
        dib.insert(dib.end(), row_ptr, row_ptr + static_cast<std::size_t>(w) * 4);
    }

    // Bottom-up 1bpp AND mask (1 = transparent).
    std::vector<std::uint8_t> and_mask(and_bytes, 0);
    for (std::uint32_t y = 0; y < h; ++y) {
        const std::uint32_t src_row = h - 1 - y;
        for (std::uint32_t x = 0; x < w; ++x) {
            const std::uint8_t alpha = entry.data[(static_cast<std::size_t>(src_row) * w + x) * 4 + 3];
            if (alpha == 0) {
                and_mask[y * and_stride + (x / 8)] |= static_cast<std::uint8_t>(0x80u >> (x % 8));
            }
        }
    }
    dib.insert(dib.end(), and_mask.begin(), and_mask.end());
    return dib;
}

} // namespace

const IcnsImageEntry* IcnsIconSet::find_best(std::uint32_t target_size) const noexcept {
    if (entries.empty()) {
        return nullptr;
    }
    const IcnsImageEntry* best = &entries[0];
    std::uint32_t best_diff = (best->size > target_size) ? (best->size - target_size)
                                                         : (target_size - best->size);
    for (const auto& entry : entries) {
        const std::uint32_t diff = (entry.size > target_size) ? (entry.size - target_size)
                                                              : (target_size - entry.size);
        if (diff < best_diff || (diff == best_diff && entry.size > best->size)) {
            best = &entry;
            best_diff = diff;
        }
    }
    return best;
}

Result<IcnsIconSet> parse_icns(std::span<const std::uint8_t> bytes) {
    if (bytes.size() < 8) {
        return Status::Error(ErrorCode::InvalidArgument, "ICNS data too short");
    }
    if (read_be32(bytes.data()) != kIcnsMagic) {
        return Status::Error(ErrorCode::ProtocolError, "Invalid ICNS magic header");
    }
    const std::uint32_t total_len = read_be32(bytes.data() + 4);
    if (total_len < 8 || total_len > bytes.size()) {
        return Status::Error(ErrorCode::ProtocolError, "ICNS declared length out of bounds");
    }

    IcnsIconSet set;
    std::unordered_map<std::uint32_t, std::span<const std::uint8_t>> legacy_rgb;
    std::unordered_map<std::uint32_t, std::span<const std::uint8_t>> legacy_mask;

    std::size_t offset = 8;
    while (offset + 8 <= total_len) {
        const std::uint32_t chunk_type = read_be32(bytes.data() + offset);
        const std::uint32_t chunk_len = read_be32(bytes.data() + offset + 4);
        if (chunk_len < 8 || offset + chunk_len > total_len) {
            return Status::Error(ErrorCode::ProtocolError, "ICNS chunk length out of bounds");
        }
        const auto payload = bytes.subspan(offset + 8, chunk_len - 8);
        offset += chunk_len;

        if (const std::uint32_t dim = png_chunk_size(chunk_type); dim != 0) {
            if (has_png_signature(payload)) {
                IcnsImageEntry entry;
                entry.size = dim;
                entry.is_png = true;
                entry.data.assign(payload.begin(), payload.end());
                set.entries.push_back(std::move(entry));
            }
            continue;
        }

        switch (chunk_type) {
            case kTypeIs32: legacy_rgb[16] = payload; break;
            case kTypeIl32: legacy_rgb[32] = payload; break;
            case kTypeIt32: legacy_rgb[128] = payload; break;
            case kTypeS8mk: legacy_mask[16] = payload; break;
            case kTypeL8mk: legacy_mask[32] = payload; break;
            case kTypeT8mk: legacy_mask[128] = payload; break;
            default: break;
        }
    }

    for (const std::uint32_t dim : {16u, 32u, 128u}) {
        const auto rgb_it = legacy_rgb.find(dim);
        if (rgb_it == legacy_rgb.end()) {
            continue;
        }
        // Prefer PNG chunk if we already decoded one for this size.
        const bool already_have = std::any_of(
            set.entries.begin(), set.entries.end(),
            [dim](const IcnsImageEntry& e) { return e.size == dim; });
        if (already_have) {
            continue;
        }

        std::span<const std::uint8_t> mask_span{};
        if (const auto mask_it = legacy_mask.find(dim); mask_it != legacy_mask.end()) {
            mask_span = mask_it->second;
        }
        std::vector<std::uint8_t> bgra;
        if (decode_legacy_rgb_to_bgra(dim, rgb_it->second, mask_span, bgra)) {
            IcnsImageEntry entry;
            entry.size = dim;
            entry.is_png = false;
            entry.data = std::move(bgra);
            set.entries.push_back(std::move(entry));
        }
    }

    if (set.entries.empty()) {
        return Status::Error(ErrorCode::NotFound, "No supported image chunks found in ICNS");
    }

    std::sort(set.entries.begin(), set.entries.end(),
              [](const IcnsImageEntry& a, const IcnsImageEntry& b) { return a.size < b.size; });
    return set;
}

Result<IcnsIconSet> parse_icns_file(const std::filesystem::path& icns_path) {
    std::ifstream ifs(icns_path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        return Status::Error(ErrorCode::IoError, "Failed to open ICNS file");
    }
    const std::streamsize file_size = ifs.tellg();
    if (file_size <= 0) {
        return Status::Error(ErrorCode::InvalidArgument, "ICNS file is empty");
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> buffer(static_cast<std::size_t>(file_size));
    if (!ifs.read(reinterpret_cast<char*>(buffer.data()), file_size)) {
        return Status::Error(ErrorCode::IoError, "Failed to read ICNS file");
    }
    return parse_icns(buffer);
}

Result<std::vector<std::uint8_t>> encode_ico(const IcnsIconSet& icon_set) {
    if (icon_set.entries.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "Icon set is empty");
    }

    // Standard Windows .ico resolutions (16, 32, 48, 256).
    std::vector<const IcnsImageEntry*> selected;
    for (const std::uint32_t target : {16u, 32u, 48u, 256u}) {
        const auto it = std::find_if(
            icon_set.entries.begin(), icon_set.entries.end(),
            [target](const IcnsImageEntry& e) { return e.size == target; });
        if (it != icon_set.entries.end()) {
            selected.push_back(&(*it));
        }
    }
    if (selected.empty()) {
        for (const auto& entry : icon_set.entries) {
            if (entry.size <= 256) {
                selected.push_back(&entry);
            }
        }
    }
    if (selected.empty()) {
        selected.push_back(&icon_set.entries.front());
    }

    std::vector<std::vector<std::uint8_t>> payloads;
    payloads.reserve(selected.size());
    for (const auto* entry : selected) {
        if (entry->is_png) {
            payloads.push_back(entry->data);
        } else {
            payloads.push_back(build_dib_from_bgra(*entry));
        }
    }

    std::vector<std::uint8_t> ico;
    ico.reserve(6 + selected.size() * 16 + 4096);

    // ICONDIR header.
    write_le16(ico, 0);                                     // idReserved
    write_le16(ico, 1);                                     // idType (1 = icon)
    write_le16(ico, static_cast<std::uint16_t>(selected.size())); // idCount

    std::uint32_t data_offset = static_cast<std::uint32_t>(6 + selected.size() * 16);
    for (std::size_t i = 0; i < selected.size(); ++i) {
        const std::uint32_t dim = selected[i]->size;
        const std::uint8_t wh = (dim >= 256) ? 0 : static_cast<std::uint8_t>(dim);
        ico.push_back(wh);                                  // bWidth
        ico.push_back(wh);                                  // bHeight
        ico.push_back(0);                                   // bColorCount
        ico.push_back(0);                                   // bReserved
        write_le16(ico, 1);                                 // wPlanes
        write_le16(ico, 32);                                // wBitCount
        write_le32(ico, static_cast<std::uint32_t>(payloads[i].size())); // dwBytesInRes
        write_le32(ico, data_offset);                       // dwImageOffset
        data_offset += static_cast<std::uint32_t>(payloads[i].size());
    }

    for (const auto& payload : payloads) {
        ico.insert(ico.end(), payload.begin(), payload.end());
    }
    return ico;
}

Status write_ico_file(const IcnsIconSet& icon_set, const std::filesystem::path& output_path) {
    auto encoded = encode_ico(icon_set);
    if (!encoded) {
        return encoded.status();
    }
    std::error_code ec;
    if (output_path.has_parent_path()) {
        std::filesystem::create_directories(output_path.parent_path(), ec);
    }
    std::ofstream ofs(output_path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return Status::Error(ErrorCode::IoError, "Failed to open output ICO file for writing");
    }
    ofs.write(reinterpret_cast<const char*>(encoded->data()),
              static_cast<std::streamsize>(encoded->size()));
    if (!ofs) {
        return Status::Error(ErrorCode::IoError, "Failed to write ICO file");
    }
    return Status::Ok();
}

Result<HICON> create_hicon_from_icns(const IcnsIconSet& icon_set, std::uint32_t desired_size) {
    const IcnsImageEntry* entry = icon_set.find_best(desired_size);
    if (entry == nullptr) {
        return Status::Error(ErrorCode::NotFound, "Icon set has no entries");
    }

    std::vector<std::uint8_t> resource_bytes;
    if (entry->is_png) {
        resource_bytes = entry->data;
    } else {
        resource_bytes = build_dib_from_bgra(*entry);
    }

    const int icon_dim = static_cast<int>(desired_size > 256 ? 256 : desired_size);
    HICON icon = ::CreateIconFromResourceEx(
        resource_bytes.data(),
        static_cast<DWORD>(resource_bytes.size()),
        TRUE,
        0x00030000,
        icon_dim,
        icon_dim,
        LR_DEFAULTCOLOR);
    if (icon == nullptr) {
        return Status::Error(ErrorCode::OsError, "CreateIconFromResourceEx failed", ::GetLastError());
    }
    return icon;
}

} // namespace winxnu::shell
