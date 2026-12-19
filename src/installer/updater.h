#pragma once

#include "common/status.h"
#include "installer/registry_prep.h"
#include "kernel/kernel_ctx.h"

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace winxnu::installer {

enum class RebootState : std::uint8_t {
    Running = 0,
    PreparingShutdown = 1,
    ApplyingUpdate = 2,
    Rebooting = 3,
    Booted = 4,
    Failed = 5,
};

[[nodiscard]] const char* reboot_state_name(RebootState state) noexcept;

class SimulatedRebootStateMachine {
public:
    SimulatedRebootStateMachine() = default;

    [[nodiscard]] RebootState state() const noexcept { return state_; }
    [[nodiscard]] std::uint32_t reboot_count() const noexcept { return reboot_count_; }
    [[nodiscard]] kernel::RebootAction last_action() const noexcept { return last_action_; }
    [[nodiscard]] const std::string& last_message() const noexcept { return last_message_; }

    Status begin_reboot(kernel::RebootAction action, std::string message = {});
    Status mark_applying_update();
    Status complete_reboot();
    void mark_failed(std::string message);

private:
    RebootState state_ = RebootState::Running;
    std::uint32_t reboot_count_ = 0;
    kernel::RebootAction last_action_ = kernel::RebootAction::None;
    std::string last_message_;
};

struct UpdateOptions {
    std::filesystem::path apfs_container_path;
    std::filesystem::path state_dir;
    std::filesystem::path update_disc_path;
    std::filesystem::path winxnu_exe_path = "winxnu.exe";
    std::optional<std::filesystem::path> start_menu_dir_override;
    bool sync_start_menu = true;
    bool inject_failure_for_rollback = false; // Deterministic rollback test hook.
    std::string snapshot_name = "pre-update";
    HardwareIdentity new_identity = default_m6_mac_mini_identity();
};

struct UpdateResult {
    std::string snapshot_name;
    bool rolled_back = false;
    bool start_menu_synced = false;
    RebootState final_reboot_state = RebootState::Running;
};

// Performs an atomic APFS pre-update snapshot on System/Cryptex, applies the update
// while preserving Data/Users and Data/Applications, rolls back cleanly on error,
// refreshes identity/registry and Start Menu shortcuts, and transitions the simulated
// reboot state machine without rebooting Windows.
[[nodiscard]] Result<UpdateResult> apply_macos_update(const UpdateOptions& options,
                                                      SimulatedRebootStateMachine* reboot_sm = nullptr);

} // namespace winxnu::installer
