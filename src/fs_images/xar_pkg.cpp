#include "fs_images/xar_pkg.h"
#include "fs_images/codecs.h"

#include <algorithm>
#include <cstdlib>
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

uint64_t read_be64(const uint8_t* p) {
    return (static_cast<uint64_t>(read_be32(p)) << 32) |
           static_cast<uint64_t>(read_be32(p + 4));
}

std::string trim(const std::string& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) {
        ++a;
    }
    size_t b = s.size();
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) {
        --b;
    }
    return s.substr(a, b - a);
}

std::string extract_attr(const std::string& tag, const std::string& attr_name) {
    const std::string needle = attr_name + "=\"";
    size_t pos = tag.find(needle);
    if (pos == std::string::npos) {
        return {};
    }
    pos += needle.size();
    size_t end = tag.find('"', pos);
    if (end == std::string::npos) {
        return {};
    }
    return tag.substr(pos, end - pos);
}

uint64_t parse_u64(const std::string& s) {
    if (s.empty()) {
        return 0;
    }
    return static_cast<uint64_t>(std::strtoull(s.c_str(), nullptr, 10));
}

} // namespace

std::shared_ptr<XarArchive> XarArchive::open(std::shared_ptr<BlockDevice> source, std::string* out_err) {
    if (!source || source->size() < 28) {
        if (out_err) {
            *out_err = "XAR source too small";
        }
        return nullptr;
    }

    uint8_t hdr[28];
    if (!source->read_exact(0, hdr, sizeof(hdr), out_err)) {
        return nullptr;
    }

    const uint32_t magic = read_be32(hdr + 0);
    if (magic != kMagic) {
        if (out_err) {
            *out_err = "Invalid XAR magic";
        }
        return nullptr;
    }

    const uint16_t header_size = read_be16(hdr + 4);
    const uint64_t toc_len_compressed = read_be64(hdr + 8);
    const uint64_t toc_len_uncompressed = read_be64(hdr + 16);

    if (header_size < 28 || header_size + toc_len_compressed > source->size()) {
        if (out_err) {
            *out_err = "XAR header/TOC out of bounds";
        }
        return nullptr;
    }

    std::vector<uint8_t> toc_comp;
    if (!source->read_bytes(header_size, static_cast<size_t>(toc_len_compressed), toc_comp, out_err)) {
        return nullptr;
    }

    std::vector<uint8_t> toc_raw;
    if (!decompress_zlib(toc_comp.data(), toc_comp.size(), toc_raw, static_cast<size_t>(toc_len_uncompressed), out_err)) {
        return nullptr;
    }

    auto archive = std::make_shared<XarArchive>();
    archive->source_ = std::move(source);
    archive->heap_offset_ = static_cast<uint64_t>(header_size) + toc_len_compressed;
    archive->toc_xml_.assign(reinterpret_cast<const char*>(toc_raw.data()), toc_raw.size());

    if (!archive->parse_toc(out_err)) {
        return nullptr;
    }

    return archive;
}

bool XarArchive::parse_toc(std::string* /*out_err*/) {
    entries_.clear();

    // Lightweight stack-based XML scanner for <file> entries inside <toc>.
    struct Frame {
        XarEntry entry;
        bool in_data = false;
    };
    std::vector<Frame> stack;

    const std::string& xml = toc_xml_;
    size_t pos = 0;
    while (pos < xml.size()) {
        size_t lt = xml.find('<', pos);
        if (lt == std::string::npos) {
            break;
        }
        size_t gt = xml.find('>', lt + 1);
        if (gt == std::string::npos) {
            break;
        }

        const std::string tag_content = xml.substr(lt + 1, gt - lt - 1);
        const bool is_close = !tag_content.empty() && tag_content[0] == '/';
        const bool is_self_close = !tag_content.empty() && tag_content.back() == '/';

        std::string name_part = is_close ? tag_content.substr(1) : tag_content;
        size_t sp = name_part.find_first_of(" \t\r\n/");
        const std::string tag_name = (sp == std::string::npos) ? name_part : name_part.substr(0, sp);

        pos = gt + 1;

        if (tag_name.empty() || tag_name[0] == '?' || tag_name[0] == '!') {
            continue;
        }

        if (!is_close && tag_name == "file") {
            Frame f{};
            stack.push_back(std::move(f));
            if (is_self_close) {
                stack.pop_back();
            }
            continue;
        }

        if (is_close && tag_name == "file") {
            if (!stack.empty()) {
                XarEntry e = std::move(stack.back().entry);
                stack.pop_back();
                if (!e.name.empty()) {
                    std::string full_path;
                    for (const auto& ancestor : stack) {
                        if (!ancestor.entry.name.empty()) {
                            if (!full_path.empty()) {
                                full_path += '/';
                            }
                            full_path += ancestor.entry.name;
                        }
                    }
                    if (!full_path.empty()) {
                        full_path += '/';
                    }
                    full_path += e.name;
                    e.path = std::move(full_path);
                    entries_.push_back(std::move(e));
                }
            }
            continue;
        }

        if (stack.empty()) {
            continue;
        }

        Frame& cur = stack.back();

        if (!is_close && tag_name == "data") {
            cur.in_data = true;
            continue;
        }
        if (is_close && tag_name == "data") {
            cur.in_data = false;
            continue;
        }

        if (!is_close && tag_name == "encoding") {
            std::string style = extract_attr(tag_content, "style");
            if (!style.empty()) {
                cur.entry.encoding_style = std::move(style);
            }
            continue;
        }

        if (!is_close && !is_self_close) {
            const std::string close_tag = "</" + tag_name + ">";
            size_t close_pos = xml.find(close_tag, pos);
            if (close_pos == std::string::npos) {
                continue;
            }
            std::string val = trim(xml.substr(pos, close_pos - pos));

            if (!cur.in_data) {
                if (tag_name == "name") {
                    cur.entry.name = std::move(val);
                    pos = close_pos + close_tag.size();
                } else if (tag_name == "type") {
                    cur.entry.is_directory = (val == "directory");
                    pos = close_pos + close_tag.size();
                }
            } else {
                if (tag_name == "offset") {
                    cur.entry.data_offset = parse_u64(val);
                    pos = close_pos + close_tag.size();
                } else if (tag_name == "length") {
                    cur.entry.encoded_size = parse_u64(val);
                    pos = close_pos + close_tag.size();
                } else if (tag_name == "size") {
                    cur.entry.decoded_size = parse_u64(val);
                    pos = close_pos + close_tag.size();
                }
            }
        }
    }

    return true;
}

const XarEntry* XarArchive::find_entry(const std::string& path) const {
    for (const auto& e : entries_) {
        if (e.path == path || e.name == path) {
            return &e;
        }
    }
    return nullptr;
}

std::shared_ptr<BlockDevice> XarArchive::entry_raw_device(const XarEntry& entry) const {
    if (!source_) {
        return nullptr;
    }
    return std::make_shared<SliceBlockDevice>(source_, heap_offset_ + entry.data_offset, entry.encoded_size);
}

bool XarArchive::read_entry(const XarEntry& entry,
                            std::vector<uint8_t>& out,
                            std::string* out_err) const {
    out.clear();
    if (!source_) {
        if (out_err) {
            *out_err = "XAR archive has no source";
        }
        return false;
    }
    if (entry.is_directory || entry.encoded_size == 0) {
        return true;
    }

    std::vector<uint8_t> raw;
    if (!source_->read_bytes(heap_offset_ + entry.data_offset, static_cast<size_t>(entry.encoded_size), raw, out_err)) {
        return false;
    }

    if (entry.encoding_style == "application/x-gzip" || entry.encoding_style == "application/zlib") {
        return decompress_zlib(raw.data(), raw.size(), out, static_cast<size_t>(entry.decoded_size), out_err);
    }
    if (entry.encoding_style == "application/x-bzip2") {
        return decompress_bzip2(raw.data(), raw.size(), out, static_cast<size_t>(entry.decoded_size), out_err);
    }
    if (entry.encoding_style == "application/x-xz" || entry.encoding_style == "application/x-lzma") {
        return decompress_xz_or_lzma(raw.data(), raw.size(), out, static_cast<size_t>(entry.decoded_size), out_err);
    }

    out = std::move(raw);
    return true;
}

bool XarArchive::stream_entry_raw(const XarEntry& entry,
                                  size_t chunk_size,
                                  const std::function<bool(const uint8_t* data, size_t len)>& callback,
                                  std::string* out_err) const {
    if (!source_) {
        if (out_err) {
            *out_err = "XAR archive has no source";
        }
        return false;
    }
    if (chunk_size == 0) {
        chunk_size = 65536u;
    }

    std::vector<uint8_t> buf(chunk_size);
    uint64_t remaining = entry.encoded_size;
    uint64_t off = heap_offset_ + entry.data_offset;

    while (remaining > 0) {
        const size_t take = static_cast<size_t>(std::min<uint64_t>(remaining, buf.size()));
        if (!source_->read_exact(off, buf.data(), take, out_err)) {
            return false;
        }
        if (!callback(buf.data(), take)) {
            return false;
        }
        off += take;
        remaining -= take;
    }
    return true;
}

} // namespace winxnu::fs
