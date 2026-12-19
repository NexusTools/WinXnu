// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/ipc.h"

#include <algorithm>
#include <chrono>
#include <cstring>

namespace winxnu::kernel {

namespace {

constexpr std::uint32_t right_bit(std::uint32_t right) noexcept {
    return (right < 32u) ? (1u << right) : 0u;
}

constexpr std::uint32_t kSpecialTaskBootstrap = 4u;

} // namespace

void IpcSubsystem::attach_shm(pal::ShmArena* shm) noexcept {
    std::lock_guard<std::mutex> lock(mu_);
    shm_ = shm;
}

TaskIpcSpace* IpcSubsystem::get_task_locked(std::uint32_t task_id) {
    auto it = tasks_.find(task_id);
    if (it == tasks_.end()) {
        return nullptr;
    }
    return &it->second;
}

PortObject* IpcSubsystem::get_port_locked(std::uint32_t port_id) {
    auto it = ports_.find(port_id);
    if (it == ports_.end()) {
        return nullptr;
    }
    return &it->second;
}

std::uint32_t IpcSubsystem::alloc_port_name_locked(TaskIpcSpace& space) {
    std::uint32_t name = space.next_name;
    while (name == kMachPortNull || name == kMachPortDead || space.names.contains(name)) {
        ++name;
    }
    space.next_name = name + 1u;
    return name;
}

std::uint32_t IpcSubsystem::alloc_port_object_locked(std::uint32_t owner_task,
                                                     KernelObjKind kind,
                                                     std::uint64_t handle) {
    const std::uint32_t id = next_port_id_++;
    PortObject obj;
    obj.id = id;
    obj.alive = true;
    obj.owner_task = owner_task;
    obj.kobj_kind = kind;
    obj.kobj_handle = handle;
    ports_.emplace(id, std::move(obj));
    return id;
}

std::uint32_t IpcSubsystem::insert_send_right_for_port_locked(TaskIpcSpace& space,
                                                              std::uint32_t port_id) {
    for (auto& [name, entry] : space.names) {
        if (entry.port_id == port_id && (entry.rights_mask & right_bit(kMachPortRightSend)) != 0u) {
            ++entry.send_urefs;
            if (auto* obj = get_port_locked(port_id)) {
                ++obj->send_count;
            }
            return name;
        }
    }
    const std::uint32_t name = alloc_port_name_locked(space);
    PortEntry entry;
    entry.name = name;
    entry.port_id = port_id;
    entry.rights_mask = right_bit(kMachPortRightSend);
    entry.send_urefs = 1;
    space.names.emplace(name, std::move(entry));
    if (auto* obj = get_port_locked(port_id)) {
        ++obj->send_count;
    }
    return name;
}

void IpcSubsystem::notify_all_waiters() noexcept {
    cv_.notify_all();
    if (shm_ != nullptr && shm_->is_open()) {
        auto* hdr = shm_->header();
        if (hdr != nullptr) {
            hdr->reserved0 += 1u;
            pal::ShmFutex::wake_all(*shm_, &hdr->waiter_table_lock.waiter_hint);
        }
    }
}

void IpcSubsystem::fire_dead_name_locked(PortObject& obj) {
    const auto watchers = std::move(obj.dead_name_watchers);
    obj.dead_name_watchers.clear();
    for (const auto& [task_id, notify_port_name] : watchers) {
        auto* space = get_task_locked(task_id);
        if (space == nullptr) {
            continue;
        }
        auto nit = space->names.find(notify_port_name);
        if (nit == space->names.end()) {
            continue;
        }
        auto* notify_obj = get_port_locked(nit->second.port_id);
        if (notify_obj == nullptr || !notify_obj->alive) {
            continue;
        }
        QueuedMachMsg note;
        note.header.msgh_bits = msgh_bits_make(kMachMsgTypePortSendOnce, 0);
        note.header.msgh_size = static_cast<std::uint32_t>(sizeof(darwin::MachMsgHeader) + 8u);
        note.header.msgh_remote_port = notify_port_name;
        note.header.msgh_local_port = kMachPortNull;
        note.header.msgh_voucher_port = kMachPortNull;
        note.header.msgh_id = kMachNotifyDeadName;
        note.local_port_id = notify_obj->id;
        note.inline_data.resize(8u, 0u);
        std::memcpy(note.inline_data.data(), &obj.receiver_name, sizeof(std::uint32_t));
        notify_obj->queue.push_back(std::move(note));
    }
    // Convert all send rights in all task spaces referencing obj.id to DEAD_NAME.
    for (auto& [tid, space] : tasks_) {
        (void)tid;
        for (auto& [name, entry] : space.names) {
            (void)name;
            if (entry.port_id == obj.id &&
                (entry.rights_mask & (right_bit(kMachPortRightSend) | right_bit(kMachPortRightSendOnce))) != 0u) {
                const std::uint32_t refs = entry.send_urefs + entry.send_once_urefs;
                entry.rights_mask &= ~(right_bit(kMachPortRightSend) | right_bit(kMachPortRightSendOnce));
                entry.rights_mask |= right_bit(kMachPortRightDeadName);
                entry.send_urefs = 0;
                entry.send_once_urefs = 0;
                entry.dead_name_urefs += (refs == 0u ? 1u : refs);
            }
        }
    }
}

void IpcSubsystem::maybe_fire_no_senders_locked(PortObject& obj) {
    if (!obj.alive || obj.send_count > obj.no_senders_threshold) {
        return;
    }
    if (obj.no_senders_notify_port_name == kMachPortNull) {
        return;
    }
    auto* space = get_task_locked(obj.no_senders_notify_task);
    if (space == nullptr) {
        return;
    }
    auto nit = space->names.find(obj.no_senders_notify_port_name);
    if (nit == space->names.end()) {
        return;
    }
    auto* notify_obj = get_port_locked(nit->second.port_id);
    if (notify_obj == nullptr || !notify_obj->alive) {
        return;
    }
    QueuedMachMsg note;
    note.header.msgh_bits = msgh_bits_make(kMachMsgTypePortSendOnce, 0);
    note.header.msgh_size = static_cast<std::uint32_t>(sizeof(darwin::MachMsgHeader) + 8u);
    note.header.msgh_remote_port = obj.no_senders_notify_port_name;
    note.header.msgh_local_port = kMachPortNull;
    note.header.msgh_voucher_port = kMachPortNull;
    note.header.msgh_id = kMachNotifyNoSenders;
    note.local_port_id = notify_obj->id;
    note.inline_data.resize(8u, 0u);
    std::uint32_t mscount = obj.send_count;
    std::memcpy(note.inline_data.data(), &mscount, sizeof(std::uint32_t));
    notify_obj->queue.push_back(std::move(note));
    obj.no_senders_notify_port_name = kMachPortNull;
}

std::uint32_t IpcSubsystem::create_task_space(std::uint32_t task_id) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = tasks_.find(task_id);
    if (it != tasks_.end()) {
        return it->second.task_self_port;
    }
    TaskIpcSpace space;
    space.task_id = task_id;
    const std::uint32_t task_obj = alloc_port_object_locked(task_id, KernelObjKind::Task, task_id);
    const std::uint32_t host_obj = alloc_port_object_locked(task_id, KernelObjKind::Host, 1);
    const std::uint32_t host_priv_obj = alloc_port_object_locked(task_id, KernelObjKind::HostPriv, 1);
    const std::uint32_t thread_obj = alloc_port_object_locked(task_id, KernelObjKind::Thread, task_id);

    space.task_self_port = insert_send_right_for_port_locked(space, task_obj);
    space.host_self_port = insert_send_right_for_port_locked(space, host_obj);
    space.host_priv_port = insert_send_right_for_port_locked(space, host_priv_obj);
    space.thread_self_port = insert_send_right_for_port_locked(space, thread_obj);

    const std::uint32_t result = space.task_self_port;
    tasks_.emplace(task_id, std::move(space));
    return result;
}

void IpcSubsystem::destroy_task_space(std::uint32_t task_id) {
    std::lock_guard<std::mutex> lock(mu_);
    auto it = tasks_.find(task_id);
    if (it == tasks_.end()) {
        return;
    }
    std::vector<std::uint32_t> owned_ports;
    for (const auto& [name, entry] : it->second.names) {
        (void)name;
        if ((entry.rights_mask & right_bit(kMachPortRightReceive)) != 0u) {
            owned_ports.push_back(entry.port_id);
        }
    }
    for (std::uint32_t pid : owned_ports) {
        if (auto* obj = get_port_locked(pid)) {
            if (obj->alive) {
                obj->alive = false;
                fire_dead_name_locked(*obj);
            }
        }
    }
    tasks_.erase(it);
    notify_all_waiters();
}

std::int32_t IpcSubsystem::port_allocate(std::uint32_t task_id,
                                         std::uint32_t right,
                                         std::uint32_t* out_name) {
    if (out_name == nullptr) {
        return kKernInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    if (right == kMachPortRightReceive) {
        const std::uint32_t name = alloc_port_name_locked(*space);
        const std::uint32_t port_id = alloc_port_object_locked(task_id);
        if (auto* obj = get_port_locked(port_id)) {
            obj->receiver_name = name;
        }
        PortEntry entry;
        entry.name = name;
        entry.port_id = port_id;
        entry.rights_mask = right_bit(kMachPortRightReceive);
        space->names.emplace(name, std::move(entry));
        *out_name = name;
        return kKernSuccess;
    }
    if (right == kMachPortRightPortSet) {
        const std::uint32_t name = alloc_port_name_locked(*space);
        PortEntry entry;
        entry.name = name;
        entry.port_id = kMachPortNull;
        entry.rights_mask = right_bit(kMachPortRightPortSet);
        space->names.emplace(name, std::move(entry));
        *out_name = name;
        return kKernSuccess;
    }
    if (right == kMachPortRightDeadName) {
        const std::uint32_t name = alloc_port_name_locked(*space);
        PortEntry entry;
        entry.name = name;
        entry.port_id = kMachPortDead;
        entry.rights_mask = right_bit(kMachPortRightDeadName);
        entry.dead_name_urefs = 1;
        space->names.emplace(name, std::move(entry));
        *out_name = name;
        return kKernSuccess;
    }
    return kKernInvalidValue;
}

std::int32_t IpcSubsystem::port_deallocate(std::uint32_t task_id, std::uint32_t name) {
    if (name == kMachPortNull || name == kMachPortDead) {
        return kKernSuccess;
    }
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    auto it = space->names.find(name);
    if (it == space->names.end()) {
        return kKernInvalidName;
    }
    PortEntry& entry = it->second;
    if ((entry.rights_mask & right_bit(kMachPortRightDeadName)) != 0u) {
        if (entry.dead_name_urefs > 0u) {
            --entry.dead_name_urefs;
        }
        if (entry.dead_name_urefs == 0u) {
            space->names.erase(it);
        }
        return kKernSuccess;
    }
    if ((entry.rights_mask & right_bit(kMachPortRightSend)) != 0u) {
        if (entry.send_urefs > 0u) {
            --entry.send_urefs;
        }
        if (auto* obj = get_port_locked(entry.port_id)) {
            if (obj->send_count > 0u) {
                --obj->send_count;
            }
            maybe_fire_no_senders_locked(*obj);
        }
        if (entry.send_urefs == 0u) {
            entry.rights_mask &= ~right_bit(kMachPortRightSend);
        }
        if (entry.rights_mask == 0u) {
            space->names.erase(it);
        }
        notify_all_waiters();
        return kKernSuccess;
    }
    if ((entry.rights_mask & right_bit(kMachPortRightSendOnce)) != 0u) {
        if (entry.send_once_urefs > 0u) {
            --entry.send_once_urefs;
        }
        if (entry.send_once_urefs == 0u) {
            entry.rights_mask &= ~right_bit(kMachPortRightSendOnce);
        }
        if (entry.rights_mask == 0u) {
            space->names.erase(it);
        }
        return kKernSuccess;
    }
    return kKernInvalidRight;
}

std::int32_t IpcSubsystem::port_destroy(std::uint32_t task_id, std::uint32_t name) {
    if (name == kMachPortNull || name == kMachPortDead) {
        return kKernSuccess;
    }
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    auto it = space->names.find(name);
    if (it == space->names.end()) {
        return kKernInvalidName;
    }
    PortEntry entry = it->second;
    if (entry.member_of_set != kMachPortNull) {
        auto pit = space->names.find(entry.member_of_set);
        if (pit != space->names.end()) {
            pit->second.port_set_members.erase(name);
        }
    }
    space->names.erase(it);
    if ((entry.rights_mask & right_bit(kMachPortRightReceive)) != 0u) {
        if (auto* obj = get_port_locked(entry.port_id)) {
            if (obj->alive) {
                obj->alive = false;
                fire_dead_name_locked(*obj);
            }
        }
    }
    notify_all_waiters();
    return kKernSuccess;
}

std::int32_t IpcSubsystem::port_insert_right(std::uint32_t task_id,
                                             std::uint32_t name,
                                             std::uint32_t poly,
                                             std::uint32_t poly_type) {
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    auto pit = space->names.find(poly);
    if (pit == space->names.end()) {
        return kKernInvalidName;
    }
    const std::uint32_t port_id = pit->second.port_id;
    auto* obj = get_port_locked(port_id);
    if (obj == nullptr || !obj->alive) {
        return kKernInvalidCapability;
    }
    if (poly_type == kMachMsgTypeMakeSend || poly_type == kMachMsgTypeCopySend ||
        poly_type == kMachMsgTypeMoveSend) {
        auto nit = space->names.find(name);
        if (nit != space->names.end()) {
            if (nit->second.port_id != port_id) {
                return kKernNameExists;
            }
            nit->second.rights_mask |= right_bit(kMachPortRightSend);
            ++nit->second.send_urefs;
        } else {
            PortEntry e;
            e.name = name;
            e.port_id = port_id;
            e.rights_mask = right_bit(kMachPortRightSend);
            e.send_urefs = 1;
            space->names.emplace(name, std::move(e));
        }
        ++obj->send_count;
        return kKernSuccess;
    }
    if (poly_type == kMachMsgTypeMakeSendOnce || poly_type == kMachMsgTypeMoveSendOnce) {
        auto nit = space->names.find(name);
        if (nit != space->names.end()) {
            if (nit->second.port_id != port_id) {
                return kKernNameExists;
            }
            nit->second.rights_mask |= right_bit(kMachPortRightSendOnce);
            ++nit->second.send_once_urefs;
        } else {
            PortEntry e;
            e.name = name;
            e.port_id = port_id;
            e.rights_mask = right_bit(kMachPortRightSendOnce);
            e.send_once_urefs = 1;
            space->names.emplace(name, std::move(e));
        }
        ++obj->send_once_count;
        return kKernSuccess;
    }
    return kKernInvalidValue;
}

std::int32_t IpcSubsystem::port_mod_refs(std::uint32_t task_id,
                                         std::uint32_t name,
                                         std::uint32_t right,
                                         std::int32_t delta) {
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    auto it = space->names.find(name);
    if (it == space->names.end()) {
        return kKernInvalidName;
    }
    PortEntry& entry = it->second;
    if ((entry.rights_mask & right_bit(right)) == 0u) {
        return kKernInvalidRight;
    }
    auto adjust = [&](std::uint32_t& uref) -> std::int32_t {
        const std::int64_t next = static_cast<std::int64_t>(uref) + delta;
        if (next < 0) {
            return kKernUrefsOverflow;
        }
        uref = static_cast<std::uint32_t>(next);
        return kKernSuccess;
    };
    if (right == kMachPortRightSend) {
        const auto rc = adjust(entry.send_urefs);
        if (rc != kKernSuccess) {
            return rc;
        }
        if (auto* obj = get_port_locked(entry.port_id)) {
            if (delta >= 0) {
                obj->send_count += static_cast<std::uint32_t>(delta);
            } else {
                const std::uint32_t sub = static_cast<std::uint32_t>(-delta);
                obj->send_count = (obj->send_count > sub) ? (obj->send_count - sub) : 0u;
                maybe_fire_no_senders_locked(*obj);
            }
        }
        if (entry.send_urefs == 0u) {
            entry.rights_mask &= ~right_bit(kMachPortRightSend);
        }
    } else if (right == kMachPortRightSendOnce) {
        const auto rc = adjust(entry.send_once_urefs);
        if (rc != kKernSuccess) {
            return rc;
        }
        if (entry.send_once_urefs == 0u) {
            entry.rights_mask &= ~right_bit(kMachPortRightSendOnce);
        }
    } else if (right == kMachPortRightDeadName) {
        const auto rc = adjust(entry.dead_name_urefs);
        if (rc != kKernSuccess) {
            return rc;
        }
        if (entry.dead_name_urefs == 0u) {
            entry.rights_mask &= ~right_bit(kMachPortRightDeadName);
        }
    } else if (right == kMachPortRightReceive && delta < 0) {
        const std::uint32_t pid = entry.port_id;
        space->names.erase(it);
        if (auto* obj = get_port_locked(pid)) {
            if (obj->alive) {
                obj->alive = false;
                fire_dead_name_locked(*obj);
            }
        }
        notify_all_waiters();
        return kKernSuccess;
    } else if (right == kMachPortRightPortSet && delta < 0) {
        space->names.erase(it);
        return kKernSuccess;
    }
    if (entry.rights_mask == 0u) {
        space->names.erase(it);
    }
    return kKernSuccess;
}

std::int32_t IpcSubsystem::port_get_refs(std::uint32_t task_id,
                                         std::uint32_t name,
                                         std::uint32_t right,
                                         std::uint32_t* out_refs) {
    if (out_refs == nullptr) {
        return kKernInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    auto it = space->names.find(name);
    if (it == space->names.end()) {
        return kKernInvalidName;
    }
    const PortEntry& entry = it->second;
    if (right == kMachPortRightSend) {
        *out_refs = entry.send_urefs;
        return kKernSuccess;
    }
    if (right == kMachPortRightSendOnce) {
        *out_refs = entry.send_once_urefs;
        return kKernSuccess;
    }
    if (right == kMachPortRightReceive) {
        *out_refs = (entry.rights_mask & right_bit(kMachPortRightReceive)) != 0u ? 1u : 0u;
        return kKernSuccess;
    }
    if (right == kMachPortRightPortSet) {
        *out_refs = (entry.rights_mask & right_bit(kMachPortRightPortSet)) != 0u ? 1u : 0u;
        return kKernSuccess;
    }
    if (right == kMachPortRightDeadName) {
        *out_refs = entry.dead_name_urefs;
        return kKernSuccess;
    }
    return kKernInvalidValue;
}

std::int32_t IpcSubsystem::port_type(std::uint32_t task_id,
                                     std::uint32_t name,
                                     std::uint32_t* out_type) {
    if (out_type == nullptr) {
        return kKernInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    auto it = space->names.find(name);
    if (it == space->names.end()) {
        return kKernInvalidName;
    }
    *out_type = it->second.rights_mask;
    return kKernSuccess;
}

std::int32_t IpcSubsystem::port_insert_member(std::uint32_t task_id,
                                              std::uint32_t member,
                                              std::uint32_t pset) {
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    auto mit = space->names.find(member);
    auto pit = space->names.find(pset);
    if (mit == space->names.end() || pit == space->names.end()) {
        return kKernInvalidName;
    }
    if ((mit->second.rights_mask & right_bit(kMachPortRightReceive)) == 0u ||
        (pit->second.rights_mask & right_bit(kMachPortRightPortSet)) == 0u) {
        return kKernInvalidRight;
    }
    if (mit->second.member_of_set != kMachPortNull && mit->second.member_of_set != pset) {
        auto old_pit = space->names.find(mit->second.member_of_set);
        if (old_pit != space->names.end()) {
            old_pit->second.port_set_members.erase(member);
        }
    }
    mit->second.member_of_set = pset;
    pit->second.port_set_members.insert(member);
    notify_all_waiters();
    return kKernSuccess;
}

std::int32_t IpcSubsystem::port_extract_member(std::uint32_t task_id,
                                               std::uint32_t member,
                                               std::uint32_t pset) {
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    auto mit = space->names.find(member);
    auto pit = space->names.find(pset);
    if (mit == space->names.end() || pit == space->names.end()) {
        return kKernInvalidName;
    }
    if (mit->second.member_of_set != pset) {
        return kKernNotInSet;
    }
    mit->second.member_of_set = kMachPortNull;
    pit->second.port_set_members.erase(member);
    return kKernSuccess;
}

std::int32_t IpcSubsystem::port_move_member(std::uint32_t task_id,
                                            std::uint32_t member,
                                            std::uint32_t after_pset) {
    if (after_pset == kMachPortNull) {
        std::lock_guard<std::mutex> lock(mu_);
        auto* space = get_task_locked(task_id);
        if (space == nullptr) {
            return kKernInvalidTask;
        }
        auto mit = space->names.find(member);
        if (mit == space->names.end()) {
            return kKernInvalidName;
        }
        if (mit->second.member_of_set != kMachPortNull) {
            auto old_pit = space->names.find(mit->second.member_of_set);
            if (old_pit != space->names.end()) {
                old_pit->second.port_set_members.erase(member);
            }
            mit->second.member_of_set = kMachPortNull;
        }
        return kKernSuccess;
    }
    return port_insert_member(task_id, member, after_pset);
}

std::int32_t IpcSubsystem::port_request_notification(std::uint32_t task_id,
                                                     std::uint32_t name,
                                                     std::int32_t msgid,
                                                     std::uint32_t sync,
                                                     std::uint32_t notify_port,
                                                     std::uint32_t* previous_out) {
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    auto it = space->names.find(name);
    if (it == space->names.end()) {
        return kKernInvalidName;
    }
    auto* obj = get_port_locked(it->second.port_id);
    if (obj == nullptr) {
        return kKernInvalidCapability;
    }
    if (msgid == kMachNotifyDeadName) {
        if (previous_out != nullptr) {
            *previous_out = it->second.dead_name_notify_port;
        }
        it->second.dead_name_notify_port = notify_port;
        if (notify_port != kMachPortNull) {
            obj->dead_name_watchers.emplace_back(task_id, notify_port);
        }
        return kKernSuccess;
    }
    if (msgid == kMachNotifyNoSenders) {
        if (previous_out != nullptr) {
            *previous_out = it->second.no_senders_notify_port;
        }
        it->second.no_senders_notify_port = notify_port;
        it->second.no_senders_threshold = sync;
        obj->no_senders_notify_task = task_id;
        obj->no_senders_notify_port_name = notify_port;
        obj->no_senders_threshold = sync;
        maybe_fire_no_senders_locked(*obj);
        return kKernSuccess;
    }
    return kKernInvalidValue;
}

std::int32_t IpcSubsystem::allocate_kobject_port(std::uint32_t task_id,
                                                 KernelObjKind kind,
                                                 std::uint64_t handle,
                                                 std::uint32_t* out_name) {
    if (out_name == nullptr) {
        return kKernInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    const std::uint32_t port_id = alloc_port_object_locked(task_id, kind, handle);
    *out_name = insert_send_right_for_port_locked(*space, port_id);
    return kKernSuccess;
}

bool IpcSubsystem::query_kobject(std::uint32_t task_id,
                                 std::uint32_t name,
                                 KernelObjKind* out_kind,
                                 std::uint64_t* out_handle) {
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return false;
    }
    auto it = space->names.find(name);
    if (it == space->names.end()) {
        return false;
    }
    auto* obj = get_port_locked(it->second.port_id);
    if (obj == nullptr || !obj->alive) {
        return false;
    }
    if (out_kind != nullptr) {
        *out_kind = obj->kobj_kind;
    }
    if (out_handle != nullptr) {
        *out_handle = obj->kobj_handle;
    }
    return obj->kobj_kind != KernelObjKind::None;
}

std::uint32_t IpcSubsystem::task_self_port(std::uint32_t task_id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (auto* space = get_task_locked(task_id)) {
        return space->task_self_port;
    }
    return kMachPortNull;
}

std::uint32_t IpcSubsystem::host_self_port(std::uint32_t task_id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (auto* space = get_task_locked(task_id)) {
        return space->host_self_port;
    }
    return kMachPortNull;
}

std::uint32_t IpcSubsystem::host_priv_port(std::uint32_t task_id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (auto* space = get_task_locked(task_id)) {
        return space->host_priv_port;
    }
    return kMachPortNull;
}

std::uint32_t IpcSubsystem::thread_self_port(std::uint32_t task_id) {
    std::lock_guard<std::mutex> lock(mu_);
    if (auto* space = get_task_locked(task_id)) {
        return space->thread_self_port;
    }
    return kMachPortNull;
}

std::int32_t IpcSubsystem::task_get_special_port(std::uint32_t task_id,
                                                 std::int32_t which,
                                                 std::uint32_t* out_port) {
    if (out_port == nullptr || which < 0 || which >= 16) {
        return kKernInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    if (which == static_cast<std::int32_t>(kSpecialTaskBootstrap) &&
        space->special_ports[which] == kMachPortNull) {
        *out_port = space->bootstrap_port;
        return kKernSuccess;
    }
    *out_port = space->special_ports[which];
    return kKernSuccess;
}

std::int32_t IpcSubsystem::task_set_special_port(std::uint32_t task_id,
                                                 std::int32_t which,
                                                 std::uint32_t port) {
    if (which < 0 || which >= 16) {
        return kKernInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    space->special_ports[which] = port;
    if (which == static_cast<std::int32_t>(kSpecialTaskBootstrap)) {
        space->bootstrap_port = port;
    }
    return kKernSuccess;
}

std::int32_t IpcSubsystem::send_queued_msg(std::uint32_t task_id,
                                           std::uint32_t remote_name,
                                           QueuedMachMsg msg) {
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kMachSendInvalidDest;
    }
    auto it = space->names.find(remote_name);
    if (it == space->names.end()) {
        return kMachSendInvalidDest;
    }
    auto* obj = get_port_locked(it->second.port_id);
    if (obj == nullptr || !obj->alive) {
        return kMachSendInvalidDest;
    }
    msg.local_port_id = obj->id;
    msg.header.msgh_remote_port = remote_name;
    obj->queue.push_back(std::move(msg));
    notify_all_waiters();
    return kMachMsgSuccess;
}

bool IpcSubsystem::dequeue_from_port_or_set_locked(TaskIpcSpace& space,
                                                   std::uint32_t rcv_name,
                                                   QueuedMachMsg* out_msg,
                                                   std::uint32_t* out_local_name) {
    auto it = space.names.find(rcv_name);
    if (it == space.names.end()) {
        return false;
    }
    const PortEntry& entry = it->second;
    if ((entry.rights_mask & right_bit(kMachPortRightReceive)) != 0u) {
        auto* obj = get_port_locked(entry.port_id);
        if (obj != nullptr && !obj->queue.empty()) {
            *out_msg = std::move(obj->queue.front());
            obj->queue.pop_front();
            *out_local_name = entry.name;
            return true;
        }
        return false;
    }
    if ((entry.rights_mask & right_bit(kMachPortRightPortSet)) != 0u) {
        for (std::uint32_t member_name : entry.port_set_members) {
            auto mit = space.names.find(member_name);
            if (mit == space.names.end()) {
                continue;
            }
            auto* obj = get_port_locked(mit->second.port_id);
            if (obj != nullptr && !obj->queue.empty()) {
                *out_msg = std::move(obj->queue.front());
                obj->queue.pop_front();
                *out_local_name = member_name;
                return true;
            }
        }
    }
    return false;
}

std::int32_t IpcSubsystem::recv_queued_msg(std::uint32_t task_id,
                                           std::uint32_t rcv_name,
                                           QueuedMachMsg* out_msg,
                                           std::uint32_t timeout_ms) {
    if (out_msg == nullptr) {
        return kMachRcvInvalidData;
    }
    std::unique_lock<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kMachRcvInvalidName;
    }
    auto it = space->names.find(rcv_name);
    if (it == space->names.end()) {
        return kMachRcvInvalidName;
    }
    const auto deadline = (timeout_ms == 0xFFFFFFFFu)
                              ? std::chrono::steady_clock::time_point::max()
                              : (std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms));
    for (;;) {
        std::uint32_t local_name = kMachPortNull;
        if (dequeue_from_port_or_set_locked(*space, rcv_name, out_msg, &local_name)) {
            out_msg->header.msgh_local_port = local_name;
            return kMachMsgSuccess;
        }
        if (timeout_ms == 0u) {
            return kMachRcvTimedOut;
        }
        if (deadline == std::chrono::steady_clock::time_point::max()) {
            cv_.wait(lock);
        } else if (cv_.wait_until(lock, deadline) == std::cv_status::timeout) {
            if (dequeue_from_port_or_set_locked(*space, rcv_name, out_msg, &local_name)) {
                out_msg->header.msgh_local_port = local_name;
                return kMachMsgSuccess;
            }
            return kMachRcvTimedOut;
        }
        space = get_task_locked(task_id);
        if (space == nullptr || !space->names.contains(rcv_name)) {
            return kMachRcvPortDied;
        }
    }
}

std::int32_t IpcSubsystem::mach_msg_send(std::uint32_t task_id,
                                         const darwin::MachMsgHeader* msg,
                                         std::uint32_t send_size,
                                         std::uint32_t options,
                                         std::uint32_t timeout_ms) {
    (void)options;
    (void)timeout_ms;
    if (msg == nullptr || send_size < sizeof(darwin::MachMsgHeader)) {
        return kMachSendInvalidHeader;
    }
    QueuedMachMsg qm;
    qm.header = *msg;
    qm.is_complex = (msg->msgh_bits & kMsghBitsComplex) != 0u;
    const auto* base = reinterpret_cast<const std::uint8_t*>(msg);
    std::size_t off = sizeof(darwin::MachMsgHeader);

    if (qm.is_complex && off + sizeof(darwin::MachMsgBody) <= send_size) {
        darwin::MachMsgBody body{};
        std::memcpy(&body, base + off, sizeof(body));
        off += sizeof(body);

        std::lock_guard<std::mutex> lock(mu_);
        auto* space = get_task_locked(task_id);
        if (space == nullptr) {
            return kMachSendInvalidDest;
        }
        for (std::uint32_t i = 0; i < body.msgh_descriptor_count; ++i) {
            if (off + sizeof(darwin::MachMsgPortDescriptor) > send_size) {
                return kMachSendInvalidData;
            }
            const bool is_ool_or_ports =
                (off + sizeof(darwin::MachMsgOolDescriptor) <= send_size) &&
                (base[off + 15] == kMachMsgOolDescriptor ||
                 base[off + 15] == kMachMsgOolPortsDescriptor) &&
                (base[off + 14] == 0u);
            const std::uint8_t desc_type = is_ool_or_ports ? base[off + 15] : base[off + 11];
            if (desc_type == kMachMsgPortDescriptor) {
                darwin::MachMsgPortDescriptor pd{};
                std::memcpy(&pd, base + off, sizeof(pd));
                off += sizeof(pd);
                PortDescriptorData pdd;
                pdd.disposition = pd.disposition;
                auto pit = space->names.find(pd.name);
                if (pit != space->names.end()) {
                    pdd.port_id = pit->second.port_id;
                }
                qm.port_descs.push_back(pdd);
            } else if (desc_type == kMachMsgOolDescriptor &&
                       off + sizeof(darwin::MachMsgOolDescriptor) <= send_size) {
                darwin::MachMsgOolDescriptor ool{};
                std::memcpy(&ool, base + off, sizeof(ool));
                off += sizeof(ool);
                OolDescriptorData od;
                od.copy = ool.copy;
                od.deallocate = ool.deallocate;
                if (ool.address != 0 && ool.size > 0) {
                    od.bytes.resize(ool.size);
                    std::memcpy(od.bytes.data(),
                                reinterpret_cast<const void*>(static_cast<std::uintptr_t>(ool.address)),
                                ool.size);
                }
                qm.ool_descs.push_back(std::move(od));
            } else if (desc_type == kMachMsgOolPortsDescriptor &&
                       off + sizeof(MachMsgOolPortsDescriptor) <= send_size) {
                MachMsgOolPortsDescriptor oolp{};
                std::memcpy(&oolp, base + off, sizeof(oolp));
                off += sizeof(oolp);
                OolPortsDescriptorData opd;
                opd.disposition = oolp.disposition;
                opd.copy = oolp.copy;
                opd.deallocate = oolp.deallocate;
                if (oolp.address != 0 && oolp.count > 0) {
                    const auto* names = reinterpret_cast<const std::uint32_t*>(
                        static_cast<std::uintptr_t>(oolp.address));
                    for (std::uint32_t k = 0; k < oolp.count; ++k) {
                        auto pit = space->names.find(names[k]);
                        opd.port_ids.push_back(pit != space->names.end() ? pit->second.port_id : kMachPortNull);
                    }
                }
                qm.ool_port_descs.push_back(std::move(opd));
            } else {
                return kMachSendInvalidData;
            }
        }
    }
    if (off < send_size) {
        qm.inline_data.assign(base + off, base + send_size);
    }
    return send_queued_msg(task_id, msg->msgh_remote_port, std::move(qm));
}

std::int32_t IpcSubsystem::mach_msg_receive(std::uint32_t task_id,
                                            darwin::MachMsgHeader* msg,
                                            std::uint32_t rcv_size,
                                            std::uint32_t rcv_name,
                                            std::uint32_t options,
                                            std::uint32_t timeout_ms) {
    if (msg == nullptr || rcv_size < sizeof(darwin::MachMsgHeader)) {
        return kMachRcvInvalidData;
    }
    const std::uint32_t effective_timeout = (options & kMachRcvTimeout) != 0u ? timeout_ms : 0xFFFFFFFFu;
    QueuedMachMsg qm;
    const std::int32_t rc = recv_queued_msg(task_id, rcv_name, &qm, effective_timeout);
    if (rc != kMachMsgSuccess) {
        return rc;
    }
    auto* base = reinterpret_cast<std::uint8_t*>(msg);
    std::size_t needed = sizeof(darwin::MachMsgHeader) + qm.inline_data.size();
    const std::size_t desc_count = qm.port_descs.size() + qm.ool_descs.size() + qm.ool_port_descs.size();
    if (qm.is_complex) {
        needed += sizeof(darwin::MachMsgBody) +
                  qm.port_descs.size() * sizeof(darwin::MachMsgPortDescriptor) +
                  qm.ool_descs.size() * sizeof(darwin::MachMsgOolDescriptor) +
                  qm.ool_port_descs.size() * sizeof(MachMsgOolPortsDescriptor);
    }
    if (needed > rcv_size) {
        msg->msgh_size = static_cast<std::uint32_t>(needed);
        return kMachRcvTooLarge;
    }
    *msg = qm.header;
    msg->msgh_size = static_cast<std::uint32_t>(needed);
    std::size_t off = sizeof(darwin::MachMsgHeader);
    if (qm.is_complex) {
        darwin::MachMsgBody body{};
        body.msgh_descriptor_count = static_cast<std::uint32_t>(desc_count);
        std::memcpy(base + off, &body, sizeof(body));
        off += sizeof(body);

        std::lock_guard<std::mutex> lock(mu_);
        auto* space = get_task_locked(task_id);
        for (const auto& pd : qm.port_descs) {
            darwin::MachMsgPortDescriptor wire{};
            wire.disposition = pd.disposition;
            wire.type = kMachMsgPortDescriptor;
            if (space != nullptr && pd.port_id != kMachPortNull) {
                wire.name = insert_send_right_for_port_locked(*space, pd.port_id);
            }
            std::memcpy(base + off, &wire, sizeof(wire));
            off += sizeof(wire);
        }
        for (const auto& od : qm.ool_descs) {
            darwin::MachMsgOolDescriptor wire{};
            wire.size = static_cast<std::uint32_t>(od.bytes.size());
            wire.copy = od.copy;
            wire.deallocate = od.deallocate;
            wire.type = kMachMsgOolDescriptor;
            if (!od.bytes.empty()) {
                void* buf = std::malloc(od.bytes.size());
                if (buf != nullptr) {
                    std::memcpy(buf, od.bytes.data(), od.bytes.size());
                    wire.address = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(buf));
                }
            }
            std::memcpy(base + off, &wire, sizeof(wire));
            off += sizeof(wire);
        }
        for (const auto& opd : qm.ool_port_descs) {
            MachMsgOolPortsDescriptor wire{};
            wire.count = static_cast<std::uint32_t>(opd.port_ids.size());
            wire.copy = opd.copy;
            wire.deallocate = opd.deallocate;
            wire.disposition = opd.disposition;
            wire.type = kMachMsgOolPortsDescriptor;
            if (!opd.port_ids.empty()) {
                auto* arr = static_cast<std::uint32_t*>(
                    std::malloc(opd.port_ids.size() * sizeof(std::uint32_t)));
                if (arr != nullptr) {
                    for (std::size_t k = 0; k < opd.port_ids.size(); ++k) {
                        arr[k] = (space != nullptr && opd.port_ids[k] != kMachPortNull)
                                     ? insert_send_right_for_port_locked(*space, opd.port_ids[k])
                                     : kMachPortNull;
                    }
                    wire.address = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(arr));
                }
            }
            std::memcpy(base + off, &wire, sizeof(wire));
            off += sizeof(wire);
        }
    }
    if (!qm.inline_data.empty()) {
        std::memcpy(base + off, qm.inline_data.data(), qm.inline_data.size());
    }
    return kMachMsgSuccess;
}

std::int32_t IpcSubsystem::mach_msg_peek(std::uint32_t task_id,
                                         std::uint32_t rcv_name,
                                         darwin::MachMsgHeader* out_header,
                                         std::uint32_t* out_msg_size) {
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kMachRcvInvalidName;
    }
    auto it = space->names.find(rcv_name);
    if (it == space->names.end()) {
        return kMachRcvInvalidName;
    }
    auto* obj = get_port_locked(it->second.port_id);
    if (obj == nullptr || !obj->alive) {
        return kMachRcvPortDied;
    }
    if (obj->queue.empty()) {
        return kMachRcvTimedOut;
    }
    const auto& front = obj->queue.front();
    if (out_header != nullptr) {
        *out_header = front.header;
    }
    if (out_msg_size != nullptr) {
        *out_msg_size = front.header.msgh_size;
    }
    return kMachMsgSuccess;
}

std::int32_t IpcSubsystem::bootstrap_register(std::uint32_t task_id,
                                              std::string_view service_name,
                                              std::uint32_t port_name) {
    if (service_name.empty()) {
        return kKernInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    auto it = space->names.find(port_name);
    if (it == space->names.end()) {
        return kKernInvalidName;
    }
    bootstrap_registry_[std::string(service_name)] = it->second.port_id;
    return kKernSuccess;
}

std::int32_t IpcSubsystem::bootstrap_look_up(std::uint32_t task_id,
                                             std::string_view service_name,
                                             std::uint32_t* out_port_name) {
    if (out_port_name == nullptr || service_name.empty()) {
        return kKernInvalidArgument;
    }
    std::lock_guard<std::mutex> lock(mu_);
    auto* space = get_task_locked(task_id);
    if (space == nullptr) {
        return kKernInvalidTask;
    }
    auto it = bootstrap_registry_.find(std::string(service_name));
    if (it == bootstrap_registry_.end()) {
        return kKernNameExists;
    }
    *out_port_name = insert_send_right_for_port_locked(*space, it->second);
    return kKernSuccess;
}

std::int32_t IpcSubsystem::bootstrap_unregister(std::string_view service_name) {
    std::lock_guard<std::mutex> lock(mu_);
    const auto erased = bootstrap_registry_.erase(std::string(service_name));
    return erased > 0 ? kKernSuccess : kKernInvalidName;
}

} // namespace winxnu::kernel
