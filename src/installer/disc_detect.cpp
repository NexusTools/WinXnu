#include "installer/disc_detect.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>

namespace winxnu::installer {

namespace {

std::string to_lower_ascii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool has_xar_magic(std::ifstream& f) {
    f.clear();
    f.seekg(0, std::ios::beg);
    std::array<unsigned char, 4> hdr{};
    if (!f.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()))) {
        return false;
    }
    return hdr[0] == 'x' && hdr[1] == 'a' && hdr[2] == 'r' && hdr[3] == '!';
}

bool has_zip_magic(std::ifstream& f) {
    f.clear();
    f.seekg(0, std::ios::beg);
    std::array<unsigned char, 4> hdr{};
    if (!f.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()))) {
        return false;
    }
    return hdr[0] == 'P' && hdr[1] == 'K' && hdr[2] == 0x03 && hdr[3] == 0x04;
}

bool has_udif_koly(std::ifstream& f, std::uint64_t file_size) {
    if (file_size < 512) {
        return false;
    }
    f.clear();
    f.seekg(static_cast<std::streamoff>(file_size - 512), std::ios::beg);
    std::array<unsigned char, 4> sig{};
    if (!f.read(reinterpret_cast<char*>(sig.data()), static_cast<std::streamsize>(sig.size()))) {
        return false;
    }
    return sig[0] == 'k' && sig[1] == 'o' && sig[2] == 'l' && sig[3] == 'y';
}

bool has_iso9660_pvd(std::ifstream& f, std::uint64_t file_size) {
    constexpr std::uint64_t kPvdOffset = 16ull * 2048ull;
    if (file_size < kPvdOffset + 6) {
        return false;
    }
    f.clear();
    f.seekg(static_cast<std::streamoff>(kPvdOffset), std::ios::beg);
    std::array<unsigned char, 6> hdr{};
    if (!f.read(reinterpret_cast<char*>(hdr.data()), static_cast<std::streamsize>(hdr.size()))) {
        return false;
    }
    return hdr[1] == 'C' && hdr[2] == 'D' && hdr[3] == '0' && hdr[4] == '0' && hdr[5] == '1';
}

} // namespace

const char* disc_source_kind_name(DiscSourceKind kind) noexcept {
    switch (kind) {
        case DiscSourceKind::Unknown: return "unknown";
        case DiscSourceKind::Pkg: return "pkg";
        case DiscSourceKind::Dmg: return "dmg";
        case DiscSourceKind::Iso: return "iso";
        case DiscSourceKind::Ipsw: return "ipsw";
        case DiscSourceKind::AppBundle: return "app";
    }
    return "unknown";
}

Result<DiscInfo> detect_disc_source(const std::filesystem::path& path) {
    if (path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "Installer source path is empty");
    }

    std::error_code ec;
    if (!std::filesystem::exists(path, ec)) {
        return Status::Error(ErrorCode::NotFound, "Installer source does not exist: " + path.string());
    }

    DiscInfo info;
    info.path = path;
    info.label = path.filename().string();

    if (std::filesystem::is_directory(path, ec)) {
        const auto ext = to_lower_ascii(path.extension().string());
        const auto shared_support = path / "Contents" / "SharedSupport";
        const auto info_plist = path / "Contents" / "Info.plist";
        if (ext == ".app" ||
            std::filesystem::exists(shared_support, ec) ||
            std::filesystem::exists(info_plist, ec)) {
            info.kind = DiscSourceKind::AppBundle;
            return info;
        }
        return Status::Error(ErrorCode::NotSupported,
                             "Directory is not a recognized macOS installer .app bundle: " + path.string());
    }

    const std::uint64_t fsize = std::filesystem::file_size(path, ec);
    if (ec) {
        return Status::Error(ErrorCode::IoError, "Failed to query file size: " + ec.message());
    }
    info.size_bytes = fsize;

    std::ifstream f(path, std::ios::binary);
    if (!f) {
        return Status::Error(ErrorCode::IoError, "Failed to open installer source: " + path.string());
    }

    info.has_xar_header = has_xar_magic(f);
    info.has_zip_signature = has_zip_magic(f);
    info.has_koly_trailer = has_udif_koly(f, fsize);
    info.has_iso_pvd = has_iso9660_pvd(f, fsize);

    const auto ext = to_lower_ascii(path.extension().string());
    if (info.has_xar_header || ext == ".pkg") {
        info.kind = DiscSourceKind::Pkg;
    } else if (info.has_koly_trailer || ext == ".dmg") {
        info.kind = DiscSourceKind::Dmg;
    } else if (info.has_iso_pvd || ext == ".iso") {
        info.kind = DiscSourceKind::Iso;
    } else if (info.has_zip_signature || ext == ".ipsw") {
        info.kind = DiscSourceKind::Ipsw;
    } else {
        return Status::Error(ErrorCode::NotSupported,
                             "Unrecognized installer disc format: " + path.string());
    }

    return info;
}

} // namespace winxnu::installer
