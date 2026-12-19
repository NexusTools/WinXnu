#include "installer/registry_prep.h"

#include <cstring>
#include <fstream>
#include <sstream>
#include <string_view>
#include <vector>

namespace winxnu::installer {

namespace {

void append_u32_le(std::vector<std::uint8_t>& buf, std::uint32_t v) {
    buf.push_back(static_cast<std::uint8_t>(v & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 8) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 16) & 0xFFu));
    buf.push_back(static_cast<std::uint8_t>((v >> 24) & 0xFFu));
}

void append_u64_le(std::vector<std::uint8_t>& buf, std::uint64_t v) {
    append_u32_le(buf, static_cast<std::uint32_t>(v & 0xFFFFFFFFu));
    append_u32_le(buf, static_cast<std::uint32_t>(v >> 32));
}

void append_tlv(std::vector<std::uint8_t>& buf, std::string_view key, std::string_view value) {
    append_u32_le(buf, static_cast<std::uint32_t>(key.size()));
    append_u32_le(buf, static_cast<std::uint32_t>(value.size()));
    buf.insert(buf.end(), key.begin(), key.end());
    buf.insert(buf.end(), value.begin(), value.end());
}

Status write_bytes_atomic(const std::filesystem::path& path, const void* data, std::size_t size) {
    std::error_code ec;
    if (path.has_parent_path()) {
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    const auto tmp = path.string() + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            return Status::Error(ErrorCode::IoError, "Failed to open for write: " + tmp);
        }
        out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
        out.flush();
        if (!out) {
            return Status::Error(ErrorCode::IoError, "Failed to write file: " + tmp);
        }
    }
    std::filesystem::rename(tmp, path, ec);
    if (ec) {
        std::filesystem::remove(path, ec);
        ec.clear();
        std::filesystem::rename(tmp, path, ec);
        if (ec) {
            return Status::Error(ErrorCode::IoError, "Failed to commit file: " + path.string());
        }
    }
    return Status::Ok();
}

} // namespace

HardwareIdentity default_m6_mac_mini_identity() {
    return HardwareIdentity{};
}

std::string format_identity_kv(const HardwareIdentity& id) {
    std::ostringstream oss;
    oss << "model=" << id.model << "\n";
    oss << "model_number=" << id.model_number << "\n";
    oss << "product_name=" << id.product_name << "\n";
    oss << "soc=" << id.soc << "\n";
    oss << "form_factor=" << id.form_factor << "\n";
    oss << "syscfg_header=" << id.syscfg_header << "\n";
    oss << "board_id=" << id.board_id << "\n";
    oss << "os_version=" << id.os_version << "\n";
    oss << "os_build=" << id.os_build << "\n";
    oss << "serial_number=" << id.serial_number << "\n";
    oss << "cpu_core_count=" << id.cpu_core_count << "\n";
    oss << "memory_bytes=" << id.memory_bytes << "\n";
    return oss.str();
}

std::vector<std::uint8_t> build_registry_blob(const HardwareIdentity& id) {
    std::vector<std::uint8_t> buf;
    buf.reserve(512);

    // 16-byte syscfg-v2-data header magic (null-padded).
    constexpr std::size_t kHeaderSize = 16;
    const std::string& hdr = id.syscfg_header;
    for (std::size_t i = 0; i < kHeaderSize; ++i) {
        buf.push_back(i < hdr.size() ? static_cast<std::uint8_t>(hdr[i]) : 0u);
    }

    // Format version = 2, entry count = 11.
    append_u32_le(buf, 2u);
    append_u32_le(buf, 11u);
    append_u64_le(buf, id.memory_bytes);

    append_tlv(buf, "model", id.model);
    append_tlv(buf, "model_number", id.model_number);
    append_tlv(buf, "product_name", id.product_name);
    append_tlv(buf, "soc", id.soc);
    append_tlv(buf, "form_factor", id.form_factor);
    append_tlv(buf, "board_id", id.board_id);
    append_tlv(buf, "os_version", id.os_version);
    append_tlv(buf, "os_build", id.os_build);
    append_tlv(buf, "serial_number", id.serial_number);
    append_tlv(buf, "cpu_core_count", std::to_string(id.cpu_core_count));
    append_tlv(buf, "memory_bytes", std::to_string(id.memory_bytes));

    return buf;
}

Status write_registry_and_identity(const std::filesystem::path& out_dir,
                                   const HardwareIdentity& id) {
    if (out_dir.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "Output directory is empty");
    }
    const auto blob = build_registry_blob(id);
    const auto kv = format_identity_kv(id);

    auto st = write_bytes_atomic(out_dir / "registry.bin", blob.data(), blob.size());
    if (!st.ok()) {
        return st;
    }
    return write_bytes_atomic(out_dir / "identity.kv", kv.data(), kv.size());
}

} // namespace winxnu::installer
