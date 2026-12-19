#include "fs_images/aea_decrypt.h"
#include "fs_images/codecs.h"

#include <algorithm>
#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>

#pragma comment(lib, "bcrypt.lib")

namespace winxnu::fs {

namespace {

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

void write_le32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v & 0xFFu);
    p[1] = static_cast<uint8_t>((v >> 8) & 0xFFu);
    p[2] = static_cast<uint8_t>((v >> 16) & 0xFFu);
    p[3] = static_cast<uint8_t>((v >> 24) & 0xFFu);
}

void write_be64(uint8_t* p, uint64_t v) {
    for (int i = 7; i >= 0; --i) {
        p[i] = static_cast<uint8_t>(v & 0xFFu);
        v >>= 8;
    }
}

bool cng_ok(NTSTATUS status, const char* what, std::string* out_err) {
    if (status >= 0) {
        return true;
    }
    if (out_err) {
        *out_err = std::string(what) + " failed (NTSTATUS=" + std::to_string(static_cast<uint32_t>(status)) + ")";
    }
    return false;
}

bool aes256_ecb_encrypt_block(BCRYPT_KEY_HANDLE key, const uint8_t in[16], uint8_t out[16], std::string* out_err) {
    ULONG done = 0;
    NTSTATUS st = BCryptEncrypt(key,
                                const_cast<PUCHAR>(in),
                                16,
                                nullptr,
                                nullptr,
                                0,
                                out,
                                16,
                                &done,
                                0);
    return cng_ok(st, "BCryptEncrypt(ECB)", out_err) && done == 16;
}

void increment_be_counter(uint8_t counter[16]) {
    for (int i = 15; i >= 0; --i) {
        if (++counter[i] != 0) {
            break;
        }
    }
}

} // namespace

bool AeaArchive::sha256(const uint8_t* data, size_t len, std::array<uint8_t, 32>& out, std::string* out_err) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!cng_ok(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0),
                "BCryptOpenAlgorithmProvider(SHA256)", out_err)) {
        return false;
    }

    BCRYPT_HASH_HANDLE hash = nullptr;
    NTSTATUS st = BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0);
    if (!cng_ok(st, "BCryptCreateHash(SHA256)", out_err)) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return false;
    }

    bool ok = true;
    if (len > 0) {
        ok = cng_ok(BCryptHashData(hash, const_cast<PUCHAR>(data), static_cast<ULONG>(len), 0),
                    "BCryptHashData", out_err);
    }
    if (ok) {
        ok = cng_ok(BCryptFinishHash(hash, out.data(), static_cast<ULONG>(out.size()), 0),
                    "BCryptFinishHash", out_err);
    }

    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool AeaArchive::hmac_sha256(const uint8_t* key,
                             size_t key_len,
                             const uint8_t* data,
                             size_t data_len,
                             std::array<uint8_t, 32>& out,
                             std::string* out_err) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!cng_ok(BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG),
                "BCryptOpenAlgorithmProvider(HMAC-SHA256)", out_err)) {
        return false;
    }

    BCRYPT_HASH_HANDLE hash = nullptr;
    NTSTATUS st = BCryptCreateHash(
        alg,
        &hash,
        nullptr,
        0,
        const_cast<PUCHAR>(key),
        static_cast<ULONG>(key_len),
        0);
    if (!cng_ok(st, "BCryptCreateHash(HMAC-SHA256)", out_err)) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return false;
    }

    bool ok = true;
    if (data_len > 0) {
        ok = cng_ok(BCryptHashData(hash, const_cast<PUCHAR>(data), static_cast<ULONG>(data_len), 0),
                    "BCryptHashData(HMAC)", out_err);
    }
    if (ok) {
        ok = cng_ok(BCryptFinishHash(hash, out.data(), static_cast<ULONG>(out.size()), 0),
                    "BCryptFinishHash(HMAC)", out_err);
    }

    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool AeaArchive::hkdf_sha256(const uint8_t* ikm,
                             size_t ikm_len,
                             const uint8_t* salt,
                             size_t salt_len,
                             const uint8_t* info,
                             size_t info_len,
                             uint8_t* okm,
                             size_t okm_len,
                             std::string* out_err) {
    std::array<uint8_t, 32> zero_salt{};
    const uint8_t* eff_salt = (salt && salt_len > 0) ? salt : zero_salt.data();
    const size_t eff_salt_len = (salt && salt_len > 0) ? salt_len : zero_salt.size();

    std::array<uint8_t, 32> prk{};
    if (!hmac_sha256(eff_salt, eff_salt_len, ikm, ikm_len, prk, out_err)) {
        return false;
    }

    std::array<uint8_t, 32> prev{};
    size_t prev_len = 0;
    size_t written = 0;
    uint8_t counter = 1;

    std::vector<uint8_t> buf;
    buf.reserve(32 + info_len + 1);

    while (written < okm_len) {
        buf.clear();
        if (prev_len > 0) {
            buf.insert(buf.end(), prev.data(), prev.data() + prev_len);
        }
        if (info && info_len > 0) {
            buf.insert(buf.end(), info, info + info_len);
        }
        buf.push_back(counter++);

        if (!hmac_sha256(prk.data(), prk.size(), buf.data(), buf.size(), prev, out_err)) {
            return false;
        }
        prev_len = prev.size();

        const size_t take = std::min(prev.size(), okm_len - written);
        std::memcpy(okm + written, prev.data(), take);
        written += take;
    }

    return true;
}

bool AeaArchive::aes256_ctr(const std::array<uint8_t, 32>& key,
                            const std::array<uint8_t, 16>& iv,
                            const uint8_t* in,
                            uint8_t* out,
                            size_t len,
                            std::string* out_err) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    if (!cng_ok(BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0),
                "BCryptOpenAlgorithmProvider(AES)", out_err)) {
        return false;
    }

    NTSTATUS st = BCryptSetProperty(
        alg,
        BCRYPT_CHAINING_MODE,
        reinterpret_cast<PUCHAR>(const_cast<wchar_t*>(BCRYPT_CHAIN_MODE_ECB)),
        static_cast<ULONG>(sizeof(BCRYPT_CHAIN_MODE_ECB)),
        0);
    if (!cng_ok(st, "BCryptSetProperty(ECB)", out_err)) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return false;
    }

    BCRYPT_KEY_HANDLE key_handle = nullptr;
    st = BCryptGenerateSymmetricKey(
        alg,
        &key_handle,
        nullptr,
        0,
        const_cast<PUCHAR>(key.data()),
        static_cast<ULONG>(key.size()),
        0);
    if (!cng_ok(st, "BCryptGenerateSymmetricKey", out_err)) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return false;
    }

    uint8_t counter[16];
    std::memcpy(counter, iv.data(), 16);
    uint8_t keystream[16];

    size_t pos = 0;
    bool ok = true;
    while (pos < len) {
        if (!aes256_ecb_encrypt_block(key_handle, counter, keystream, out_err)) {
            ok = false;
            break;
        }
        increment_be_counter(counter);
        const size_t take = std::min<size_t>(16, len - pos);
        for (size_t i = 0; i < take; ++i) {
            out[pos + i] = static_cast<uint8_t>(in[pos + i] ^ keystream[i]);
        }
        pos += take;
    }

    BCryptDestroyKey(key_handle);
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

std::shared_ptr<AeaArchive> AeaArchive::open_with_key(
    std::shared_ptr<BlockDevice> source,
    const std::array<uint8_t, 32>& symmetric_key,
    std::string* out_err) {
    if (!source || source->size() < 12) {
        if (out_err) {
            *out_err = "AEA1 source too small";
        }
        return nullptr;
    }

    uint8_t hdr_bytes[12];
    if (!source->read_exact(0, hdr_bytes, sizeof(hdr_bytes), out_err)) {
        return nullptr;
    }

    auto archive = std::make_shared<AeaArchive>();
    archive->source_ = std::move(source);
    archive->header_.magic = read_le32(hdr_bytes + 0);
    archive->header_.profile_and_scrypt = read_le32(hdr_bytes + 4);
    archive->header_.auth_data_len = read_le32(hdr_bytes + 8);

    if (archive->header_.magic != kMagic) {
        if (out_err) {
            *out_err = "Invalid AEA1 magic";
        }
        return nullptr;
    }

    const uint32_t profile = archive->header_.profile();
    if (profile != 0 && profile != 1 && profile != 3) {
        if (out_err) {
            *out_err = "Unsupported AEA1 profile: " + std::to_string(profile);
        }
        return nullptr;
    }

    uint64_t off = 12;
    if (archive->header_.auth_data_len > 0) {
        if (!archive->source_->read_bytes(off, archive->header_.auth_data_len, archive->auth_data_, out_err)) {
            return nullptr;
        }
        off += archive->header_.auth_data_len;
    }

    // Derive root key via HKDF-SHA256 using info = "AEA_AMK" + profile_le32.
    uint8_t info[11];
    std::memcpy(info, "AEA_AMK", 7);
    write_le32(info + 7, profile);

    if (!hkdf_sha256(symmetric_key.data(),
                     symmetric_key.size(),
                     archive->auth_data_.empty() ? nullptr : archive->auth_data_.data(),
                     archive->auth_data_.size(),
                     info,
                     sizeof(info),
                     archive->main_key_.data(),
                     archive->main_key_.size(),
                     out_err)) {
        return nullptr;
    }

    // Read root header (32-byte salt + 48-byte encrypted root header = 80 bytes).
    if (archive->source_->size() < off + 80) {
        if (out_err) {
            *out_err = "AEA1 truncated root header";
        }
        return nullptr;
    }

    if (!archive->source_->read_exact(off, archive->root_salt_.data(), archive->root_salt_.size(), out_err)) {
        return nullptr;
    }
    off += 32;

    uint8_t enc_root[48];
    if (!archive->source_->read_exact(off, enc_root, sizeof(enc_root), out_err)) {
        return nullptr;
    }
    off += 48;

    // Derive root header decryption key & IV.
    uint8_t rh_key_iv[48];
    const char rh_info[] = "AEA_RHEK";
    if (!hkdf_sha256(archive->main_key_.data(),
                     archive->main_key_.size(),
                     archive->root_salt_.data(),
                     archive->root_salt_.size(),
                     reinterpret_cast<const uint8_t*>(rh_info),
                     sizeof(rh_info) - 1,
                     rh_key_iv,
                     sizeof(rh_key_iv),
                     out_err)) {
        return nullptr;
    }

    std::array<uint8_t, 32> rh_key{};
    std::array<uint8_t, 16> rh_iv{};
    std::memcpy(rh_key.data(), rh_key_iv, 32);
    std::memcpy(rh_iv.data(), rh_key_iv + 32, 16);

    uint8_t root_hdr[48];
    if (!aes256_ctr(rh_key, rh_iv, enc_root, root_hdr, sizeof(root_hdr), out_err)) {
        return nullptr;
    }

    archive->plaintext_size_ = read_le64(root_hdr + 0);
    archive->segment_size_ = read_le32(root_hdr + 8);
    archive->segments_per_cluster_ = read_le32(root_hdr + 12);
    archive->compression_algo_ = root_hdr[16];
    archive->data_offset_ = off;

    if (archive->segment_size_ == 0) {
        archive->segment_size_ = 4096u;
    }
    if (archive->segments_per_cluster_ == 0) {
        archive->segments_per_cluster_ = 1u;
    }

    archive->cache_ = std::make_unique<LruBlockCache>(64, archive->segment_size_);
    return archive;
}

std::shared_ptr<AeaArchive> AeaArchive::open_with_key_bytes(
    std::shared_ptr<BlockDevice> source,
    const std::vector<uint8_t>& key,
    std::string* out_err) {
    if (key.size() != 32) {
        if (out_err) {
            *out_err = "AEA1 symmetric key must be 32 bytes";
        }
        return nullptr;
    }
    std::array<uint8_t, 32> k{};
    std::memcpy(k.data(), key.data(), 32);
    return open_with_key(std::move(source), k, out_err);
}

bool AeaArchive::read_segment(uint64_t seg_index, std::vector<uint8_t>& out, std::string* out_err) {
    if (cache_ && cache_->get(seg_index, out)) {
        return true;
    }

    const uint64_t seg_off = data_offset_ + seg_index * segment_size_;
    if (seg_off >= source_->size()) {
        if (out_err) {
            *out_err = "AEA1 segment out of bounds";
        }
        return false;
    }

    const size_t avail = static_cast<size_t>(std::min<uint64_t>(segment_size_, source_->size() - seg_off));
    std::vector<uint8_t> enc(avail);
    if (!source_->read_exact(seg_off, enc.data(), enc.size(), out_err)) {
        return false;
    }

    // Derive segment key & IV via HKDF-SHA256 using info = "AEA_SK" + seg_index_be64.
    uint8_t seg_info[14];
    std::memcpy(seg_info, "AEA_SK", 6);
    write_be64(seg_info + 6, seg_index);

    uint8_t seg_key_iv[48];
    if (!hkdf_sha256(main_key_.data(),
                     main_key_.size(),
                     root_salt_.data(),
                     root_salt_.size(),
                     seg_info,
                     sizeof(seg_info),
                     seg_key_iv,
                     sizeof(seg_key_iv),
                     out_err)) {
        return false;
    }

    std::array<uint8_t, 32> seg_key{};
    std::array<uint8_t, 16> seg_iv{};
    std::memcpy(seg_key.data(), seg_key_iv, 32);
    std::memcpy(seg_iv.data(), seg_key_iv + 32, 16);

    out.resize(enc.size());
    if (!aes256_ctr(seg_key, seg_iv, enc.data(), out.data(), enc.size(), out_err)) {
        return false;
    }

    if (cache_) {
        cache_->put(seg_index, out);
    }
    return true;
}

size_t AeaArchive::read(uint64_t offset, void* out, size_t count, std::string* out_err) {
    if (!source_ || count == 0 || offset >= plaintext_size_) {
        return 0;
    }

    const size_t to_read = static_cast<size_t>(std::min<uint64_t>(count, plaintext_size_ - offset));
    uint8_t* dst = static_cast<uint8_t*>(out);
    size_t done = 0;
    std::vector<uint8_t> seg_buf;

    while (done < to_read) {
        const uint64_t cur = offset + done;
        const uint64_t seg_idx = cur / segment_size_;
        const size_t seg_off = static_cast<size_t>(cur % segment_size_);

        if (!read_segment(seg_idx, seg_buf, out_err)) {
            return done;
        }
        if (seg_off >= seg_buf.size()) {
            break;
        }
        const size_t take = std::min(to_read - done, seg_buf.size() - seg_off);
        std::memcpy(dst + done, seg_buf.data() + seg_off, take);
        done += take;
    }

    return done;
}

} // namespace winxnu::fs
