#pragma once

#include "fs_images/block_device.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace winxnu::fs {

// UDIF (.dmg) chunk entry types inside blkx "mish" resource blocks.
enum class UdifChunkType : uint32_t {
    ZeroFill = 0x00000000u,
    Raw = 0x00000001u,
    Ignore = 0x00000002u,
    Comment = 0x7FFFFFFEu,
    Adc = 0x80000004u,
    Zlib = 0x80000005u,
    Bzip2 = 0x80000006u,
    Lzfse = 0x80000007u,
    Lzma = 0x80000008u,
    Terminator = 0xFFFFFFFFu,
};

struct UdifChunkRun {
    uint32_t type = 0;
    uint32_t reserved = 0;
    uint64_t sector_number = 0;     // logical start sector (512-byte)
    uint64_t sector_count = 0;      // logical sector count
    uint64_t compressed_offset = 0; // byte offset relative to data_fork_offset + mish.data_start
    uint64_t compressed_length = 0; // byte length in backing device
};

struct UdifKolyHeader {
    uint32_t signature = 0; // 'koly' = 0x6B6F6C79
    uint32_t version = 0;
    uint32_t header_size = 0;
    uint32_t flags = 0;
    uint64_t running_data_fork_offset = 0;
    uint64_t data_fork_offset = 0;
    uint64_t data_fork_length = 0;
    uint64_t rsrc_fork_offset = 0;
    uint64_t rsrc_fork_length = 0;
    uint64_t xml_offset = 0;
    uint64_t xml_length = 0;
    uint64_t sector_count = 0;
};

// Random-access UDIF DMG BlockDevice backed by LruBlockCache.
class UdifDmgDevice final : public BlockDevice {
public:
    static constexpr uint32_t kKolySignature = 0x6B6F6C79u; // "koly"
    static constexpr uint32_t kMishSignature = 0x6D697368u; // "mish"
    static constexpr uint32_t kSectorSize = 512u;

    static std::shared_ptr<UdifDmgDevice> open(std::shared_ptr<BlockDevice> source,
                                               size_t cache_entries = 64,
                                               std::string* out_err = nullptr);

    // Open an encrypted DMG ("encrcdsa" v1/v2) using a passphrase via Windows CNG.
    static std::shared_ptr<BlockDevice> decrypt_encrcdsa(std::shared_ptr<BlockDevice> source,
                                                         const std::string& passphrase,
                                                         std::string* out_err = nullptr);

    uint64_t size() const noexcept override { return total_size_; }
    uint32_t block_size() const noexcept override { return kSectorSize; }
    size_t read(uint64_t offset, void* out, size_t count, std::string* out_err = nullptr) override;

    const UdifKolyHeader& koly() const noexcept { return koly_; }
    const std::vector<UdifChunkRun>& chunks() const noexcept { return chunks_; }

    // Helper: decode base64 string into bytes.
    static bool base64_decode(const std::string& input, std::vector<uint8_t>& out);

private:
    bool parse_xml_blkx(const std::string& xml, std::string* out_err);
    bool decode_chunk(size_t chunk_index, std::vector<uint8_t>& out, std::string* out_err);

    std::shared_ptr<BlockDevice> source_;
    UdifKolyHeader koly_{};
    std::vector<UdifChunkRun> chunks_;
    uint64_t total_size_ = 0;
    std::unique_ptr<LruBlockCache> cache_;
};

// Sparse image (.sparseimage, 'sprs' magic) random-access BlockDevice.
class SparseImageDevice final : public BlockDevice {
public:
    static constexpr uint32_t kSprsMagic = 0x73707273u; // "sprs"

    static std::shared_ptr<SparseImageDevice> open(std::shared_ptr<BlockDevice> source,
                                                   std::string* out_err = nullptr);

    uint64_t size() const noexcept override { return virtual_size_; }
    uint32_t block_size() const noexcept override { return kSectorSize; }
    size_t read(uint64_t offset, void* out, size_t count, std::string* out_err = nullptr) override;

private:
    static constexpr uint32_t kSectorSize = 512u;
    std::shared_ptr<BlockDevice> source_;
    uint64_t virtual_size_ = 0;
    uint32_t band_sectors_ = 2048u;
    std::vector<uint32_t> band_map_; // 0xFFFFFFFF = unallocated (zero)
};

} // namespace winxnu::fs
