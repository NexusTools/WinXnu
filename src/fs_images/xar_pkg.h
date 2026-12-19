#pragma once

#include "fs_images/block_device.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace winxnu::fs {

struct XarEntry {
    std::string path; // e.g. "Payload" or "com.apple.pkg.Core/Payload"
    std::string name;
    bool is_directory = false;
    uint64_t data_offset = 0;      // offset relative to heap start
    uint64_t encoded_size = 0;     // length in heap
    uint64_t decoded_size = 0;     // uncompressed size
    std::string encoding_style;    // e.g. "application/octet-stream", "application/x-gzip", "application/x-bzip2"
};

// Apple .pkg XAR archive reader (xar! magic, zlib-compressed XML TOC parser, streaming entry reader).
class XarArchive {
public:
    static constexpr uint32_t kMagic = 0x78617221u; // "xar!" big-endian

    static std::shared_ptr<XarArchive> open(std::shared_ptr<BlockDevice> source,
                                            std::string* out_err = nullptr);

    const std::string& toc_xml() const noexcept { return toc_xml_; }
    const std::vector<XarEntry>& entries() const noexcept { return entries_; }

    const XarEntry* find_entry(const std::string& path) const;

    // Read an entire entry (decompressing if zlib/bzip2 encoded).
    bool read_entry(const XarEntry& entry,
                    std::vector<uint8_t>& out,
                    std::string* out_err = nullptr) const;

    // Stream raw (encoded) bytes of an entry in chunks.
    bool stream_entry_raw(const XarEntry& entry,
                          size_t chunk_size,
                          const std::function<bool(const uint8_t* data, size_t len)>& callback,
                          std::string* out_err = nullptr) const;

    // Return a BlockDevice view over the raw encoded bytes of an entry in the heap.
    std::shared_ptr<BlockDevice> entry_raw_device(const XarEntry& entry) const;

private:
    bool parse_toc(std::string* out_err);

    std::shared_ptr<BlockDevice> source_;
    uint64_t heap_offset_ = 0;
    std::string toc_xml_;
    std::vector<XarEntry> entries_;
};

} // namespace winxnu::fs
