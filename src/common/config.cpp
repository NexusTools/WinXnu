#include "common/config.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <sstream>
#include <string_view>

namespace winxnu {

namespace {

char normalize_drive_letter(char letter) noexcept {
    const unsigned char uc = static_cast<unsigned char>(letter);
    if (std::isalpha(uc)) {
        return static_cast<char>(std::toupper(uc));
    }
    return '\0';
}

std::string_view trim_ascii(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) {
        sv.remove_suffix(1);
    }
    return sv;
}

std::string to_lower_ascii(std::string_view sv) {
    std::string out(sv);
    for (char& ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

bool parse_bool_value(std::string_view val, bool& out) noexcept {
    const std::string lower = to_lower_ascii(trim_ascii(val));
    if (lower == "true" || lower == "1" || lower == "yes" || lower == "on") {
        out = true;
        return true;
    }
    if (lower == "false" || lower == "0" || lower == "no" || lower == "off") {
        out = false;
        return true;
    }
    return false;
}

Status apply_drive_letter_list(std::string_view list,
                               WindowsDrivesConfig& cfg,
                               int visible_opt,
                               int read_only_opt) {
    std::size_t pos = 0;
    while (pos <= list.size()) {
        const std::size_t comma = list.find(',', pos);
        const std::string_view tok = trim_ascii(
            comma == std::string_view::npos ? list.substr(pos) : list.substr(pos, comma - pos));
        if (!tok.empty()) {
            if (tok.size() != 1) {
                return Status::Error(ErrorCode::InvalidArgument, "drive list entries must be single ASCII letters");
            }
            const char letter = normalize_drive_letter(tok[0]);
            if (letter == '\0') {
                return Status::Error(ErrorCode::InvalidArgument, "invalid drive letter in list");
            }
            if (visible_opt >= 0) {
                cfg.set_drive_visibility(letter, visible_opt != 0);
            }
            if (read_only_opt >= 0) {
                cfg.set_drive_read_only(letter, read_only_opt != 0);
            }
        }
        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1;
    }
    return Status::Ok();
}

bool is_valid_session_name(std::string_view name) noexcept {
    if (name.empty()) {
        return false;
    }
    for (char c : name) {
        const bool ok = (c >= 'a' && c <= 'z')
            || (c >= 'A' && c <= 'Z')
            || (c >= '0' && c <= '9')
            || c == '-' || c == '_' || c == '.';
        if (!ok) {
            return false;
        }
    }
    return true;
}

bool take_value(int argc, const char* const* argv, int& i, std::string_view opt, std::string_view& out) noexcept {
    std::string_view arg(argv[i]);
    if (arg == opt) {
        if (i + 1 >= argc || argv[i + 1] == nullptr) {
            return false;
        }
        out = argv[++i];
        return true;
    }
    if (arg.starts_with(opt) && arg.size() > opt.size() && arg[opt.size()] == '=') {
        out = arg.substr(opt.size() + 1);
        return true;
    }
    return false;
}

} // namespace

bool WindowsDrivesConfig::is_drive_visible(char letter) const noexcept {
    const char norm = normalize_drive_letter(letter);
    if (norm == '\0') {
        return false;
    }
    for (const auto& rule : rules) {
        if (normalize_drive_letter(rule.letter) == norm) {
            return rule.visible;
        }
    }
    return default_visible;
}

bool WindowsDrivesConfig::is_drive_read_only(char letter) const noexcept {
    const char norm = normalize_drive_letter(letter);
    if (norm == '\0') {
        return default_read_only;
    }
    for (const auto& rule : rules) {
        if (normalize_drive_letter(rule.letter) == norm) {
            return rule.read_only;
        }
    }
    return default_read_only;
}

void WindowsDrivesConfig::set_drive_policy(char letter, bool visible, bool read_only) {
    const char norm = normalize_drive_letter(letter);
    if (norm == '\0') {
        return;
    }
    for (auto& rule : rules) {
        if (normalize_drive_letter(rule.letter) == norm) {
            rule.letter = norm;
            rule.visible = visible;
            rule.read_only = read_only;
            return;
        }
    }
    rules.push_back(DriveRule{norm, visible, read_only});
}

void WindowsDrivesConfig::set_drive_visibility(char letter, bool visible) {
    const char norm = normalize_drive_letter(letter);
    if (norm == '\0') {
        return;
    }
    for (auto& rule : rules) {
        if (normalize_drive_letter(rule.letter) == norm) {
            rule.letter = norm;
            rule.visible = visible;
            return;
        }
    }
    rules.push_back(DriveRule{norm, visible, default_read_only});
}

void WindowsDrivesConfig::set_drive_read_only(char letter, bool read_only) {
    const char norm = normalize_drive_letter(letter);
    if (norm == '\0') {
        return;
    }
    for (auto& rule : rules) {
        if (normalize_drive_letter(rule.letter) == norm) {
            rule.letter = norm;
            rule.read_only = read_only;
            return;
        }
    }
    rules.push_back(DriveRule{norm, default_visible, read_only});
}

Status parse_drives_config(std::string_view text, WindowsDrivesConfig& out) {
    std::size_t line_start = 0;
    while (line_start <= text.size()) {
        const std::size_t nl = text.find('\n', line_start);
        std::string_view line = (nl == std::string_view::npos)
            ? text.substr(line_start)
            : text.substr(line_start, nl - line_start);

        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        const std::size_t hash = line.find('#');
        if (hash != std::string_view::npos) {
            line = line.substr(0, hash);
        }
        line = trim_ascii(line);

        if (!line.empty()) {
            const std::size_t eq = line.find('=');
            if (eq == std::string_view::npos) {
                return Status::Error(ErrorCode::InvalidArgument, "drives.conf line missing '='");
            }
            const std::string key = to_lower_ascii(trim_ascii(line.substr(0, eq)));
            const std::string_view raw_val = trim_ascii(line.substr(eq + 1));

            if (key == "mount_root") {
                out.mount_root.assign(raw_val);
            } else if (key == "expose_in_volumes") {
                if (!parse_bool_value(raw_val, out.expose_in_volumes)) {
                    return Status::Error(ErrorCode::InvalidArgument, "invalid expose_in_volumes value");
                }
            } else if (key == "default_visible") {
                if (!parse_bool_value(raw_val, out.default_visible)) {
                    return Status::Error(ErrorCode::InvalidArgument, "invalid default_visible value");
                }
            } else if (key == "default_read_only") {
                if (!parse_bool_value(raw_val, out.default_read_only)) {
                    return Status::Error(ErrorCode::InvalidArgument, "invalid default_read_only value");
                }
            } else if (key.starts_with("drive.") && key.size() == 7) {
                const char letter = normalize_drive_letter(key[6]);
                if (letter == '\0') {
                    return Status::Error(ErrorCode::InvalidArgument, "invalid drive letter in drives.conf");
                }
                bool visible = out.default_visible;
                bool read_only = out.default_read_only;
                std::size_t pos = 0;
                while (pos <= raw_val.size()) {
                    const std::size_t comma = raw_val.find(',', pos);
                    const std::string tok = to_lower_ascii(trim_ascii(
                        comma == std::string_view::npos ? raw_val.substr(pos) : raw_val.substr(pos, comma - pos)));
                    if (!tok.empty()) {
                        if (tok == "rw" || tok == "readwrite") {
                            visible = true;
                            read_only = false;
                        } else if (tok == "ro" || tok == "readonly") {
                            read_only = true;
                        } else if (tok == "visible") {
                            visible = true;
                        } else if (tok == "hidden") {
                            visible = false;
                        } else {
                            return Status::Error(ErrorCode::InvalidArgument, "unknown drive policy token: " + tok);
                        }
                    }
                    if (comma == std::string_view::npos) {
                        break;
                    }
                    pos = comma + 1;
                }
                out.set_drive_policy(letter, visible, read_only);
            } else {
                return Status::Error(ErrorCode::InvalidArgument, "unknown drives.conf key: " + key);
            }
        }

        if (nl == std::string_view::npos) {
            break;
        }
        line_start = nl + 1;
    }

    return Status::Ok();
}

std::string serialize_drives_config(const WindowsDrivesConfig& cfg) {
    std::ostringstream oss;
    oss << "mount_root = " << cfg.mount_root << "\n";
    oss << "expose_in_volumes = " << (cfg.expose_in_volumes ? "true" : "false") << "\n";
    oss << "default_visible = " << (cfg.default_visible ? "true" : "false") << "\n";
    oss << "default_read_only = " << (cfg.default_read_only ? "true" : "false") << "\n";
    for (const auto& rule : cfg.rules) {
        const char letter = normalize_drive_letter(rule.letter);
        if (letter == '\0') {
            continue;
        }
        oss << "drive." << letter << " = ";
        if (!rule.visible) {
            oss << "hidden";
            if (rule.read_only) {
                oss << ",ro";
            }
        } else if (rule.read_only) {
            oss << "ro";
        } else {
            oss << "rw";
        }
        oss << "\n";
    }
    return oss.str();
}

Status load_drives_config_file(const std::string& path, WindowsDrivesConfig& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return Status::Error(ErrorCode::NotFound, "failed to open drives config file: " + path);
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return parse_drives_config(oss.str(), out);
}

Status save_drives_config_file(const std::string& path, const WindowsDrivesConfig& cfg) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        return Status::Error(ErrorCode::IoError, "failed to write drives config file: " + path);
    }
    const std::string text = serialize_drives_config(cfg);
    ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!ofs.good()) {
        return Status::Error(ErrorCode::IoError, "failed to flush drives config file: " + path);
    }
    return Status::Ok();
}

namespace {

bool equals_ignore_case(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

bool parse_hex_u16(std::string_view sv, std::uint16_t& out) noexcept {
    if (sv.empty() || sv.size() > 4) {
        return false;
    }
    std::uint32_t v = 0;
    for (char ch : sv) {
        v <<= 4;
        if (ch >= '0' && ch <= '9') {
            v |= static_cast<std::uint32_t>(ch - '0');
        } else if (ch >= 'a' && ch <= 'f') {
            v |= static_cast<std::uint32_t>(10 + ch - 'a');
        } else if (ch >= 'A' && ch <= 'F') {
            v |= static_cast<std::uint32_t>(10 + ch - 'A');
        } else {
            return false;
        }
    }
    out = static_cast<std::uint16_t>(v);
    return true;
}

bool parse_vid_pid_pair(std::string_view sv, std::uint16_t& out_vid, std::uint16_t& out_pid) noexcept {
    const std::size_t colon = sv.find(':');
    if (colon == std::string_view::npos) {
        return false;
    }
    return parse_hex_u16(trim_ascii(sv.substr(0, colon)), out_vid) &&
           parse_hex_u16(trim_ascii(sv.substr(colon + 1)), out_pid);
}

std::string format_hex4(std::uint16_t v) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out(4, '0');
    out[0] = kHex[(v >> 12) & 0xFu];
    out[1] = kHex[(v >> 8) & 0xFu];
    out[2] = kHex[(v >> 4) & 0xFu];
    out[3] = kHex[v & 0xFu];
    return out;
}

} // namespace

bool UsbPassthroughConfig::is_device_passthrough_enabled(
    std::uint16_t vid, std::uint16_t pid, std::string_view instance_id) const noexcept {
    if (!enabled) {
        return false;
    }
    // Prefer exact instance_id match first.
    if (!instance_id.empty()) {
        for (const auto& rule : rules) {
            if (rule.vendor_id == vid && rule.product_id == pid &&
                !rule.instance_id.empty() && equals_ignore_case(rule.instance_id, instance_id)) {
                return rule.passthrough;
            }
        }
    }
    // Fall back to VID:PID wildcard rule (empty instance_id).
    for (const auto& rule : rules) {
        if (rule.vendor_id == vid && rule.product_id == pid && rule.instance_id.empty()) {
            return rule.passthrough;
        }
    }
    return false;
}

void UsbPassthroughConfig::set_device_passthrough(
    std::uint16_t vid, std::uint16_t pid, bool passthrough,
    std::string_view instance_id, std::string_view label, bool auto_attach) {
    for (auto& rule : rules) {
        if (rule.vendor_id == vid && rule.product_id == pid &&
            equals_ignore_case(rule.instance_id, instance_id)) {
            rule.passthrough = passthrough;
            rule.auto_attach = auto_attach;
            if (!label.empty()) {
                rule.label.assign(label);
            }
            return;
        }
    }
    UsbDeviceRule r;
    r.vendor_id = vid;
    r.product_id = pid;
    r.instance_id.assign(instance_id);
    r.label.assign(label);
    r.passthrough = passthrough;
    r.auto_attach = auto_attach;
    rules.push_back(std::move(r));
}

void UsbPassthroughConfig::remove_device_rule(
    std::uint16_t vid, std::uint16_t pid, std::string_view instance_id) {
    rules.erase(
        std::remove_if(rules.begin(), rules.end(), [&](const UsbDeviceRule& r) {
            return r.vendor_id == vid && r.product_id == pid &&
                   equals_ignore_case(r.instance_id, instance_id);
        }),
        rules.end());
}

Status parse_usb_config(std::string_view text, UsbPassthroughConfig& out) {
    std::size_t line_start = 0;
    while (line_start <= text.size()) {
        const std::size_t nl = text.find('\n', line_start);
        std::string_view line = (nl == std::string_view::npos)
            ? text.substr(line_start)
            : text.substr(line_start, nl - line_start);
        if (!line.empty() && line.back() == '\r') {
            line.remove_suffix(1);
        }
        const std::size_t hash = line.find('#');
        if (hash != std::string_view::npos) {
            line = line.substr(0, hash);
        }
        line = trim_ascii(line);

        if (!line.empty()) {
            const std::size_t eq = line.find('=');
            if (eq == std::string_view::npos) {
                return Status::Error(ErrorCode::InvalidArgument, "usb.conf line missing '='");
            }
            const std::string key = to_lower_ascii(trim_ascii(line.substr(0, eq)));
            const std::string_view raw_val = trim_ascii(line.substr(eq + 1));

            if (key == "enabled") {
                if (!parse_bool_value(raw_val, out.enabled)) {
                    return Status::Error(ErrorCode::InvalidArgument, "invalid enabled value");
                }
            } else if (key == "allow_hid") {
                if (!parse_bool_value(raw_val, out.allow_hid)) {
                    return Status::Error(ErrorCode::InvalidArgument, "invalid allow_hid value");
                }
            } else if (key.starts_with("device.")) {
                const std::string_view spec = std::string_view(key).substr(7);
                std::uint16_t vid = 0;
                std::uint16_t pid = 0;
                if (!parse_vid_pid_pair(spec, vid, pid)) {
                    return Status::Error(ErrorCode::InvalidArgument, "invalid device VID:PID in usb.conf");
                }
                bool passthrough = false;
                bool auto_attach = true;
                std::string instance_id;
                std::string label;
                std::size_t pos = 0;
                while (pos <= raw_val.size()) {
                    const std::size_t comma = raw_val.find(',', pos);
                    const std::string_view tok = trim_ascii(
                        comma == std::string_view::npos ? raw_val.substr(pos) : raw_val.substr(pos, comma - pos));
                    const std::string lower_tok = to_lower_ascii(tok);
                    if (!tok.empty()) {
                        if (lower_tok == "allow" || lower_tok == "enable" || lower_tok == "true" || lower_tok == "passthrough") {
                            passthrough = true;
                        } else if (lower_tok == "deny" || lower_tok == "disable" || lower_tok == "false") {
                            passthrough = false;
                        } else if (lower_tok == "auto") {
                            auto_attach = true;
                        } else if (lower_tok == "manual") {
                            auto_attach = false;
                        } else if (lower_tok.starts_with("instance=")) {
                            instance_id.assign(tok.substr(9));
                        } else if (lower_tok.starts_with("label=")) {
                            label.assign(tok.substr(6));
                        } else {
                            return Status::Error(ErrorCode::InvalidArgument, "unknown usb.conf token: " + std::string(tok));
                        }
                    }
                    if (comma == std::string_view::npos) {
                        break;
                    }
                    pos = comma + 1;
                }
                out.set_device_passthrough(vid, pid, passthrough, instance_id, label, auto_attach);
            } else {
                return Status::Error(ErrorCode::InvalidArgument, "unknown usb.conf key: " + key);
            }
        }
        if (nl == std::string_view::npos) {
            break;
        }
        line_start = nl + 1;
    }
    return Status::Ok();
}

std::string serialize_usb_config(const UsbPassthroughConfig& cfg) {
    std::ostringstream oss;
    oss << "enabled = " << (cfg.enabled ? "true" : "false") << "\n";
    oss << "allow_hid = " << (cfg.allow_hid ? "true" : "false") << "\n";
    for (const auto& rule : cfg.rules) {
        oss << "device." << format_hex4(rule.vendor_id) << ":" << format_hex4(rule.product_id) << " = ";
        oss << (rule.passthrough ? "allow" : "deny");
        oss << (rule.auto_attach ? ",auto" : ",manual");
        if (!rule.instance_id.empty()) {
            oss << ",instance=" << rule.instance_id;
        }
        if (!rule.label.empty()) {
            oss << ",label=" << rule.label;
        }
        oss << "\n";
    }
    return oss.str();
}

Status load_usb_config_file(const std::string& path, UsbPassthroughConfig& out) {
    std::ifstream ifs(path, std::ios::binary);
    if (!ifs.is_open()) {
        return Status::Error(ErrorCode::NotFound, "failed to open usb config file: " + path);
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    return parse_usb_config(oss.str(), out);
}

Status save_usb_config_file(const std::string& path, const UsbPassthroughConfig& cfg) {
    std::ofstream ofs(path, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        return Status::Error(ErrorCode::IoError, "failed to write usb config file: " + path);
    }
    const std::string text = serialize_usb_config(cfg);
    ofs.write(text.data(), static_cast<std::streamsize>(text.size()));
    if (!ofs.good()) {
        return Status::Error(ErrorCode::IoError, "failed to flush usb config file: " + path);
    }
    return Status::Ok();
}

Status validate_config(const SessionConfig& cfg) {
    if (!is_valid_session_name(cfg.session_name)) {
        return Status::Error(
            ErrorCode::InvalidArgument,
            "session_name must be non-empty and contain only [A-Za-z0-9._-]");
    }
    if (cfg.gpu_backend != GpuBackend::SoftwareDComp && cfg.gpu_backend != GpuBackend::Vulkan) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid gpu_backend value");
    }
    const std::string& mr = cfg.windows_drives.mount_root;
    if (mr.empty() || mr.front() != '/' || mr == "/" || mr.find('\\') != std::string::npos) {
        return Status::Error(
            ErrorCode::InvalidArgument,
            "windows_drives.mount_root must be non-empty, start with '/', not equal '/', and not contain '\\'");
    }
    return Status::Ok();
}

Result<SessionConfig> parse_session_args(int argc, const char* const* argv) {
    SessionConfig cfg;

    for (int i = 1; i < argc; ++i) {
        if (argv[i] == nullptr) {
            continue;
        }
        std::string_view arg(argv[i]);
        std::string_view val;

        if (arg.starts_with("--root")) {
            if (!take_value(argc, argv, i, "--root", val) || val.empty()) {
                return Status::Error(ErrorCode::InvalidArgument, "--root requires a non-empty path");
            }
            cfg.root_path.assign(val);
        } else if (arg.starts_with("--session")) {
            if (!take_value(argc, argv, i, "--session", val)) {
                return Status::Error(ErrorCode::InvalidArgument, "--session requires a name");
            }
            cfg.session_name.assign(val);
        } else if (arg == "--isolate-library") {
            cfg.isolate_library = true;
        } else if (arg == "--no-isolate-library") {
            cfg.isolate_library = false;
        } else if (arg == "--dmg-mount-and-open") {
            cfg.dmg_mount_and_open = true;
        } else if (arg == "--no-dmg-mount-and-open") {
            cfg.dmg_mount_and_open = false;
        } else if (arg == "--native-frame") {
            cfg.native_frame = true;
        } else if (arg == "--no-native-frame") {
            cfg.native_frame = false;
        } else if (arg == "--swap-ctrl-cmd") {
            cfg.swap_ctrl_cmd = true;
        } else if (arg == "--no-swap-ctrl-cmd") {
            cfg.swap_ctrl_cmd = false;
        } else if (arg.starts_with("--windows-mount")) {
            if (!take_value(argc, argv, i, "--windows-mount", val) || val.empty()) {
                return Status::Error(ErrorCode::InvalidArgument, "--windows-mount requires a path");
            }
            cfg.windows_drives.mount_root.assign(val);
        } else if (arg == "--no-volumes-drives") {
            cfg.windows_drives.expose_in_volumes = false;
        } else if (arg.starts_with("--drives-visible")) {
            if (!take_value(argc, argv, i, "--drives-visible", val)) {
                return Status::Error(ErrorCode::InvalidArgument, "--drives-visible requires a drive list");
            }
            const Status st = apply_drive_letter_list(val, cfg.windows_drives, 1, -1);
            if (!st.ok()) return st;
        } else if (arg.starts_with("--drives-hide")) {
            if (!take_value(argc, argv, i, "--drives-hide", val)) {
                return Status::Error(ErrorCode::InvalidArgument, "--drives-hide requires a drive list");
            }
            const Status st = apply_drive_letter_list(val, cfg.windows_drives, 0, -1);
            if (!st.ok()) return st;
        } else if (arg.starts_with("--drives-ro")) {
            if (!take_value(argc, argv, i, "--drives-ro", val)) {
                return Status::Error(ErrorCode::InvalidArgument, "--drives-ro requires a drive list");
            }
            const Status st = apply_drive_letter_list(val, cfg.windows_drives, -1, 1);
            if (!st.ok()) return st;
        } else if (arg.starts_with("--drives-rw")) {
            if (!take_value(argc, argv, i, "--drives-rw", val)) {
                return Status::Error(ErrorCode::InvalidArgument, "--drives-rw requires a drive list");
            }
            const Status st = apply_drive_letter_list(val, cfg.windows_drives, -1, 0);
            if (!st.ok()) return st;
        } else if (arg == "--drives-default-ro") {
            cfg.windows_drives.default_read_only = true;
        } else if (arg.starts_with("--drives-config")) {
            if (!take_value(argc, argv, i, "--drives-config", val) || val.empty()) {
                return Status::Error(ErrorCode::InvalidArgument, "--drives-config requires a file path");
            }
            const Status st = load_drives_config_file(std::string(val), cfg.windows_drives);
            if (!st.ok()) return st;
        } else if (arg.starts_with("--gpu")) {
            if (!take_value(argc, argv, i, "--gpu", val)) {
                return Status::Error(ErrorCode::InvalidArgument, "--gpu requires software|vulkan");
            }
            if (val == "software" || val == "dcomp" || val == "software-dcomp") {
                cfg.gpu_backend = GpuBackend::SoftwareDComp;
            } else if (val == "vulkan") {
                cfg.gpu_backend = GpuBackend::Vulkan;
            } else {
                return Status::Error(ErrorCode::InvalidArgument, "unknown --gpu backend value");
            }
        } else {
            return Status::Error(
                ErrorCode::InvalidArgument,
                std::string("unknown option: ") + std::string(arg));
        }
    }

    const Status valid = validate_config(cfg);
    if (!valid.ok()) {
        return valid;
    }
    return cfg;
}

} // namespace winxnu
