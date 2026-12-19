#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "common/status.h"

namespace winxnu::shell {

struct StartMenuAppEntry {
    std::string bundle_id;
    std::wstring display_name;
    std::string darwin_app_path;
    std::filesystem::path icon_path; // Optional .ico path for shortcut icon.
    std::filesystem::path target_exe_override; // Optional native Windows .exe (e.g., winxnu-app.exe)
    std::wstring custom_args;                  // Optional args when target_exe_override is set
};

[[nodiscard]] Result<std::filesystem::path> default_start_menu_dir();

// Returns true for supported macOS app locations:
//   - /System/Library/CoreServices/Finder.app
//   - /System/Applications/*.app
//   - /System/Applications/Utilities/*.app
//   - /Applications/*.app
//   - ~/Applications/*.app
[[nodiscard]] bool is_supported_app_path(std::string_view darwin_app_path) noexcept;

class StartMenuManager {
public:
    explicit StartMenuManager(
        std::filesystem::path winxnu_exe_path,
        std::optional<std::filesystem::path> start_menu_dir_override = std::nullopt);

    [[nodiscard]] Result<std::filesystem::path> resolve_dir() const;

    // Creates/updates .lnk shortcuts for all supported apps in `apps` and prunes
    // stale .lnk files in the WinXnu Start Menu folder that are no longer present.
    [[nodiscard]] Status sync_apps(const std::vector<StartMenuAppEntry>& apps) const;

    [[nodiscard]] Result<std::vector<std::filesystem::path>> list_shortcuts() const;
    [[nodiscard]] Status remove_all() const;

private:
    std::filesystem::path winxnu_exe_path_;
    std::optional<std::filesystem::path> dir_override_;
};

} // namespace winxnu::shell
