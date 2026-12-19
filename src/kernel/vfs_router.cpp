// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/vfs_router.h"

#include "fs_images/apfs_rw.h"
#include "kernel/dmg_vfs.h"
#include "pal/fs_win.h"

#include <vector>

namespace winxnu::kernel {

namespace {

bool ichar_eq(char a, char b) noexcept {
    const unsigned char ua = static_cast<unsigned char>(a);
    const unsigned char ub = static_cast<unsigned char>(b);
    const unsigned char la = (ua >= 'A' && ua <= 'Z') ? static_cast<unsigned char>(ua + 32) : ua;
    const unsigned char lb = (ub >= 'A' && ub <= 'Z') ? static_cast<unsigned char>(ub + 32) : ub;
    return la == lb;
}

bool iprefix_boundary(std::string_view path, std::string_view prefix) noexcept {
    if (path.size() < prefix.size()) {
        return false;
    }
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        if (!ichar_eq(path[i], prefix[i])) {
            return false;
        }
    }
    return path.size() == prefix.size() || path[prefix.size()] == '/';
}

} // namespace

VfsRouter::VfsRouter(pal::UnifiedVfs* vfs, DmgVfs* dmg_vfs, fs::ApfsRwContainer* apfs)
    : vfs_(vfs), dmg_vfs_(dmg_vfs), apfs_(apfs) {}

std::string VfsRouter::normalize_path(std::string_view path, std::string_view cwd) {
    std::string combined;
    if (path.empty()) {
        combined = cwd.empty() ? "/" : std::string(cwd);
    } else if (path.front() == '/') {
        combined = std::string(path);
    } else {
        if (cwd.empty() || cwd.front() != '/') {
            combined = "/";
            combined.append(cwd);
        } else {
            combined = std::string(cwd);
        }
        if (combined.back() != '/') {
            combined.push_back('/');
        }
        combined.append(path);
    }

    std::vector<std::string_view> parts;
    std::size_t pos = 0;
    while (pos < combined.size()) {
        while (pos < combined.size() && combined[pos] == '/') {
            ++pos;
        }
        if (pos >= combined.size()) {
            break;
        }
        const std::size_t end = combined.find('/', pos);
        const std::string_view seg = (end == std::string_view::npos)
                                         ? std::string_view(combined).substr(pos)
                                         : std::string_view(combined).substr(pos, end - pos);
        if (seg == ".") {
            // skip
        } else if (seg == "..") {
            if (!parts.empty()) {
                parts.pop_back();
            }
        } else {
            parts.push_back(seg);
        }
        pos = (end == std::string_view::npos) ? combined.size() : end + 1;
    }

    if (parts.empty()) {
        return "/";
    }

    std::string out;
    for (const auto seg : parts) {
        out.push_back('/');
        out.append(seg);
    }
    return out;
}

bool VfsRouter::is_under_prefix(std::string_view path, std::string_view prefix) noexcept {
    if (path.size() < prefix.size()) {
        return false;
    }
    if (path.substr(0, prefix.size()) != prefix) {
        return false;
    }
    return path.size() == prefix.size() || path[prefix.size()] == '/';
}

bool VfsRouter::is_library_path(std::string_view path, std::string_view win_user) noexcept {
    if (win_user.empty()) {
        return false;
    }
    std::string lib_prefix = "/Users/";
    lib_prefix.append(win_user);
    lib_prefix.append("/Library");
    return iprefix_boundary(path, lib_prefix);
}

bool VfsRouter::is_overlay_user_path(std::string_view path, std::string_view win_user) noexcept {
    if (win_user.empty()) {
        return false;
    }
    std::string user_prefix = "/Users/";
    user_prefix.append(win_user);
    return iprefix_boundary(path, user_prefix);
}

VfsRoute VfsRouter::route(std::string_view path, std::string_view cwd) const {
    VfsRoute out;
    out.darwin_path = normalize_path(path, cwd);

    // 1. Synthetic /dev/*
    if (out.darwin_path == "/dev" || is_under_prefix(out.darwin_path, "/dev")) {
        out.kind = VfsRouteKind::SyntheticDev;
        out.dev_name = out.darwin_path;
        return out;
    }

    // 2. Exact /Volumes
    if (out.darwin_path == "/Volumes") {
        out.kind = VfsRouteKind::VolumesRoot;
        out.read_only = true;
        return out;
    }

    // 3. <windows_mount_root> (default "/Windows")
    const std::string win_mount_root =
        (vfs_ != nullptr && !vfs_->drives_config().mount_root.empty())
            ? normalize_path(vfs_->drives_config().mount_root, "/")
            : std::string("/Windows");
    if (out.darwin_path == win_mount_root) {
        out.kind = VfsRouteKind::WindowsRoot;
        out.read_only = true;
        return out;
    }
    if (is_under_prefix(out.darwin_path, win_mount_root)) {
        if (vfs_ != nullptr) {
            auto res = vfs_->resolve_darwin_to_win(out.darwin_path);
            if (res.ok() && res.value().kind == pal::VfsTargetKind::HostPath) {
                out.kind = VfsRouteKind::HostOverlay;
                out.win_path = res.value().win_path;
                out.read_only = res.value().read_only;
                out.drive_letter = res.value().drive_letter;
                return out;
            }
        }
        // HiddenDrive or not found under <windows_mount_root> — NEVER fall through to APFS.
        out.kind = VfsRouteKind::Hidden;
        return out;
    }

    // 4. /Volumes/<Name>[/...]
    if (is_under_prefix(out.darwin_path, "/Volumes") && out.darwin_path.size() > 9) {
        const std::string_view rest = std::string_view(out.darwin_path).substr(9); // after "/Volumes/"
        const std::size_t slash = rest.find('/');
        const std::string_view vol_name = (slash == std::string_view::npos)
                                              ? rest
                                              : rest.substr(0, slash);
        const std::string_view sub_path = (slash == std::string_view::npos)
                                              ? std::string_view("/")
                                              : rest.substr(slash);

        // 4a. Check Mac-only mounted DMGs first.
        if (dmg_vfs_ != nullptr && dmg_vfs_->is_volume_mounted(vol_name)) {
            out.kind = VfsRouteKind::Dmg;
            out.dmg_volume = std::string(vol_name);
            out.dmg_rel_path = sub_path.empty() ? std::string("/") : std::string(sub_path);
            out.read_only = true;
            return out;
        }

        // 4b. Check UnifiedVfs host drive overlay (e.g. /Volumes/C -> C:\).
        if (vfs_ != nullptr) {
            auto res = vfs_->resolve_darwin_to_win(out.darwin_path);
            if (res.ok()) {
                if (res.value().kind == pal::VfsTargetKind::HostPath) {
                    out.kind = VfsRouteKind::HostOverlay;
                    out.win_path = res.value().win_path;
                    out.read_only = res.value().read_only;
                    out.drive_letter = res.value().drive_letter;
                    return out;
                }
                if (res.value().kind == pal::VfsTargetKind::HiddenDrive) {
                    out.kind = VfsRouteKind::Hidden;
                    return out;
                }
            }
        }
    }

    // 5. /Users/<win_user>[/...] overlay (EXCEPT ~/Library, which falls through to APFS Data!).
    if (vfs_ != nullptr && !vfs_->windows_user().empty()) {
        const std::string& win_user = vfs_->windows_user();
        if (is_library_path(out.darwin_path, win_user)) {
            out.kind = VfsRouteKind::Apfs;
            out.apfs_volume = "Data";
            out.apfs_path = out.darwin_path;
            return out;
        }
        if (is_overlay_user_path(out.darwin_path, win_user)) {
            auto res = vfs_->resolve_darwin_to_win(out.darwin_path);
            if (res.ok() && res.value().kind == pal::VfsTargetKind::HostPath) {
                out.kind = VfsRouteKind::HostOverlay;
                out.win_path = res.value().win_path;
                out.read_only = false;
                out.drive_letter = res.value().drive_letter;
                return out;
            }
        }
    }

    // 6. Default: single-file sparse RW APFS root container.
    out.kind = VfsRouteKind::Apfs;
    out.apfs_volume = "Data";
    out.apfs_path = out.darwin_path;
    return out;
}

} // namespace winxnu::kernel
