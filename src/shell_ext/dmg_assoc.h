#pragma once

#include <filesystem>
#include <string>

#include "common/status.h"

namespace winxnu::shell {

struct DmgAssocOptions {
    std::filesystem::path winxnu_exe_path;
    // HKCU subkey root under which `.dmg` and `WinXNU.DiskImage` are created.
    // Defaults to `Software\Classes`; override for hermetic tests.
    std::wstring classes_root_subkey = L"Software\\Classes";
    bool notify_shell = true;
};

[[nodiscard]] Status register_dmg_handler(const DmgAssocOptions& options);

[[nodiscard]] Result<bool> is_dmg_handler_registered(
    const std::wstring& classes_root_subkey = L"Software\\Classes");

[[nodiscard]] Status unregister_dmg_handler(
    const std::wstring& classes_root_subkey = L"Software\\Classes",
    bool notify_shell = true);

} // namespace winxnu::shell
