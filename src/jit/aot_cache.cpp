// SPDX-License-Identifier: GPL-3.0-or-later
#include "jit/aot_cache.h"

#include <windows.h>
#include <bcrypt.h>

#include <cstdio>
#include <cstring>
#include <fstream>

namespace winxnu::jit {

namespace {

#pragma pack(push, 1)
struct AotFileHeader {
    std::uint8_t magic[8];
    std::uint32_t version;
    std::uint8_t uuid[16];
    std::uint64_t cpu_feature_mask;
    std::uint32_t block_count;
    std::uint32_t reserved;
};
#pragma pack(pop)

static_assert(sizeof(AotFileHeader) == 44);

void append_bytes(std::vector<std::uint8_t>& out, const void* data, std::size_t len) {
    const auto* p = static_cast<const std::uint8_t*>(data);
    out.insert(out.end(), p, p + len);
}

template <typename T>
void append_pod(std::vector<std::uint8_t>& out, const T& val) {
    append_bytes(out, &val, sizeof(T));
}

template <typename T>
bool read_pod(const std::uint8_t* base, std::size_t total, std::size_t& offset, T& out) noexcept {
    if (offset > total || total - offset < sizeof(T)) {
        return false;
    }
    std::memcpy(&out, base + offset, sizeof(T));
    offset += sizeof(T);
    return true;
}

Status compute_sha256(const std::uint8_t* data,
                      std::size_t size,
                      std::array<std::uint8_t, AotCache::kDigestSize>& out_digest) noexcept {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    NTSTATUS status = BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0);
    if (status < 0 || alg == nullptr) {
        return Status::Error(ErrorCode::InternalError, "BCryptOpenAlgorithmProvider(SHA256) failed");
    }

    DWORD hash_len = 0;
    DWORD cb_result = 0;
    status = BCryptGetProperty(alg, BCRYPT_HASH_LENGTH,
                               reinterpret_cast<PUCHAR>(&hash_len), sizeof(hash_len),
                               &cb_result, 0);
    if (status < 0 || hash_len != out_digest.size()) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return Status::Error(ErrorCode::InternalError, "BCryptGetProperty(BCRYPT_HASH_LENGTH) failed");
    }

    status = BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0);
    if (status < 0 || hash == nullptr) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return Status::Error(ErrorCode::InternalError, "BCryptCreateHash failed");
    }

    std::size_t remaining = size;
    const std::uint8_t* cursor = data;
    while (remaining > 0) {
        const ULONG chunk = remaining > 0x40000000u ? 0x40000000u : static_cast<ULONG>(remaining);
        status = BCryptHashData(hash, const_cast<PUCHAR>(cursor), chunk, 0);
        if (status < 0) {
            BCryptDestroyHash(hash);
            BCryptCloseAlgorithmProvider(alg, 0);
            return Status::Error(ErrorCode::InternalError, "BCryptHashData failed");
        }
        cursor += chunk;
        remaining -= chunk;
    }

    status = BCryptFinishHash(hash, out_digest.data(), static_cast<ULONG>(out_digest.size()), 0);
    BCryptDestroyHash(hash);
    BCryptCloseAlgorithmProvider(alg, 0);
    if (status < 0) {
        return Status::Error(ErrorCode::InternalError, "BCryptFinishHash failed");
    }
    return Status::Ok();
}

std::string uuid_to_hex(const ImageUuid& uuid) {
    char buf[33]{};
    for (std::size_t i = 0; i < uuid.size(); ++i) {
        std::snprintf(buf + i * 2, 3, "%02x", static_cast<unsigned>(uuid[i]));
    }
    return std::string(buf, 32);
}

} // namespace

std::filesystem::path AotCache::cache_file_path(const std::filesystem::path& cache_dir,
                                                const ImageUuid& uuid) {
    return cache_dir / (uuid_to_hex(uuid) + ".wxnaot");
}

Status AotCache::save(const std::filesystem::path& cache_dir,
                      const ImageUuid& uuid,
                      std::uint64_t cpu_feature_mask,
                      const std::vector<AotBlockRecord>& blocks) {
    std::error_code ec;
    std::filesystem::create_directories(cache_dir, ec);
    if (ec) {
        return Status::Error(ErrorCode::IoError, "Failed to create AOT cache directory");
    }

    std::vector<std::uint8_t> payload;
    payload.reserve(sizeof(AotFileHeader) + blocks.size() * 64 + kDigestSize);

    AotFileHeader hdr{};
    std::memcpy(hdr.magic, kMagic.data(), kMagic.size());
    hdr.version = kFormatVersion;
    std::memcpy(hdr.uuid, uuid.data(), uuid.size());
    hdr.cpu_feature_mask = cpu_feature_mask;
    hdr.block_count = static_cast<std::uint32_t>(blocks.size());
    hdr.reserved = 0;
    append_pod(payload, hdr);

    for (const auto& blk : blocks) {
        append_pod(payload, blk.rel_guest_pc);
        append_pod(payload, blk.guest_size);
        const auto code_size = static_cast<std::uint32_t>(blk.code.size());
        const auto pc_map_count = static_cast<std::uint32_t>(blk.pc_map.size());
        append_pod(payload, code_size);
        append_pod(payload, pc_map_count);
        if (!blk.code.empty()) {
            append_bytes(payload, blk.code.data(), blk.code.size());
        }
        for (const auto& entry : blk.pc_map) {
            append_pod(payload, entry.host_offset);
            append_pod(payload, entry.guest_pc);
        }
    }

    std::array<std::uint8_t, kDigestSize> digest{};
    const Status hash_st = compute_sha256(payload.data(), payload.size(), digest);
    if (!hash_st.ok()) {
        return hash_st;
    }
    append_bytes(payload, digest.data(), digest.size());

    const std::filesystem::path out_path = cache_file_path(cache_dir, uuid);
    std::ofstream ofs(out_path, std::ios::binary | std::ios::trunc);
    if (!ofs) {
        return Status::Error(ErrorCode::IoError, "Failed to open AOT cache file for writing");
    }
    ofs.write(reinterpret_cast<const char*>(payload.data()),
              static_cast<std::streamsize>(payload.size()));
    ofs.flush();
    if (!ofs) {
        return Status::Error(ErrorCode::IoError, "Failed to write AOT cache file");
    }
    return Status::Ok();
}

Result<std::vector<AotBlockRecord>> AotCache::load(const std::filesystem::path& cache_dir,
                                                   const ImageUuid& uuid,
                                                   std::uint64_t expected_cpu_feature_mask) {
    const std::filesystem::path in_path = cache_file_path(cache_dir, uuid);
    std::ifstream ifs(in_path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        return Status::Error(ErrorCode::IoError, "AOT cache file not found or unreadable");
    }
    const std::streamsize file_size = ifs.tellg();
    if (file_size < static_cast<std::streamsize>(sizeof(AotFileHeader) + kDigestSize)) {
        return Status::Error(ErrorCode::InvalidArgument, "AOT cache file truncated");
    }
    ifs.seekg(0, std::ios::beg);
    std::vector<std::uint8_t> raw(static_cast<std::size_t>(file_size));
    if (!ifs.read(reinterpret_cast<char*>(raw.data()), file_size)) {
        return Status::Error(ErrorCode::IoError, "Failed to read AOT cache file");
    }

    const std::size_t payload_size = raw.size() - kDigestSize;
    std::array<std::uint8_t, kDigestSize> computed{};
    const Status hash_st = compute_sha256(raw.data(), payload_size, computed);
    if (!hash_st.ok()) {
        return hash_st;
    }
    if (std::memcmp(computed.data(), raw.data() + payload_size, kDigestSize) != 0) {
        return Status::Error(ErrorCode::InvalidArgument, "AOT cache SHA-256 digest mismatch");
    }

    std::size_t offset = 0;
    AotFileHeader hdr{};
    if (!read_pod(raw.data(), payload_size, offset, hdr)) {
        return Status::Error(ErrorCode::InvalidArgument, "AOT cache header truncated");
    }
    if (std::memcmp(hdr.magic, kMagic.data(), kMagic.size()) != 0) {
        return Status::Error(ErrorCode::InvalidArgument, "AOT cache magic mismatch");
    }
    if (hdr.version != kFormatVersion) {
        return Status::Error(ErrorCode::InvalidArgument, "AOT cache version mismatch");
    }
    if (std::memcmp(hdr.uuid, uuid.data(), uuid.size()) != 0) {
        return Status::Error(ErrorCode::InvalidArgument, "AOT cache UUID mismatch");
    }
    if (hdr.cpu_feature_mask != expected_cpu_feature_mask) {
        return Status::Error(ErrorCode::InvalidArgument, "AOT cache CPU feature mask mismatch");
    }

    std::vector<AotBlockRecord> blocks;
    blocks.reserve(hdr.block_count);
    for (std::uint32_t i = 0; i < hdr.block_count; ++i) {
        AotBlockRecord rec{};
        std::uint32_t code_size = 0;
        std::uint32_t pc_map_count = 0;
        if (!read_pod(raw.data(), payload_size, offset, rec.rel_guest_pc) ||
            !read_pod(raw.data(), payload_size, offset, rec.guest_size) ||
            !read_pod(raw.data(), payload_size, offset, code_size) ||
            !read_pod(raw.data(), payload_size, offset, pc_map_count)) {
            return Status::Error(ErrorCode::InvalidArgument, "AOT cache block record truncated");
        }
        if (offset > payload_size || payload_size - offset < code_size) {
            return Status::Error(ErrorCode::InvalidArgument, "AOT cache code payload truncated");
        }
        rec.code.assign(raw.data() + offset, raw.data() + offset + code_size);
        offset += code_size;

        rec.pc_map.reserve(pc_map_count);
        for (std::uint32_t j = 0; j < pc_map_count; ++j) {
            PcMapEntry entry{};
            if (!read_pod(raw.data(), payload_size, offset, entry.host_offset) ||
                !read_pod(raw.data(), payload_size, offset, entry.guest_pc)) {
                return Status::Error(ErrorCode::InvalidArgument, "AOT cache pc_map truncated");
            }
            rec.pc_map.push_back(entry);
        }
        blocks.push_back(std::move(rec));
    }

    if (offset != payload_size) {
        return Status::Error(ErrorCode::InvalidArgument, "AOT cache contains trailing unexpected bytes");
    }

    return blocks;
}

Result<std::size_t> AotCache::load_into_code_cache(const std::filesystem::path& cache_dir,
                                                   const ImageUuid& uuid,
                                                   std::uint64_t slide_base,
                                                   std::uint64_t expected_cpu_feature_mask,
                                                   CodeCache& cache) {
    auto loaded = load(cache_dir, uuid, expected_cpu_feature_mask);
    if (!loaded.ok()) {
        return loaded.status();
    }
    std::size_t count = 0;
    for (const auto& rec : loaded.value()) {
        std::vector<PcMapEntry> relocated;
        relocated.reserve(rec.pc_map.size());
        for (const auto& entry : rec.pc_map) {
            relocated.push_back(PcMapEntry{entry.host_offset, slide_base + entry.guest_pc});
        }
        TranslatedBlock* blk = cache.publish_block(
            slide_base + rec.rel_guest_pc,
            rec.guest_size,
            rec.code.data(),
            rec.code.size(),
            std::move(relocated),
            2);
        if (blk == nullptr) {
            return Status::Error(ErrorCode::InternalError, "CodeCache::publish_block failed during AOT load");
        }
        ++count;
    }
    return count;
}

} // namespace winxnu::jit
