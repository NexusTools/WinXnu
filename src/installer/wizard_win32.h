#pragma once

#include "common/status.h"

#include <filesystem>
#include <string>

namespace winxnu::installer {

struct WizardSelection {
    std::filesystem::path disc_path;
    std::filesystem::path apfs_dir;
    bool register_dmg_handler = false;
    bool accepted = false;
};

// Launches the native Win32 First-Run Setup Wizard allowing the user to pick
// a macOS installer source (.pkg/.dmg/.iso/.ipsw), target folder for winxnu-root.apfs,
// and optional .dmg file association. Shows an embedded progress bar during install.
[[nodiscard]] Result<WizardSelection> run_first_run_wizard(
    const std::filesystem::path& winxnu_exe_path);

} // namespace winxnu::installer
