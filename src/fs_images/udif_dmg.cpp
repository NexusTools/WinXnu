#include "fs_images/udif_dmg.h"
#include "fs_images/codecs.h"

#include <algorithm>
#include <array>
#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>

#pragma comment(lib, "bcrypt.lib")

namespace winxnu::fs {

namespace {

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

int b64_val(unsigned char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

bool cng_aes_cbc_decrypt(const uint8_t* key,
                         size_t key_len,
                         const uint8_t iv_in[16],
                         const uint8_t* in,
                         uint8_t* out,
                         size_t len,
                         std::string* out_err) {
    if (len == 0) {
        return true;
    }
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0) {
        if (out_err) *out_err = "BCryptOpenAlgorithmProvider(AES) failed";
        return false;
    }
    if (BCryptSetProperty(alg,
                          BCRYPT_CHAINING_MODE,
                          reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_CBC)),
                          static_cast<ULONG>(sizeof(BCRYPT_CHAIN_MODE_CBC)),
                          0) < 0) {
        BCryptCloseAlgorithmProvider(alg, 0);
        if (out_err) *out_err = "BCryptSetProperty(CBC) failed";
        return false;
    }
    BCRYPT_KEY_HANDLE key_h = nullptr;
    if (BCryptGenerateSymmetricKey(alg, &key_h, nullptr, 0,
                                   const_cast<PUCHAR>(key), static_cast<ULONG>(key_len), 0) < 0) {
        BCryptCloseAlgorithmProvider(alg, 0);
        if (out_err) *out_err = "BCryptGenerateSymmetricKey failed";
        return false;
    }

    uint8_t iv[16];
    std::memcpy(iv, iv_in, 16);
    ULONG done = 0;
    NTSTATUS st = BCryptDecrypt(key_h,
                                const_cast<PUCHAR>(in),
                                static_cast<ULONG>(len),
                                nullptr,
                                iv,
                                16,
                                out,
                                static_cast<ULONG>(len),
                                &done,
                                0);
    BCryptDestroyKey(key_h);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (st < 0) {
        if (out_err) *out_err = "BCryptDecrypt(AES-CBC) failed";
        return false;
    }
    return true;
}

class EncrcdsaDevice final : public BlockDevice {
public:
    EncrcdsaDevice(std::shared_ptr<BlockDevice> src,
                   uint64_t data_offset,
                   uint64_t data_size,
                   uint32_t block_size,
                   std::vector<uint8_t> aes_key,
                   std::array<uint8_t, 20> hmac_key)
        : src_(std::move(src)),
          data_offset_(data_offset),
          data_size_(data_size),
          block_size_(block_size == 0 ? 4096u : block_size),
          aes_key_(std::move(aes_key)),
          hmac_key_(hmac_key) {}

    uint64_t size() const noexcept override { return data_size_; }
    uint32_t block_size() const noexcept override { return block_size_; }

    size_t read(uint64_t offset, void* out, size_t count, std::string* out_err = nullptr) override {
        if (!src_ || count == 0 || offset >= data_size_) {
            return 0;
        }
        const size_t to_read = static_cast<size_t>(std::min<uint64_t>(count, data_size_ - offset));
        uint8_t* dst = static_cast<uint8_t*>(out);
        size_t done = 0;
        std::vector<uint8_t> enc(block_size_);
        std::vector<uint8_t> dec(block_size_);

        while (done < to_read) {
            const uint64_t cur = offset + done;
            const uint64_t chunk_idx = cur / block_size_;
            const size_t chunk_off = static_cast<size_t>(cur % block_size_);
            const uint64_t src_off = data_offset_ + chunk_idx * block_size_;
            const size_t avail = static_cast<size_t>(std::min<uint64_t>(block_size_, data_size_ - chunk_idx * block_size_));

            if (!src_->read_exact(src_off, enc.data(), avail, out_err)) {
                return done;
            }

            // Compute IV = HMAC-SHA1(hmac_key, be32(chunk_idx))[0..15]
            uint8_t idx_be[4] = {
                static_cast<uint8_t>((chunk_idx >> 24) & 0xFFu),
                static_cast<uint8_t>((chunk_idx >> 16) & 0xFFu),
                static_cast<uint8_t>((chunk_idx >> 8) & 0xFFu),
                static_cast<uint8_t>(chunk_idx & 0xFFu),
            };
            uint8_t iv[20] = {};
            BCRYPT_ALG_HANDLE halg = nullptr;
            if (BCryptOpenAlgorithmProvider(&halg, BCRYPT_SHA1_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) >= 0) {
                BCRYPT_HASH_HANDLE hh = nullptr;
                if (BCryptCreateHash(halg, &hh, nullptr, 0,
                                     hmac_key_.data(), static_cast<ULONG>(hmac_key_.size()), 0) >= 0) {
                    BCryptHashData(hh, idx_be, 4, 0);
                    BCryptFinishHash(hh, iv, 20, 0);
                    BCryptDestroyHash(hh);
                }
                BCryptCloseAlgorithmProvider(halg, 0);
            }

            const size_t cbc_len = avail & ~size_t{15};
            if (!cng_aes_cbc_decrypt(aes_key_.data(), aes_key_.size(), iv, enc.data(), dec.data(), cbc_len, out_err)) {
                return done;
            }
            if (cbc_len < avail) {
                std::memcpy(dec.data() + cbc_len, enc.data() + cbc_len, avail - cbc_len);
            }

            const size_t take = std::min(to_read - done, avail - chunk_off);
            std::memcpy(dst + done, dec.data() + chunk_off, take);
            done += take;
        }
        return done;
    }

private:
    std::shared_ptr<BlockDevice> src_;
    uint64_t data_offset_ = 0;
    uint64_t data_size_ = 0;
    uint32_t block_size_ = 4096;
    std::vector<uint8_t> aes_key_;
    std::array<uint8_t, 20> hmac_key_{};
};

} // namespace

bool UdifDmgDevice::base64_decode(const std::string& input, std::vector<uint8_t>& out) {
    out.clear();
    int val = 0;
    int bits = -8;
    for (char ch : input) {
        if (ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n') {
            continue;
        }
        if (ch == '=') {
            break;
        }
        int d = b64_val(static_cast<unsigned char>(ch));
        if (d < 0) {
            return false;
        }
        val = (val << 6) + d;
        bits += 6;
        if (bits >= 0) {
            out.push_back(static_cast<uint8_t>((val >> bits) & 0xFF));
            bits -= 8;
        }
    }
    return true;
}

std::shared_ptr<UdifDmgDevice> UdifDmgDevice::open(std::shared_ptr<BlockDevice> source,
                                                   size_t cache_entries,
                                                   std::string* out_err) {
    if (!source || source->size() < 512) {
        if (out_err) {
            *out_err = "UDIF source smaller than 512-byte koly trailer";
        }
        return nullptr;
    }

    uint8_t koly_raw[512];
    if (!source->read_exact(source->size() - 512, koly_raw, sizeof(koly_raw), out_err)) {
        return nullptr;
    }

    const uint32_t sig = read_be32(koly_raw + 0);
    if (sig != kKolySignature) {
        if (out_err) {
            *out_err = "Invalid UDIF koly signature";
        }
        return nullptr;
    }

    auto dev = std::make_shared<UdifDmgDevice>();
    dev->source_ = std::move(source);
    dev->koly_.signature = sig;
    dev->koly_.version = read_be32(koly_raw + 4);
    dev->koly_.header_size = read_be32(koly_raw + 8);
    dev->koly_.flags = read_be32(koly_raw + 12);
    dev->koly_.running_data_fork_offset = read_be64(koly_raw + 16);
    dev->koly_.data_fork_offset = read_be64(koly_raw + 24);
    dev->koly_.data_fork_length = read_be64(koly_raw + 32);
    dev->koly_.rsrc_fork_offset = read_be64(koly_raw + 40);
    dev->koly_.rsrc_fork_length = read_be64(koly_raw + 48);
    dev->koly_.xml_offset = read_be64(koly_raw + 216);
    dev->koly_.xml_length = read_be64(koly_raw + 224);
    dev->koly_.sector_count = read_be64(koly_raw + 492);

    if (dev->koly_.xml_length == 0 ||
        dev->koly_.xml_offset + dev->koly_.xml_length > dev->source_->size()) {
        if (out_err) {
            *out_err = "UDIF XML plist out of bounds";
        }
        return nullptr;
    }

    std::vector<uint8_t> xml_bytes;
    if (!dev->source_->read_bytes(dev->koly_.xml_offset, static_cast<size_t>(dev->koly_.xml_length), xml_bytes, out_err)) {
        return nullptr;
    }

    std::string xml(reinterpret_cast<const char*>(xml_bytes.data()), xml_bytes.size());
    if (!dev->parse_xml_blkx(xml, out_err)) {
        return nullptr;
    }

    uint64_t max_sector = dev->koly_.sector_count;
    for (const auto& c : dev->chunks_) {
        max_sector = std::max(max_sector, c.sector_number + c.sector_count);
    }
    dev->total_size_ = max_sector * kSectorSize;
    dev->cache_ = std::make_unique<LruBlockCache>(cache_entries, kSectorSize);
    return dev;
}

bool UdifDmgDevice::parse_xml_blkx(const std::string& xml, std::string* out_err) {
    chunks_.clear();

    // Find the <key>blkx</key> section and parse every <data>...</data> mish block inside it.
    size_t blkx_pos = xml.find("<key>blkx</key>");
    size_t search_pos = (blkx_pos == std::string::npos) ? 0 : blkx_pos;
    size_t search_end = xml.size();
    if (blkx_pos != std::string::npos) {
        size_t arr_end = xml.find("</array>", blkx_pos);
        if (arr_end != std::string::npos) {
            search_end = arr_end;
        }
    }

    while (search_pos < search_end) {
        size_t d_start = xml.find("<data>", search_pos);
        if (d_start == std::string::npos || d_start >= search_end) {
            break;
        }
        d_start += 6;
        size_t d_end = xml.find("</data>", d_start);
        if (d_end == std::string::npos || d_end > search_end) {
            break;
        }
        search_pos = d_end + 7;

        std::vector<uint8_t> mish;
        if (!base64_decode(xml.substr(d_start, d_end - d_start), mish)) {
            continue;
        }
        if (mish.size() < 204 || read_be32(mish.data()) != kMishSignature) {
            continue;
        }

        const uint64_t sector_base = read_be64(mish.data() + 8);
        const uint64_t data_offset_base = read_be64(mish.data() + 24);
        const uint32_t run_count = read_be32(mish.data() + 200);

        size_t run_off = 204;
        for (uint32_t i = 0; i < run_count && run_off + 40 <= mish.size(); ++i, run_off += 40) {
            UdifChunkRun r{};
            r.type = read_be32(mish.data() + run_off + 0);
            r.reserved = read_be32(mish.data() + run_off + 4);
            r.sector_number = sector_base + read_be64(mish.data() + run_off + 8);
            r.sector_count = read_be64(mish.data() + run_off + 16);
            r.compressed_offset = koly_.data_fork_offset + data_offset_base + read_be64(mish.data() + run_off + 24);
            r.compressed_length = read_be64(mish.data() + run_off + 32);

            if (r.type == static_cast<uint32_t>(UdifChunkType::Terminator)) {
                break;
            }
            if (r.type == static_cast<uint32_t>(UdifChunkType::Comment)) {
                continue;
            }
            if (r.sector_count > 0) {
                chunks_.push_back(r);
            }
        }
    }

    if (chunks_.empty()) {
        if (out_err) {
            *out_err = "No valid UDIF blkx mish chunk runs found";
        }
        return false;
    }

    std::sort(chunks_.begin(), chunks_.end(), [](const UdifChunkRun& a, const UdifChunkRun& b) {
        return a.sector_number < b.sector_number;
    });
    return true;
}

bool UdifDmgDevice::decode_chunk(size_t chunk_index, std::vector<uint8_t>& out, std::string* out_err) {
    if (cache_ && cache_->get(chunk_index, out)) {
        return true;
    }

    const UdifChunkRun& run = chunks_[chunk_index];
    const size_t expected = static_cast<size_t>(run.sector_count * kSectorSize);

    if (run.type == static_cast<uint32_t>(UdifChunkType::ZeroFill) ||
        run.type == static_cast<uint32_t>(UdifChunkType::Ignore)) {
        out.assign(expected, 0);
    } else if (run.type == static_cast<uint32_t>(UdifChunkType::Raw)) {
        out.resize(expected);
        const size_t to_read = static_cast<size_t>(std::min<uint64_t>(expected, run.compressed_length));
        if (!source_->read_exact(run.compressed_offset, out.data(), to_read, out_err)) {
            return false;
        }
        if (to_read < expected) {
            std::memset(out.data() + to_read, 0, expected - to_read);
        }
    } else {
        std::vector<uint8_t> comp;
        if (!source_->read_bytes(run.compressed_offset, static_cast<size_t>(run.compressed_length), comp, out_err)) {
            return false;
        }

        bool ok = false;
        switch (static_cast<UdifChunkType>(run.type)) {
            case UdifChunkType::Adc:
                ok = decompress_adc(comp.data(), comp.size(), out, expected, out_err);
                break;
            case UdifChunkType::Zlib:
                ok = decompress_zlib(comp.data(), comp.size(), out, expected, out_err);
                break;
            case UdifChunkType::Bzip2:
                ok = decompress_bzip2(comp.data(), comp.size(), out, expected, out_err);
                break;
            case UdifChunkType::Lzfse:
                ok = decompress_lzfse(comp.data(), comp.size(), out, expected, out_err);
                break;
            case UdifChunkType::Lzma:
                ok = decompress_xz_or_lzma(comp.data(), comp.size(), out, expected, out_err);
                break;
            default:
                if (out_err) {
                    *out_err = "Unsupported UDIF chunk type: " + std::to_string(run.type);
                }
                return false;
        }
        if (!ok) {
            return false;
        }
        if (out.size() < expected) {
            out.resize(expected, 0);
        }
    }

    if (cache_) {
        cache_->put(chunk_index, out);
    }
    return true;
}

size_t UdifDmgDevice::read(uint64_t offset, void* out, size_t count, std::string* out_err) {
    if (!source_ || count == 0 || offset >= total_size_) {
        return 0;
    }

    const size_t to_read = static_cast<size_t>(std::min<uint64_t>(count, total_size_ - offset));
    uint8_t* dst = static_cast<uint8_t*>(out);
    size_t done = 0;
    std::vector<uint8_t> chunk_buf;

    while (done < to_read) {
        const uint64_t cur_off = offset + done;
        const uint64_t cur_sec = cur_off / kSectorSize;

        // Binary search for chunk containing cur_sec.
        auto it = std::upper_bound(chunks_.begin(), chunks_.end(), cur_sec,
                                   [](uint64_t sec, const UdifChunkRun& r) {
                                       return sec < r.sector_number;
                                   });
        if (it == chunks_.begin()) {
            // Before first chunk: zero fill.
            const uint64_t gap_end = it->sector_number * kSectorSize;
            const size_t take = static_cast<size_t>(std::min<uint64_t>(to_read - done, gap_end - cur_off));
            std::memset(dst + done, 0, take);
            done += take;
            continue;
        }

        --it;
        const uint64_t chunk_start = it->sector_number * kSectorSize;
        const uint64_t chunk_end = (it->sector_number + it->sector_count) * kSectorSize;
        if (cur_off >= chunk_end) {
            // Gap between chunks: zero fill.
            auto next = it + 1;
            const uint64_t gap_end = (next != chunks_.end()) ? (next->sector_number * kSectorSize) : total_size_;
            const size_t take = static_cast<size_t>(std::min<uint64_t>(to_read - done, gap_end - cur_off));
            std::memset(dst + done, 0, take);
            done += take;
            continue;
        }

        const size_t chunk_idx = static_cast<size_t>(std::distance(chunks_.begin(), it));
        if (!decode_chunk(chunk_idx, chunk_buf, out_err)) {
            return done;
        }

        const size_t in_chunk = static_cast<size_t>(cur_off - chunk_start);
        const size_t take = std::min(to_read - done, static_cast<size_t>(chunk_end - cur_off));
        std::memcpy(dst + done, chunk_buf.data() + in_chunk, take);
        done += take;
    }

    return done;
}

std::shared_ptr<BlockDevice> UdifDmgDevice::decrypt_encrcdsa(std::shared_ptr<BlockDevice> source,
                                                             const std::string& passphrase,
                                                             std::string* out_err) {
    if (!source || source->size() < 512) {
        if (out_err) *out_err = "encrcdsa source too small";
        return nullptr;
    }

    uint8_t sig[8];
    if (!source->read_exact(0, sig, sizeof(sig), out_err)) {
        return nullptr;
    }
    if (std::memcmp(sig, "encrcdsa", 8) != 0) {
        if (out_err) *out_err = "Invalid encrcdsa signature";
        return nullptr;
    }

    uint8_t hdr[256];
    if (!source->read_exact(0, hdr, sizeof(hdr), out_err)) {
        return nullptr;
    }

    const uint32_t version = read_be32(hdr + 8);
    if (version != 1 && version != 2) {
        if (out_err) *out_err = "Unsupported encrcdsa version: " + std::to_string(version);
        return nullptr;
    }

    const uint32_t kdf_iterations = read_be32(hdr + 28);
    const uint32_t kdf_salt_len = std::min<uint32_t>(read_be32(hdr + 32), 20u);
    const uint8_t* kdf_salt = hdr + 36;
    const uint32_t block_size = read_be32(hdr + 208);
    const uint64_t data_size = read_be64(hdr + 216);
    const uint64_t data_offset = read_be64(hdr + 224);

    // Derive key via PBKDF2-HMAC-SHA1 using Windows CNG.
    std::vector<uint8_t> derived(32, 0);
    BCRYPT_ALG_HANDLE halg = nullptr;
    if (BCryptOpenAlgorithmProvider(&halg, BCRYPT_SHA1_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0) {
        if (out_err) *out_err = "BCryptOpenAlgorithmProvider(HMAC-SHA1) failed";
        return nullptr;
    }

    NTSTATUS st = BCryptDeriveKeyPBKDF2(
        halg,
        reinterpret_cast<PUCHAR>(const_cast<char*>(passphrase.data())),
        static_cast<ULONG>(passphrase.size()),
        const_cast<PUCHAR>(kdf_salt),
        kdf_salt_len,
        kdf_iterations > 0 ? kdf_iterations : 1000u,
        derived.data(),
        static_cast<ULONG>(derived.size()),
        0);
    BCryptCloseAlgorithmProvider(halg, 0);
    if (st < 0) {
        if (out_err) *out_err = "BCryptDeriveKeyPBKDF2 failed";
        return nullptr;
    }

    const size_t key_len = (version == 2) ? 32u : 16u;
    std::vector<uint8_t> aes_key(derived.begin(), derived.begin() + static_cast<ptrdiff_t>(key_len));
    std::array<uint8_t, 20> hmac_key{};
    std::memcpy(hmac_key.data(), derived.data(), std::min<size_t>(20, derived.size()));

    return std::make_shared<EncrcdsaDevice>(
        std::move(source), data_offset, data_size, block_size, std::move(aes_key), hmac_key);
}

// ---------------------------------------------------------------------------
// SparseImageDevice
// ---------------------------------------------------------------------------

std::shared_ptr<SparseImageDevice> SparseImageDevice::open(std::shared_ptr<BlockDevice> source,
                                                           std::string* out_err) {
    if (!source || source->size() < 4096) {
        if (out_err) *out_err = "sparseimage source too small";
        return nullptr;
    }

    uint8_t hdr[64];
    if (!source->read_exact(0, hdr, sizeof(hdr), out_err)) {
        return nullptr;
    }

    if (read_be32(hdr) != kSprsMagic) {
        if (out_err) *out_err = "Invalid sparseimage magic";
        return nullptr;
    }

    auto dev = std::make_shared<SparseImageDevice>();
    dev->source_ = std::move(source);
    dev->band_sectors_ = read_be32(hdr + 12);
    if (dev->band_sectors_ == 0) {
        dev->band_sectors_ = 2048u;
    }
    const uint32_t total_sectors = read_be32(hdr + 16);
    dev->virtual_size_ = static_cast<uint64_t>(total_sectors) * kSectorSize;

    const size_t num_bands = (total_sectors + dev->band_sectors_ - 1u) / dev->band_sectors_;
    dev->band_map_.assign(num_bands, 0xFFFFFFFFu);

    for (size_t i = 0; i < num_bands && 64u + i * 4u + 4u <= 4096u; ++i) {
        uint8_t entry[4];
        if (dev->source_->read_exact(64u + i * 4u, entry, 4, out_err)) {
            dev->band_map_[i] = read_be32(entry);
        }
    }

    return dev;
}

size_t SparseImageDevice::read(uint64_t offset, void* out, size_t count, std::string* out_err) {
    if (!source_ || count == 0 || offset >= virtual_size_) {
        return 0;
    }
    const uint64_t band_bytes = static_cast<uint64_t>(band_sectors_) * kSectorSize;
    const size_t to_read = static_cast<size_t>(std::min<uint64_t>(count, virtual_size_ - offset));
    uint8_t* dst = static_cast<uint8_t*>(out);
    size_t done = 0;

    while (done < to_read) {
        const uint64_t cur = offset + done;
        const size_t band_idx = static_cast<size_t>(cur / band_bytes);
        const uint64_t band_off = cur % band_bytes;
        const size_t take = static_cast<size_t>(std::min<uint64_t>(to_read - done, band_bytes - band_off));

        if (band_idx >= band_map_.size() || band_map_[band_idx] == 0xFFFFFFFFu || band_map_[band_idx] == 0u) {
            std::memset(dst + done, 0, take);
        } else {
            const uint64_t phys_band = static_cast<uint64_t>(band_map_[band_idx] - 1u);
            const uint64_t phys_off = 4096u + phys_band * band_bytes + band_off;
            if (!source_->read_exact(phys_off, dst + done, take, out_err)) {
                return done;
            }
        }
        done += take;
    }
    return done;
}

} // namespace winxnu::fs
