#pragma once

#include "common/config.h"
#include "common/status.h"

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace winxnu::pal {

enum class VfsTargetKind : std::uint8_t {
    HostPath = 0,
    SyntheticDev = 1,
    KernelDmg = 2,
    WindowsRootDir = 3,
    HiddenDrive = 4,
};

struct VfsResolution {
    VfsTargetKind kind = VfsTargetKind::HostPath;
    std::string darwin_path;
    std::string win_path;      // UTF-8 Windows path (empty for SyntheticDev/KernelDmg)
    std::string mount_point;   // Matched Darwin mount prefix
    bool read_only = false;
    char drive_letter = '\0';
};

struct MountedDrive {
    char letter = 'C';
    std::string win_root;
    bool read_only = false;
};

struct PosixMeta {
    std::uint32_t mode = 0100644u;
    std::uint32_t uid = 501u;
    std::uint32_t gid = 20u;
    std::uint32_t flags = 0u;
};

using DmgMountResolver = std::function<bool(std::string_view dmg_name,
                                            std::string_view sub_path,
                                            VfsResolution& out)>;

class UnifiedVfs {
public:
    UnifiedVfs() = default;

    // Initializes the mount table from SessionConfig and Windows Known Folders.
    [[nodiscard]] Status init(const SessionConfig& cfg);

    // Optional hook to resolve /Volumes/<DmgName>[/...] dynamically.
    void set_dmg_resolver(DmgMountResolver resolver);

    [[nodiscard]] const std::string& windows_user() const noexcept { return win_user_; }
    [[nodiscard]] const std::string& root_path() const noexcept { return root_path_; }
    [[nodiscard]] const WindowsDrivesConfig& drives_config() const noexcept { return drives_cfg_; }
    [[nodiscard]] const std::vector<MountedDrive>& visible_drives() const noexcept { return visible_drives_; }
    [[nodiscard]] Status update_drives_config(const WindowsDrivesConfig& cfg);

    [[nodiscard]] Result<VfsResolution> resolve_darwin_to_win(std::string_view darwin_path) const;

    // Longest-prefix reverse mapping from a Windows UTF-8 path back to a Darwin path.
    [[nodiscard]] Result<std::string> resolve_win_to_darwin(std::string_view win_path) const;

    // Reversible Unicode PUA escaping (U+F000 + ch) for NTFS-reserved chars :*?"<>|
    // Applied ONLY to path components inside <Root>.
    [[nodiscard]] static std::string escape_pua_component(std::string_view component);
    [[nodiscard]] static std::string unescape_pua_component(std::string_view component);

private:
    struct MountEntry {
        std::string darwin_prefix;
        std::string win_prefix;
        bool is_root_scoped = false; // If true, PUA-escape path components
    };

    void rebuild_drive_mounts();

    std::string win_user_;
    std::string root_path_;
    WindowsDrivesConfig drives_cfg_;
    std::vector<MountedDrive> visible_drives_;
    std::vector<MountEntry> base_mounts_;
    std::vector<MountEntry> mounts_;
    DmgMountResolver dmg_resolver_;
};

// Returns the current Windows username in UTF-8 (GetUserNameW).
[[nodiscard]] Result<std::string> current_windows_username();

// NTFS Alternate Data Stream (ADS) extended attributes (:winxnu.xattr.<hex>).
[[nodiscard]] Status set_xattr(std::string_view win_path,
                               std::string_view name,
                               const std::uint8_t* data,
                               std::size_t size);
[[nodiscard]] Result<std::vector<std::uint8_t>> get_xattr(std::string_view win_path,
                                                          std::string_view name);
[[nodiscard]] Result<std::vector<std::string>> list_xattr(std::string_view win_path);
[[nodiscard]] Status remove_xattr(std::string_view win_path, std::string_view name);

// POSIX metadata stored in :winxnu.meta NTFS ADS.
[[nodiscard]] Status set_posix_meta(std::string_view win_path, const PosixMeta& meta);
[[nodiscard]] Result<PosixMeta> get_posix_meta(std::string_view win_path);

} // namespace winxnu::pal
