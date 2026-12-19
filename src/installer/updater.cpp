#include "installer/updater.h"

#include "fs_images/apfs_rw.h"
#include "installer/disc_detect.h"
#include "installer/root_config.h"

#include <span>

namespace winxnu::installer {

const char* reboot_state_name(RebootState state) noexcept {
    switch (state) {
        case RebootState::Running: return "Running";
        case RebootState::PreparingShutdown: return "PreparingShutdown";
        case RebootState::ApplyingUpdate: return "ApplyingUpdate";
        case RebootState::Rebooting: return "Rebooting";
        case RebootState::Booted: return "Booted";
        case RebootState::Failed: return "Failed";
    }
    return "Unknown";
}

Status SimulatedRebootStateMachine::begin_reboot(kernel::RebootAction action, std::string message) {
    if (action == kernel::RebootAction::None) {
        return Status::Error(ErrorCode::InvalidArgument, "RebootAction::None is not a valid transition");
    }
    last_action_ = action;
    last_message_ = std::move(message);
    state_ = RebootState::PreparingShutdown;
    return Status::Ok();
}

Status SimulatedRebootStateMachine::mark_applying_update() {
    if (state_ != RebootState::PreparingShutdown) {
        return Status::Error(ErrorCode::InvalidArgument,
                             "Can only apply update from PreparingShutdown state");
    }
    state_ = RebootState::ApplyingUpdate;
    return Status::Ok();
}

Status SimulatedRebootStateMachine::complete_reboot() {
    if (state_ != RebootState::PreparingShutdown && state_ != RebootState::ApplyingUpdate &&
        state_ != RebootState::Rebooting) {
        return Status::Error(ErrorCode::InvalidArgument,
                             "Cannot complete reboot from current state");
    }
    ++reboot_count_;
    state_ = RebootState::Booted;
    return Status::Ok();
}

void SimulatedRebootStateMachine::mark_failed(std::string message) {
    last_message_ = std::move(message);
    state_ = RebootState::Failed;
}

Result<UpdateResult> apply_macos_update(const UpdateOptions& options,
                                        SimulatedRebootStateMachine* reboot_sm) {
    if (options.apfs_container_path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "APFS container path is empty");
    }

    auto disc_res = detect_disc_source(options.update_disc_path);
    if (!disc_res.ok()) {
        return disc_res.status();
    }

    SimulatedRebootStateMachine local_sm;
    SimulatedRebootStateMachine& sm = reboot_sm ? *reboot_sm : local_sm;
    auto st = sm.begin_reboot(kernel::RebootAction::RebootWithUpdate, "Applying macOS update");
    if (!st.ok()) {
        return st;
    }

    auto apfs_res = fs::ApfsRwContainer::open(options.apfs_container_path.wstring());
    if (!apfs_res.ok()) {
        sm.mark_failed(apfs_res.status().message);
        return apfs_res.status();
    }
    auto apfs = std::move(apfs_res.value());

    // Ensure System snapshot is created atomically before mutating System.
    auto snap_st = apfs.create_snapshot("System", options.snapshot_name);
    if (!snap_st.ok()) {
        sm.mark_failed(snap_st.message);
        return snap_st;
    }
    st = apfs.commit();
    if (!st.ok()) {
        sm.mark_failed(st.message);
        return st;
    }

    st = sm.mark_applying_update();
    if (!st.ok()) {
        sm.mark_failed(st.message);
        return st;
    }

    UpdateResult result;
    result.snapshot_name = options.snapshot_name;

    // Write updated identity marker on System (leaving Data untouched).
    const std::string kv_text = format_identity_kv(options.new_identity);
    const std::string_view marker_path = "/System/Library/CoreServices/WinXNUIdentity.kv";
    (void)apfs.create_file("System", marker_path, 0644);
    (void)apfs.truncate("System", marker_path, 0);
    auto wr = apfs.write_at(
        "System", marker_path, 0,
        std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(kv_text.data()),
                                      kv_text.size()));

    if (options.inject_failure_for_rollback || !wr.ok()) {
        auto rev_st = apfs.revert_snapshot("System", options.snapshot_name);
        if (rev_st.ok()) {
            (void)apfs.commit();
        }
        result.rolled_back = true;
        sm.mark_failed("Update failed; reverted System to pre-update snapshot");
        result.final_reboot_state = sm.state();
        return result;
    }

    st = apfs.commit();
    if (!st.ok()) {
        (void)apfs.revert_snapshot("System", options.snapshot_name);
        (void)apfs.commit();
        result.rolled_back = true;
        sm.mark_failed(st.message);
        result.final_reboot_state = sm.state();
        return result;
    }

    if (!options.state_dir.empty()) {
        st = write_registry_and_identity(options.state_dir, options.new_identity);
        if (!st.ok()) {
            sm.mark_failed(st.message);
            return st;
        }
    }

    if (options.sync_start_menu) {
        st = sync_default_start_menu_shortcuts(
            options.winxnu_exe_path, options.start_menu_dir_override);
        if (!st.ok()) {
            sm.mark_failed(st.message);
            return st;
        }
        result.start_menu_synced = true;
    }

    st = sm.complete_reboot();
    if (!st.ok()) {
        sm.mark_failed(st.message);
        return st;
    }
    result.final_reboot_state = sm.state();
    return result;
}

} // namespace winxnu::installer
