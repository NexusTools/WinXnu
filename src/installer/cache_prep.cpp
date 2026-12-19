#include "installer/cache_prep.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>

namespace winxnu::installer {

namespace {

std::uint32_t read_u32_le(const unsigned char* p) noexcept {
    return static_cast<std::uint32_t>(p[0]) |
           (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) |
           (static_cast<std::uint32_t>(p[3]) << 24);
}

std::string format_uuid(const unsigned char* bytes) {
    char buf[40]{};
    std::snprintf(buf, sizeof(buf),
                  "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
                  bytes[0], bytes[1], bytes[2], bytes[3],
                  bytes[4], bytes[5], bytes[6], bytes[7],
                  bytes[8], bytes[9], bytes[10], bytes[11],
                  bytes[12], bytes[13], bytes[14], bytes[15]);
    return std::string(buf);
}

} // namespace

Result<DyldCacheManifest> validate_dyld_shared_cache(const std::filesystem::path& cache_path) {
    std::error_code ec;
    if (!std::filesystem::exists(cache_path, ec)) {
        return Status::Error(ErrorCode::NotFound,
                             "dyld shared cache not found: " + cache_path.string());
    }

    const std::uint64_t fsize = std::filesystem::file_size(cache_path, ec);
    if (ec || fsize < 104) {
        return Status::Error(ErrorCode::ProtocolError,
                             "dyld shared cache too small: " + cache_path.string());
    }

    std::ifstream in(cache_path, std::ios::binary);
    if (!in) {
        return Status::Error(ErrorCode::IoError,
                             "Failed to open dyld shared cache: " + cache_path.string());
    }

    std::array<unsigned char, 104> hdr{};
    if (!in.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()))) {
        return Status::Error(ErrorCode::IoError,
                             "Failed to read dyld shared cache header: " + cache_path.string());
    }

    // magic is 16 bytes null-padded, e.g. "dyld_v1  arm64e".
    std::string magic(reinterpret_cast<const char*>(hdr.data()), 16);
    const auto nul = magic.find('\0');
    if (nul != std::string::npos) {
        magic.resize(nul);
    }

    if (magic.find("dyld_v1") == std::string::npos) {
        return Status::Error(ErrorCode::ProtocolError,
                             "Invalid dyld shared cache magic: " + magic);
    }

    DyldCacheManifest m;
    m.magic = magic;
    m.mapping_offset = read_u32_le(hdr.data() + 16);
    m.mapping_count = read_u32_le(hdr.data() + 20);
    // UUID sits at offset 88 (16 bytes) in standard dyld_cache_header.
    m.uuid = format_uuid(hdr.data() + 88);
    m.slide = 0; // WinXNU normalizes the shared cache to slide-0.
    m.file_size = fsize;
    m.valid = true;
    return m;
}

Status write_dyld_cache_manifest(const std::filesystem::path& manifest_path,
                                 const DyldCacheManifest& manifest) {
    if (!manifest.valid) {
        return Status::Error(ErrorCode::InvalidArgument, "Refusing to write invalid cache manifest");
    }
    std::error_code ec;
    if (manifest_path.has_parent_path()) {
        std::filesystem::create_directories(manifest_path.parent_path(), ec);
    }
    std::ostringstream oss;
    oss << "magic=" << manifest.magic << "\n";
    oss << "uuid=" << manifest.uuid << "\n";
    oss << "mapping_offset=" << manifest.mapping_offset << "\n";
    oss << "mapping_count=" << manifest.mapping_count << "\n";
    oss << "slide=" << manifest.slide << "\n";
    oss << "file_size=" << manifest.file_size << "\n";

    const auto text = oss.str();
    std::ofstream out(manifest_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        return Status::Error(ErrorCode::IoError,
                             "Failed to open cache manifest for write: " + manifest_path.string());
    }
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    if (!out) {
        return Status::Error(ErrorCode::IoError,
                             "Failed to write cache manifest: " + manifest_path.string());
    }
    return Status::Ok();
}

Status prepare_dyld_cache(const std::filesystem::path& cache_path,
                          const std::filesystem::path& manifest_path) {
    auto res = validate_dyld_shared_cache(cache_path);
    if (!res.ok()) {
        return res.status();
    }
    return write_dyld_cache_manifest(manifest_path, res.value());
}

} // namespace winxnu::installer
