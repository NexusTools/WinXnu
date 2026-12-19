#include "pal/fs_win.h"

#include "common/log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <objbase.h>

#include <algorithm>
#include <cctype>
#include <cstring>

namespace winxnu::pal {

namespace {

std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::string wide_to_utf8(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int needed = WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(needed), '\0');
    WideCharToMultiByte(
        CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), needed, nullptr, nullptr);
    return out;
}

std::string strip_trailing_sep(std::string s) {
    while (s.size() > 1 && (s.back() == '\\' || s.back() == '/')) {
        // Keep "C:\" intact
        if (s.size() == 3 && s[1] == ':' && (s[2] == '\\' || s[2] == '/')) {
            break;
        }
        s.pop_back();
    }
    return s;
}

std::string normalize_win_seps(std::string_view p) {
    std::string out(p);
    for (char& ch : out) {
        if (ch == '/') {
            ch = '\\';
        }
    }
    return strip_trailing_sep(std::move(out));
}

bool starts_with_icase(std::string_view haystack, std::string_view needle) noexcept {
    if (haystack.size() < needle.size()) {
        return false;
    }
    for (std::size_t i = 0; i < needle.size(); ++i) {
        const unsigned char a = static_cast<unsigned char>(haystack[i]);
        const unsigned char b = static_cast<unsigned char>(needle[i]);
        if (std::tolower(a) != std::tolower(b)) {
            return false;
        }
    }
    return true;
}

std::string normalize_darwin_path(std::string_view path) {
    if (path.empty()) {
        return "/";
    }
    std::string out;
    out.reserve(path.size() + 1);
    if (path.front() != '/') {
        out.push_back('/');
    }
    bool prev_slash = (!out.empty() && out.back() == '/');
    for (char ch : path) {
        const char c = (ch == '\\') ? '/' : ch;
        if (c == '/') {
            if (!prev_slash) {
                out.push_back('/');
                prev_slash = true;
            }
        } else {
            out.push_back(c);
            prev_slash = false;
        }
    }
    while (out.size() > 1 && out.back() == '/') {
        out.pop_back();
    }
    return out;
}

bool get_known_folder_utf8(REFKNOWNFOLDERID id, std::string& out_path) {
    PWSTR raw = nullptr;
    const HRESULT hr = SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &raw);
    if (FAILED(hr) || raw == nullptr) {
        return false;
    }
    out_path = strip_trailing_sep(wide_to_utf8(raw));
    CoTaskMemFree(raw);
    return !out_path.empty();
}

bool is_pua_reserved_char(char ch) noexcept {
    switch (ch) {
        case ':':
        case '*':
        case '?':
        case '"':
        case '<':
        case '>':
        case '|':
            return true;
        default:
            return false;
    }
}

void append_utf8_codepoint(std::string& out, std::uint32_t cp) {
    if (cp <= 0x7Fu) {
        out.push_back(static_cast<char>(cp));
    } else if (cp <= 0x7FFu) {
        out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else if (cp <= 0xFFFFu) {
        out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    } else {
        out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
        out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
    }
}

std::string hex_encode(std::string_view input) {
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(input.size() * 2);
    for (unsigned char b : input) {
        out.push_back(kHex[(b >> 4) & 0x0Fu]);
        out.push_back(kHex[b & 0x0Fu]);
    }
    return out;
}

bool hex_nibble(char c, std::uint8_t& out) noexcept {
    if (c >= '0' && c <= '9') { out = static_cast<std::uint8_t>(c - '0'); return true; }
    if (c >= 'a' && c <= 'f') { out = static_cast<std::uint8_t>(c - 'a' + 10); return true; }
    if (c >= 'A' && c <= 'F') { out = static_cast<std::uint8_t>(c - 'A' + 10); return true; }
    return false;
}

bool hex_decode(std::string_view input, std::string& out) {
    if ((input.size() % 2) != 0) {
        return false;
    }
    out.clear();
    out.reserve(input.size() / 2);
    for (std::size_t i = 0; i < input.size(); i += 2) {
        std::uint8_t hi = 0;
        std::uint8_t lo = 0;
        if (!hex_nibble(input[i], hi) || !hex_nibble(input[i + 1], lo)) {
            return false;
        }
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

std::wstring xattr_stream_path(std::string_view win_path, std::string_view name) {
    const std::string suffix = ":winxnu.xattr." + hex_encode(name);
    return utf8_to_wide(std::string(win_path) + suffix);
}

constexpr std::uint32_t kMetaMagic = 0x584E554Du; // "XNUM"
constexpr std::uint32_t kMetaVersion = 1u;

struct MetaDiskRecord {
    std::uint32_t magic = kMetaMagic;
    std::uint32_t version = kMetaVersion;
    PosixMeta meta{};
};

} // namespace

Result<std::string> current_windows_username() {
    wchar_t buf[256];
    DWORD len = static_cast<DWORD>(std::size(buf));
    if (!GetUserNameW(buf, &len)) {
        const DWORD err = GetLastError();
        return Status::Error(ErrorCode::OsError, "GetUserNameW failed", err);
    }
    if (len > 0 && buf[len - 1] == L'\0') {
        --len;
    }
    return wide_to_utf8(std::wstring_view(buf, len));
}

std::string UnifiedVfs::escape_pua_component(std::string_view component) {
    std::string out;
    out.reserve(component.size());
    for (char ch : component) {
        if (is_pua_reserved_char(ch)) {
            append_utf8_codepoint(out, 0xF000u + static_cast<std::uint8_t>(ch));
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

std::string UnifiedVfs::unescape_pua_component(std::string_view component) {
    std::string out;
    out.reserve(component.size());
    std::size_t i = 0;
    while (i < component.size()) {
        const unsigned char b0 = static_cast<unsigned char>(component[i]);
        if (b0 == 0xEFu && i + 2 < component.size()) {
            const unsigned char b1 = static_cast<unsigned char>(component[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(component[i + 2]);
            if ((b1 & 0xC0u) == 0x80u && (b2 & 0xC0u) == 0x80u) {
                const std::uint32_t cp =
                    ((static_cast<std::uint32_t>(b0 & 0x0Fu)) << 12) |
                    ((static_cast<std::uint32_t>(b1 & 0x3Fu)) << 6) |
                    static_cast<std::uint32_t>(b2 & 0x3Fu);
                if (cp >= 0xF000u && cp <= 0xF07Fu) {
                    const char orig = static_cast<char>(cp - 0xF000u);
                    if (is_pua_reserved_char(orig)) {
                        out.push_back(orig);
                        i += 3;
                        continue;
                    }
                }
            }
        }
        out.push_back(static_cast<char>(b0));
        ++i;
    }
    return out;
}

Status UnifiedVfs::init(const SessionConfig& cfg) {
    if (cfg.root_path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "SessionConfig::root_path must not be empty");
    }

    auto user_res = current_windows_username();
    if (!user_res.ok()) {
        return user_res.status();
    }

    win_user_ = std::move(user_res.value());
    root_path_ = normalize_win_seps(cfg.root_path);
    drives_cfg_ = cfg.windows_drives;
    base_mounts_.clear();
    mounts_.clear();
    visible_drives_.clear();

    const std::string home_darwin = "/Users/" + win_user_;

    if (cfg.isolate_library) {
        std::string lib_win = root_path_;
        if (!lib_win.empty() && lib_win.back() != '\\') {
            lib_win.push_back('\\');
        }
        lib_win += "Users\\" + win_user_ + "\\Library";
        base_mounts_.push_back(MountEntry{home_darwin + "/Library", std::move(lib_win), true});
    }

    std::string known;
    if (get_known_folder_utf8(FOLDERID_Desktop, known)) {
        base_mounts_.push_back(MountEntry{home_darwin + "/Desktop", known, false});
    }
    if (get_known_folder_utf8(FOLDERID_Documents, known)) {
        base_mounts_.push_back(MountEntry{home_darwin + "/Documents", known, false});
    }
    if (get_known_folder_utf8(FOLDERID_Downloads, known)) {
        base_mounts_.push_back(MountEntry{home_darwin + "/Downloads", known, false});
    }
    if (get_known_folder_utf8(FOLDERID_Pictures, known)) {
        base_mounts_.push_back(MountEntry{home_darwin + "/Pictures", known, false});
    }
    if (get_known_folder_utf8(FOLDERID_Music, known)) {
        base_mounts_.push_back(MountEntry{home_darwin + "/Music", known, false});
    }
    if (get_known_folder_utf8(FOLDERID_Videos, known)) {
        base_mounts_.push_back(MountEntry{home_darwin + "/Movies", known, false});
    }
    if (get_known_folder_utf8(FOLDERID_Profile, known)) {
        base_mounts_.push_back(MountEntry{home_darwin, known, false});
    }

    // Root mount (fallback) — root-scoped so PUA escaping applies inside <Root>.
    base_mounts_.push_back(MountEntry{"/", root_path_, true});

    rebuild_drive_mounts();

    WINXNU_LOG(LogChannel::Vfs, "UnifiedVfs initialized: user=%s root=%s mounts=%zu visible_drives=%zu",
               win_user_.c_str(), root_path_.c_str(), mounts_.size(), visible_drives_.size());
    return Status::Ok();
}

void UnifiedVfs::rebuild_drive_mounts() {
    mounts_ = base_mounts_;
    visible_drives_.clear();

    const std::string mount_root = normalize_darwin_path(drives_cfg_.mount_root);
    const DWORD drives = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if ((drives & (1u << i)) == 0u) {
            continue;
        }
        const char letter = static_cast<char>('A' + i);
        if (!drives_cfg_.is_drive_visible(letter)) {
            continue;
        }
        const bool ro = drives_cfg_.is_drive_read_only(letter);
        std::string win_vol;
        win_vol.push_back(letter);
        win_vol += ":\\";

        visible_drives_.push_back(MountedDrive{letter, win_vol, ro});

        std::string darwin_win = mount_root;
        darwin_win.push_back('/');
        darwin_win.push_back(letter);
        mounts_.push_back(MountEntry{std::move(darwin_win), win_vol, false});

        if (drives_cfg_.expose_in_volumes) {
            std::string darwin_vol = "/Volumes/";
            darwin_vol.push_back(letter);
            mounts_.push_back(MountEntry{std::move(darwin_vol), win_vol, false});
        }
    }

    // Sort longest Darwin prefix first for deterministic forward resolution.
    std::sort(mounts_.begin(), mounts_.end(), [](const MountEntry& a, const MountEntry& b) {
        return a.darwin_prefix.size() > b.darwin_prefix.size();
    });
}

Status UnifiedVfs::update_drives_config(const WindowsDrivesConfig& cfg) {
    const std::string& mr = cfg.mount_root;
    if (mr.empty() || mr.front() != '/' || mr == "/" || mr.find('\\') != std::string::npos) {
        return Status::Error(
            ErrorCode::InvalidArgument,
            "windows_drives.mount_root must be non-empty, start with '/', not equal '/', and not contain '\\'");
    }
    drives_cfg_ = cfg;
    rebuild_drive_mounts();
    return Status::Ok();
}

void UnifiedVfs::set_dmg_resolver(DmgMountResolver resolver) {
    dmg_resolver_ = std::move(resolver);
}

Result<VfsResolution> UnifiedVfs::resolve_darwin_to_win(std::string_view darwin_path) const {
    if (mounts_.empty()) {
        return Status::Error(ErrorCode::InternalError, "UnifiedVfs is not initialized");
    }

    const std::string norm = normalize_darwin_path(darwin_path);

    // /dev/* -> SyntheticDev
    if (norm == "/dev" || norm.starts_with("/dev/")) {
        VfsResolution res{};
        res.kind = VfsTargetKind::SyntheticDev;
        res.darwin_path = norm;
        res.mount_point = "/dev";
        return res;
    }

    const std::string mount_root = normalize_darwin_path(drives_cfg_.mount_root);

    // Exact <mount_root> -> WindowsRootDir (read-only virtual directory)
    if (norm == mount_root) {
        VfsResolution res{};
        res.kind = VfsTargetKind::WindowsRootDir;
        res.darwin_path = norm;
        res.mount_point = mount_root;
        res.read_only = true;
        return res;
    }

    // <mount_root>/<Letter>[/...] (case-insensitive single ASCII letter)
    if (norm.size() > mount_root.size() + 1 &&
        norm.compare(0, mount_root.size(), mount_root) == 0 &&
        norm[mount_root.size()] == '/') {
        const std::string_view rest = std::string_view(norm).substr(mount_root.size() + 1);
        const std::size_t slash = rest.find('/');
        const std::string_view seg = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
        const std::string_view tail = (slash == std::string_view::npos) ? std::string_view{} : rest.substr(slash + 1);
        if (seg.size() == 1 && std::isalpha(static_cast<unsigned char>(seg[0]))) {
            const char letter = static_cast<char>(std::toupper(static_cast<unsigned char>(seg[0])));
            const MountedDrive* found = nullptr;
            for (const auto& md : visible_drives_) {
                if (md.letter == letter) {
                    found = &md;
                    break;
                }
            }
            VfsResolution res{};
            res.darwin_path = norm;
            res.drive_letter = letter;
            res.mount_point = mount_root + "/" + letter;
            if (found == nullptr) {
                res.kind = VfsTargetKind::HiddenDrive;
                return res;
            }
            std::string win_out = found->win_root;
            if (!tail.empty()) {
                for (char ch : tail) {
                    win_out.push_back(ch == '/' ? '\\' : ch);
                }
            }
            res.kind = VfsTargetKind::HostPath;
            res.win_path = std::move(win_out);
            res.read_only = found->read_only;
            return res;
        }
    }

    // Dynamic /Volumes/<DmgName>[/...] hook
    constexpr std::string_view kVolumesPrefix = "/Volumes/";
    if (norm.starts_with(kVolumesPrefix)) {
        const std::string_view rest = std::string_view(norm).substr(kVolumesPrefix.size());
        const std::size_t slash = rest.find('/');
        const std::string_view name = (slash == std::string_view::npos) ? rest : rest.substr(0, slash);
        const std::string_view sub = (slash == std::string_view::npos) ? std::string_view{} : rest.substr(slash);
        const std::string_view tail = (slash == std::string_view::npos) ? std::string_view{} : rest.substr(slash + 1);
        if (dmg_resolver_ && !name.empty()) {
            VfsResolution dmg_res{};
            if (dmg_resolver_(name, sub, dmg_res)) {
                dmg_res.kind = VfsTargetKind::KernelDmg;
                if (dmg_res.darwin_path.empty()) {
                    dmg_res.darwin_path = norm;
                }
                if (dmg_res.mount_point.empty()) {
                    dmg_res.mount_point = std::string(kVolumesPrefix) + std::string(name);
                }
                return dmg_res;
            }
        }
        // Single-letter /Volumes/<L>[/...] alias
        if (name.size() == 1 && std::isalpha(static_cast<unsigned char>(name[0]))) {
            const char letter = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
            const MountedDrive* found = nullptr;
            if (drives_cfg_.expose_in_volumes) {
                for (const auto& md : visible_drives_) {
                    if (md.letter == letter) {
                        found = &md;
                        break;
                    }
                }
            }
            VfsResolution res{};
            res.darwin_path = norm;
            res.drive_letter = letter;
            res.mount_point = std::string(kVolumesPrefix) + letter;
            if (found == nullptr) {
                res.kind = VfsTargetKind::HiddenDrive;
                return res;
            }
            std::string win_out = found->win_root;
            if (!tail.empty()) {
                for (char ch : tail) {
                    win_out.push_back(ch == '/' ? '\\' : ch);
                }
            }
            res.kind = VfsTargetKind::HostPath;
            res.win_path = std::move(win_out);
            res.read_only = found->read_only;
            return res;
        }
    }

    for (const auto& entry : mounts_) {
        bool matched = false;
        std::string_view tail;
        if (entry.darwin_prefix == "/") {
            matched = true;
            tail = std::string_view(norm).substr(1);
        } else if (norm == entry.darwin_prefix) {
            matched = true;
        } else if (norm.size() > entry.darwin_prefix.size() &&
                   norm.compare(0, entry.darwin_prefix.size(), entry.darwin_prefix) == 0 &&
                   norm[entry.darwin_prefix.size()] == '/') {
            matched = true;
            tail = std::string_view(norm).substr(entry.darwin_prefix.size() + 1);
        }

        if (!matched) {
            continue;
        }

        std::string out = entry.win_prefix;
        if (!tail.empty()) {
            if (!out.empty() && out.back() != '\\') {
                out.push_back('\\');
            }
            std::size_t pos = 0;
            bool first = true;
            while (pos < tail.size()) {
                const std::size_t next = tail.find('/', pos);
                const std::string_view comp = (next == std::string_view::npos)
                    ? tail.substr(pos)
                    : tail.substr(pos, next - pos);
                if (!first) {
                    out.push_back('\\');
                }
                first = false;
                if (entry.is_root_scoped) {
                    out += escape_pua_component(comp);
                } else {
                    out.append(comp);
                }
                if (next == std::string_view::npos) {
                    break;
                }
                pos = next + 1;
            }
        }

        VfsResolution res{};
        res.kind = VfsTargetKind::HostPath;
        res.darwin_path = norm;
        res.win_path = std::move(out);
        res.mount_point = entry.darwin_prefix;
        return res;
    }

    return Status::Error(ErrorCode::NotFound, "No VFS mount matched Darwin path");
}

Result<std::string> UnifiedVfs::resolve_win_to_darwin(std::string_view win_path) const {
    if (mounts_.empty()) {
        return Status::Error(ErrorCode::InternalError, "UnifiedVfs is not initialized");
    }

    const std::string norm_win = normalize_win_seps(win_path);

    const MountEntry* best = nullptr;
    for (const auto& entry : mounts_) {
        const std::string prefix = strip_trailing_sep(entry.win_prefix);
        if (!starts_with_icase(norm_win, prefix)) {
            continue;
        }
        const bool boundary_ok =
            (norm_win.size() == prefix.size()) ||
            (!prefix.empty() && prefix.back() == '\\') ||
            (norm_win[prefix.size()] == '\\');
        if (!boundary_ok) {
            continue;
        }
        if (best == nullptr || entry.win_prefix.size() > best->win_prefix.size()) {
            best = &entry;
        }
    }

    if (best == nullptr) {
        return Status::Error(ErrorCode::NotFound, "No VFS mount matched Windows path");
    }

    const std::string prefix = strip_trailing_sep(best->win_prefix);
    std::string_view tail = std::string_view(norm_win).substr(prefix.size());
    if (!tail.empty() && tail.front() == '\\') {
        tail.remove_prefix(1);
    }

    std::string out = best->darwin_prefix;
    if (!tail.empty()) {
        if (out.back() != '/') {
            out.push_back('/');
        }
        std::size_t pos = 0;
        bool first = true;
        while (pos < tail.size()) {
            const std::size_t next = tail.find('\\', pos);
            const std::string_view comp = (next == std::string_view::npos)
                ? tail.substr(pos)
                : tail.substr(pos, next - pos);
            if (!first) {
                out.push_back('/');
            }
            first = false;
            if (best->is_root_scoped) {
                out += unescape_pua_component(comp);
            } else {
                out.append(comp);
            }
            if (next == std::string_view::npos) {
                break;
            }
            pos = next + 1;
        }
    }

    return out;
}

Status set_xattr(std::string_view win_path,
                 std::string_view name,
                 const std::uint8_t* data,
                 std::size_t size) {
    if (win_path.empty() || name.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "win_path and name must not be empty");
    }
    const std::wstring stream = xattr_stream_path(win_path, name);
    HANDLE h = CreateFileW(
        stream.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return Status::Error(ErrorCode::OsError, "CreateFileW failed for xattr ADS", GetLastError());
    }
    DWORD written = 0;
    BOOL ok = TRUE;
    if (size > 0 && data != nullptr) {
        ok = WriteFile(h, data, static_cast<DWORD>(size), &written, nullptr);
    }
    const DWORD err = ok ? 0u : GetLastError();
    CloseHandle(h);
    if (!ok || written != static_cast<DWORD>(size)) {
        return Status::Error(ErrorCode::OsError, "WriteFile failed for xattr ADS", err);
    }
    return Status::Ok();
}

Result<std::vector<std::uint8_t>> get_xattr(std::string_view win_path,
                                            std::string_view name) {
    if (win_path.empty() || name.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "win_path and name must not be empty");
    }
    const std::wstring stream = xattr_stream_path(win_path, name);
    HANDLE h = CreateFileW(
        stream.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return Status::Error(ErrorCode::NotFound, "xattr not found", err);
        }
        return Status::Error(ErrorCode::OsError, "CreateFileW failed reading xattr ADS", err);
    }
    LARGE_INTEGER li{};
    if (!GetFileSizeEx(h, &li)) {
        const DWORD err = GetLastError();
        CloseHandle(h);
        return Status::Error(ErrorCode::OsError, "GetFileSizeEx failed for xattr ADS", err);
    }
    std::vector<std::uint8_t> buf(static_cast<std::size_t>(li.QuadPart));
    if (!buf.empty()) {
        DWORD read_bytes = 0;
        const BOOL ok = ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &read_bytes, nullptr);
        if (!ok || read_bytes != static_cast<DWORD>(buf.size())) {
            const DWORD err = GetLastError();
            CloseHandle(h);
            return Status::Error(ErrorCode::OsError, "ReadFile failed for xattr ADS", err);
        }
    }
    CloseHandle(h);
    return buf;
}

Result<std::vector<std::string>> list_xattr(std::string_view win_path) {
    if (win_path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "win_path must not be empty");
    }
    const std::wstring wpath = utf8_to_wide(win_path);
    WIN32_FIND_STREAM_DATA data{};
    HANDLE h = FindFirstStreamW(wpath.c_str(), FindStreamInfoStandard, &data, 0);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_HANDLE_EOF) {
            return std::vector<std::string>{};
        }
        return Status::Error(ErrorCode::OsError, "FindFirstStreamW failed", err);
    }

    std::vector<std::string> names;
    constexpr std::string_view kPrefix = ":winxnu.xattr.";
    constexpr std::string_view kSuffix = ":$DATA";
    do {
        std::string s = wide_to_utf8(data.cStreamName);
        if (s.starts_with(kPrefix) && s.ends_with(kSuffix)) {
            const std::size_t hex_len = s.size() - kPrefix.size() - kSuffix.size();
            const std::string_view hex_part = std::string_view(s).substr(kPrefix.size(), hex_len);
            std::string decoded;
            if (hex_decode(hex_part, decoded)) {
                names.push_back(std::move(decoded));
            }
        }
    } while (FindNextStreamW(h, &data));

    FindClose(h);
    return names;
}

Status remove_xattr(std::string_view win_path, std::string_view name) {
    if (win_path.empty() || name.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "win_path and name must not be empty");
    }
    const std::wstring stream = xattr_stream_path(win_path, name);
    if (!DeleteFileW(stream.c_str())) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND) {
            return Status::Error(ErrorCode::NotFound, "xattr not found", err);
        }
        return Status::Error(ErrorCode::OsError, "DeleteFileW failed for xattr ADS", err);
    }
    return Status::Ok();
}

Status set_posix_meta(std::string_view win_path, const PosixMeta& meta) {
    if (win_path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "win_path must not be empty");
    }
    const std::wstring stream = utf8_to_wide(std::string(win_path) + ":winxnu.meta");
    HANDLE h = CreateFileW(
        stream.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return Status::Error(ErrorCode::OsError, "CreateFileW failed for posix meta ADS", GetLastError());
    }
    MetaDiskRecord rec{};
    rec.meta = meta;
    DWORD written = 0;
    const BOOL ok = WriteFile(h, &rec, static_cast<DWORD>(sizeof(rec)), &written, nullptr);
    const DWORD err = ok ? 0u : GetLastError();
    CloseHandle(h);
    if (!ok || written != sizeof(rec)) {
        return Status::Error(ErrorCode::OsError, "WriteFile failed for posix meta ADS", err);
    }
    return Status::Ok();
}

Result<PosixMeta> get_posix_meta(std::string_view win_path) {
    if (win_path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "win_path must not be empty");
    }
    const std::wstring stream = utf8_to_wide(std::string(win_path) + ":winxnu.meta");
    HANDLE h = CreateFileW(
        stream.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) {
            return Status::Error(ErrorCode::NotFound, "posix meta ADS not found", err);
        }
        return Status::Error(ErrorCode::OsError, "CreateFileW failed reading posix meta ADS", err);
    }
    MetaDiskRecord rec{};
    DWORD read_bytes = 0;
    const BOOL ok = ReadFile(h, &rec, static_cast<DWORD>(sizeof(rec)), &read_bytes, nullptr);
    const DWORD err = ok ? 0u : GetLastError();
    CloseHandle(h);
    if (!ok || read_bytes != sizeof(rec) || rec.magic != kMetaMagic || rec.version != kMetaVersion) {
        return Status::Error(ErrorCode::IoError, "Invalid posix meta ADS record", err);
    }
    return rec.meta;
}

} // namespace winxnu::pal
