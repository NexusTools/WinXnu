#pragma once

#include "fs_images/block_device.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace winxnu::fs {

// Streaming decoder for Apple pbzx chunked XZ/raw streams.
// Invokes `on_chunk` for each decoded block in order.
bool stream_pbzx(const std::shared_ptr<BlockDevice>& source,
                 const std::function<bool(const uint8_t* data, size_t len)>& on_chunk,
                 std::string* out_err = nullptr);

// Convenience helper: decode an entire pbzx stream into memory.
bool decompress_pbzx(const std::shared_ptr<BlockDevice>& source,
                     std::vector<uint8_t>& out,
                     std::string* out_err = nullptr);

struct CpioEntry {
    std::string path;
    uint32_t mode = 0;
    uint32_t uid = 0;
    uint32_t gid = 0;
    uint64_t size = 0;
    uint64_t mtime = 0;
    std::vector<uint8_t> data;
};

// Parse a cpio archive (supports odc "070707", newc "070701"/"070702", and binary 0x71C7 LE/BE).
// Invokes `on_entry` for each entry until "TRAILER!!!" is reached.
bool parse_cpio_stream(const uint8_t* data,
                       size_t len,
                       const std::function<bool(const CpioEntry& entry)>& on_entry,
                       std::string* out_err = nullptr);

inline bool parse_cpio_stream(const std::vector<uint8_t>& buf,
                              const std::function<bool(const CpioEntry& entry)>& on_entry,
                              std::string* out_err = nullptr) {
    return parse_cpio_stream(buf.data(), buf.size(), on_entry, out_err);
}

} // namespace winxnu::fs
