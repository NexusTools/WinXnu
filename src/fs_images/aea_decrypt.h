#pragma once

#include "fs_images/block_device.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace winxnu::fs {

// Apple Encrypted Archive (AEA1) reader using Windows CNG (bcrypt.h).
// Supports symmetric profiles 0 (HKDF-SHA256), 1 (scrypt/symmetric key), and 3 (symmetric key).
class AeaArchive final : public BlockDevice {
public:
    static constexpr uint32_t kMagic = 0x31414541u; // "AEA1" little-endian

    struct Header {
        uint32_t magic = 0;
        uint32_t profile_and_scrypt = 0; // bits 0..23 = profile
        uint32_t auth_data_len = 0;
        uint32_t profile() const noexcept { return profile_and_scrypt & 0x00FFFFFFu; }
    };

    AeaArchive() = default;

    // Open an AEA1 archive from `source` using a 32-byte symmetric key.
    static std::shared_ptr<AeaArchive> open_with_key(
        std::shared_ptr<BlockDevice> source,
        const std::array<uint8_t, 32>& symmetric_key,
        std::string* out_err = nullptr);

    // Open an AEA1 archive from `source` using raw key bytes (must be 32 bytes for profiles 0/1/3).
    static std::shared_ptr<AeaArchive> open_with_key_bytes(
        std::shared_ptr<BlockDevice> source,
        const std::vector<uint8_t>& key,
        std::string* out_err = nullptr);

    uint64_t size() const noexcept override { return plaintext_size_; }
    uint32_t block_size() const noexcept override { return segment_size_ > 0 ? segment_size_ : 4096u; }
    size_t read(uint64_t offset, void* out, size_t count, std::string* out_err = nullptr) override;

    const Header& header() const noexcept { return header_; }
    const std::vector<uint8_t>& auth_data() const noexcept { return auth_data_; }

    // Cryptographic helpers implemented via Windows CNG (exposed for unit testing).
    static bool sha256(const uint8_t* data, size_t len, std::array<uint8_t, 32>& out, std::string* out_err = nullptr);
    static bool hmac_sha256(const uint8_t* key,
                            size_t key_len,
                            const uint8_t* data,
                            size_t data_len,
                            std::array<uint8_t, 32>& out,
                            std::string* out_err = nullptr);
    static bool hkdf_sha256(const uint8_t* ikm,
                            size_t ikm_len,
                            const uint8_t* salt,
                            size_t salt_len,
                            const uint8_t* info,
                            size_t info_len,
                            uint8_t* okm,
                            size_t okm_len,
                            std::string* out_err = nullptr);
    static bool aes256_ctr(const std::array<uint8_t, 32>& key,
                           const std::array<uint8_t, 16>& iv,
                           const uint8_t* in,
                           uint8_t* out,
                           size_t len,
                           std::string* out_err = nullptr);

private:
    bool read_segment(uint64_t seg_index, std::vector<uint8_t>& out, std::string* out_err);

    std::shared_ptr<BlockDevice> source_;
    Header header_{};
    std::vector<uint8_t> auth_data_;
    std::array<uint8_t, 32> main_key_{};
    std::array<uint8_t, 32> root_salt_{};
    uint64_t data_offset_ = 0;
    uint64_t plaintext_size_ = 0;
    uint32_t segment_size_ = 0;
    uint32_t segments_per_cluster_ = 0;
    uint8_t compression_algo_ = 0;
    std::unique_ptr<LruBlockCache> cache_;
};

} // namespace winxnu::fs
