// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "kernel/darwin.h"
#include "pal/shm_win.h"

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace winxnu::kernel {

// ============================================================================
// Mach kern_return_t codes
// ============================================================================
inline constexpr std::int32_t kKernSuccess = 0;
inline constexpr std::int32_t kKernInvalidAddress = 1;
inline constexpr std::int32_t kKernProtectionFailure = 2;
inline constexpr std::int32_t kKernNoSpace = 3;
inline constexpr std::int32_t kKernInvalidArgument = 4;
inline constexpr std::int32_t kKernFailure = 5;
inline constexpr std::int32_t kKernResourceShortage = 6;
inline constexpr std::int32_t kKernNotReceiver = 7;
inline constexpr std::int32_t kKernNoAccess = 8;
inline constexpr std::int32_t kKernMemoryFailure = 9;
inline constexpr std::int32_t kKernMemoryError = 10;
inline constexpr std::int32_t kKernInvalidTask = 16;
inline constexpr std::int32_t kKernInvalidRight = 17;
inline constexpr std::int32_t kKernInvalidName = 15;
inline constexpr std::int32_t kKernInvalidValue = 18;
inline constexpr std::int32_t kKernUrefsOverflow = 19;
inline constexpr std::int32_t kKernInvalidCapability = 20;
inline constexpr std::int32_t kKernRightExists = 21;
inline constexpr std::int32_t kKernInvalidHost = 22;
inline constexpr std::int32_t kKernNameExists = 13;
inline constexpr std::int32_t kKernNotInSet = 12;
inline constexpr std::int32_t kKernNotSupported = 46;
inline constexpr std::int32_t kKernOperationTimedOut = 49;
inline constexpr std::int32_t kKernAborted = 14;

// ============================================================================
// Mach port constants
// ============================================================================
inline constexpr std::uint32_t kMachPortNull = 0u;
inline constexpr std::uint32_t kMachPortDead = 0xFFFFFFFFu;

enum MachPortRight : std::uint32_t {
    kMachPortRightSend = 0,
    kMachPortRightReceive = 1,
    kMachPortRightSendOnce = 2,
    kMachPortRightPortSet = 3,
    kMachPortRightDeadName = 4,
    kMachPortRightNumber = 5,
};

// Mach message header bitfield helpers
inline constexpr std::uint32_t kMsghBitsRemoteMask = 0x0000001Fu;
inline constexpr std::uint32_t kMsghBitsLocalMask = 0x00001F00u;
inline constexpr std::uint32_t kMsghBitsComplex = 0x80000000u;

constexpr std::uint32_t msgh_bits_make(std::uint32_t remote, std::uint32_t local) noexcept {
    return (remote & kMsghBitsRemoteMask) | ((local & kMsghBitsRemoteMask) << 8);
}
constexpr std::uint32_t msgh_bits_remote(std::uint32_t bits) noexcept {
    return bits & kMsghBitsRemoteMask;
}
constexpr std::uint32_t msgh_bits_local(std::uint32_t bits) noexcept {
    return (bits & kMsghBitsLocalMask) >> 8;
}

// Mach message type names (dispositions)
inline constexpr std::uint32_t kMachMsgTypeMoveReceive = 16;
inline constexpr std::uint32_t kMachMsgTypeMoveSend = 17;
inline constexpr std::uint32_t kMachMsgTypeMoveSendOnce = 18;
inline constexpr std::uint32_t kMachMsgTypeCopySend = 19;
inline constexpr std::uint32_t kMachMsgTypeMakeSend = 20;
inline constexpr std::uint32_t kMachMsgTypeMakeSendOnce = 21;
inline constexpr std::uint32_t kMachMsgTypePortReceive = kMachMsgTypeMoveReceive;
inline constexpr std::uint32_t kMachMsgTypePortSend = kMachMsgTypeMoveSend;
inline constexpr std::uint32_t kMachMsgTypePortSendOnce = kMachMsgTypeMoveSendOnce;

// Descriptor types
inline constexpr std::uint8_t kMachMsgPortDescriptor = 0;
inline constexpr std::uint8_t kMachMsgOolDescriptor = 1;
inline constexpr std::uint8_t kMachMsgOolPortsDescriptor = 2;

// mach_msg options
inline constexpr std::uint32_t kMachSendMsg = 0x00000001u;
inline constexpr std::uint32_t kMachRcvMsg = 0x00000002u;
inline constexpr std::uint32_t kMachSendTimeout = 0x00000010u;
inline constexpr std::uint32_t kMachRcvTimeout = 0x00000100u;
inline constexpr std::uint32_t kMachRcvLarge = 0x00000004u;
inline constexpr std::uint32_t kMachRcvLargeIdentity = 0x00000008u;

// mach_msg return codes
inline constexpr std::int32_t kMachMsgSuccess = 0;
inline constexpr std::int32_t kMachSendInvalidDest = 0x10000003;
inline constexpr std::int32_t kMachSendTimedOut = 0x10000004;
inline constexpr std::int32_t kMachSendInvalidHeader = 0x10000006;
inline constexpr std::int32_t kMachSendInvalidData = 0x10000002;
inline constexpr std::int32_t kMachSendTooLarge = 0x1000000E;
inline constexpr std::int32_t kMachRcvInvalidName = 0x10004002;
inline constexpr std::int32_t kMachRcvTimedOut = 0x10004003;
inline constexpr std::int32_t kMachRcvTooLarge = 0x10004004;
inline constexpr std::int32_t kMachRcvInvalidData = 0x10004008;
inline constexpr std::int32_t kMachRcvPortDied = 0x10004009;
inline constexpr std::int32_t kMachRcvInSet = 0x1000400A;

// Notification IDs
inline constexpr std::int32_t kMachNotifyNoSenders = 70;
inline constexpr std::int32_t kMachNotifyDeadName = 72;

// Kernel object kinds attached to Mach ports
enum class KernelObjKind : std::uint8_t {
    None = 0,
    Task,
    Host,
    HostPriv,
    Thread,
    Clock,
    MemEntry,
    Semaphore,
    IoMain,
    IoObject,
    IoConnect,
    IoSurface,
    Fileport,
};

struct PortDescriptorData {
    std::uint32_t port_id = kMachPortNull;
    std::uint8_t disposition = 0;
};

struct OolDescriptorData {
    std::vector<std::uint8_t> bytes;
    std::uint8_t copy = 0;
    std::uint8_t deallocate = 0;
};

struct OolPortsDescriptorData {
    std::vector<std::uint32_t> port_ids;
    std::uint8_t disposition = 0;
    std::uint8_t copy = 0;
    std::uint8_t deallocate = 0;
};

struct QueuedMachMsg {
    darwin::MachMsgHeader header{};
    std::uint32_t local_port_id = kMachPortNull;
    bool is_complex = false;
    std::vector<PortDescriptorData> port_descs;
    std::vector<OolDescriptorData> ool_descs;
    std::vector<OolPortsDescriptorData> ool_port_descs;
    std::vector<std::uint8_t> inline_data;
};

struct PortEntry {
    std::uint32_t name = kMachPortNull;
    std::uint32_t port_id = kMachPortNull;
    std::uint32_t rights_mask = 0; // bitmask of (1u << MachPortRight)
    std::uint32_t send_urefs = 0;
    std::uint32_t send_once_urefs = 0;
    std::uint32_t dead_name_urefs = 0;
    std::uint32_t dead_name_notify_port = kMachPortNull;
    std::uint32_t no_senders_notify_port = kMachPortNull;
    std::uint32_t no_senders_threshold = 0;
    std::unordered_set<std::uint32_t> port_set_members; // for PORT_SET rights
    std::uint32_t member_of_set = kMachPortNull;        // for RECEIVE rights
};

struct PortObject {
    std::uint32_t id = kMachPortNull;
    bool alive = true;
    std::uint32_t owner_task = 0;
    std::uint32_t receiver_name = kMachPortNull;
    std::uint32_t send_count = 0;
    std::uint32_t send_once_count = 0;
    std::uint32_t msg_limit = 64;
    KernelObjKind kobj_kind = KernelObjKind::None;
    std::uint64_t kobj_handle = 0;
    std::deque<QueuedMachMsg> queue;
    std::vector<std::pair<std::uint32_t, std::uint32_t>> dead_name_watchers; // (task_id, notify_port_name)
    std::uint32_t no_senders_notify_task = 0;
    std::uint32_t no_senders_notify_port_name = kMachPortNull;
    std::uint32_t no_senders_threshold = 0;
};

struct TaskIpcSpace {
    std::uint32_t task_id = 0;
    std::uint32_t next_name = 0x103u;
    std::uint32_t task_self_port = kMachPortNull;
    std::uint32_t host_self_port = kMachPortNull;
    std::uint32_t host_priv_port = kMachPortNull;
    std::uint32_t thread_self_port = kMachPortNull;
    std::uint32_t bootstrap_port = kMachPortNull;
    std::uint32_t special_ports[16]{};
    std::unordered_map<std::uint32_t, PortEntry> names;
};

struct MachMsgOolPortsDescriptor {
    std::uint64_t address;
    std::uint32_t count;
    std::uint8_t deallocate;
    std::uint8_t copy;
    std::uint8_t disposition;
    std::uint8_t type;
};
static_assert(sizeof(MachMsgOolPortsDescriptor) == 16);

class IpcSubsystem {
public:
    IpcSubsystem() = default;
    ~IpcSubsystem() = default;

    IpcSubsystem(const IpcSubsystem&) = delete;
    IpcSubsystem& operator=(const IpcSubsystem&) = delete;

    // Optional SHM arena attachment for cross-process synchronization.
    void attach_shm(pal::ShmArena* shm) noexcept;
    [[nodiscard]] pal::ShmArena* shm() const noexcept { return shm_; }

    // Initializes a task's IPC port space with task_self, host_self, thread_self.
    std::uint32_t create_task_space(std::uint32_t task_id);
    void destroy_task_space(std::uint32_t task_id);

    // Core port allocation & right management
    std::int32_t port_allocate(std::uint32_t task_id, std::uint32_t right, std::uint32_t* out_name);
    std::int32_t port_deallocate(std::uint32_t task_id, std::uint32_t name);
    std::int32_t port_destroy(std::uint32_t task_id, std::uint32_t name);
    std::int32_t port_insert_right(std::uint32_t task_id,
                                   std::uint32_t name,
                                   std::uint32_t poly,
                                   std::uint32_t poly_type);
    std::int32_t port_mod_refs(std::uint32_t task_id,
                               std::uint32_t name,
                               std::uint32_t right,
                               std::int32_t delta);
    std::int32_t port_get_refs(std::uint32_t task_id,
                               std::uint32_t name,
                               std::uint32_t right,
                               std::uint32_t* out_refs);
    std::int32_t port_type(std::uint32_t task_id, std::uint32_t name, std::uint32_t* out_type);

    // Port sets
    std::int32_t port_insert_member(std::uint32_t task_id, std::uint32_t member, std::uint32_t pset);
    std::int32_t port_extract_member(std::uint32_t task_id, std::uint32_t member, std::uint32_t pset);
    std::int32_t port_move_member(std::uint32_t task_id, std::uint32_t member, std::uint32_t after_pset);

    // Notifications (MACH_NOTIFY_DEAD_NAME, MACH_NOTIFY_NO_SENDERS)
    std::int32_t port_request_notification(std::uint32_t task_id,
                                           std::uint32_t name,
                                           std::int32_t msgid,
                                           std::uint32_t sync,
                                           std::uint32_t notify_port,
                                           std::uint32_t* previous_out);

    // Kernel object association
    std::int32_t allocate_kobject_port(std::uint32_t task_id,
                                       KernelObjKind kind,
                                       std::uint64_t handle,
                                       std::uint32_t* out_name);
    bool query_kobject(std::uint32_t task_id,
                       std::uint32_t name,
                       KernelObjKind* out_kind,
                       std::uint64_t* out_handle);

    // Special task ports
    std::uint32_t task_self_port(std::uint32_t task_id);
    std::uint32_t host_self_port(std::uint32_t task_id);
    std::uint32_t host_priv_port(std::uint32_t task_id);
    std::uint32_t thread_self_port(std::uint32_t task_id);
    std::int32_t task_get_special_port(std::uint32_t task_id, std::int32_t which, std::uint32_t* out_port);
    std::int32_t task_set_special_port(std::uint32_t task_id, std::int32_t which, std::uint32_t port);

    // Message send / receive / peek
    std::int32_t mach_msg_send(std::uint32_t task_id,
                               const darwin::MachMsgHeader* msg,
                               std::uint32_t send_size,
                               std::uint32_t options,
                               std::uint32_t timeout_ms);
    std::int32_t mach_msg_receive(std::uint32_t task_id,
                                  darwin::MachMsgHeader* msg,
                                  std::uint32_t rcv_size,
                                  std::uint32_t rcv_name,
                                  std::uint32_t options,
                                  std::uint32_t timeout_ms);
    std::int32_t mach_msg_peek(std::uint32_t task_id,
                               std::uint32_t rcv_name,
                               darwin::MachMsgHeader* out_header,
                               std::uint32_t* out_msg_size);

    // High-level structured send/receive helpers (convenient for tests & kernel internal IPC)
    std::int32_t send_queued_msg(std::uint32_t task_id, std::uint32_t remote_name, QueuedMachMsg msg);
    std::int32_t recv_queued_msg(std::uint32_t task_id,
                                 std::uint32_t rcv_name,
                                 QueuedMachMsg* out_msg,
                                 std::uint32_t timeout_ms);

    // Bootstrap registry (bootstrap_register / bootstrap_look_up)
    std::int32_t bootstrap_register(std::uint32_t task_id,
                                    std::string_view service_name,
                                    std::uint32_t port_name);
    std::int32_t bootstrap_look_up(std::uint32_t task_id,
                                   std::string_view service_name,
                                   std::uint32_t* out_port_name);
    std::int32_t bootstrap_unregister(std::string_view service_name);

private:
    TaskIpcSpace* get_task_locked(std::uint32_t task_id);
    PortObject* get_port_locked(std::uint32_t port_id);
    std::uint32_t alloc_port_name_locked(TaskIpcSpace& space);
    std::uint32_t alloc_port_object_locked(std::uint32_t owner_task,
                                           KernelObjKind kind = KernelObjKind::None,
                                           std::uint64_t handle = 0);
    std::uint32_t insert_send_right_for_port_locked(TaskIpcSpace& space, std::uint32_t port_id);
    void fire_dead_name_locked(PortObject& obj);
    void maybe_fire_no_senders_locked(PortObject& obj);
    bool dequeue_from_port_or_set_locked(TaskIpcSpace& space,
                                         std::uint32_t rcv_name,
                                         QueuedMachMsg* out_msg,
                                         std::uint32_t* out_local_name);
    void notify_all_waiters() noexcept;

    pal::ShmArena* shm_ = nullptr;
    std::mutex mu_;
    std::condition_variable cv_;
    std::uint32_t next_port_id_ = 1;
    std::unordered_map<std::uint32_t, PortObject> ports_;
    std::unordered_map<std::uint32_t, TaskIpcSpace> tasks_;
    std::unordered_map<std::string, std::uint32_t> bootstrap_registry_; // name -> port_id
};

} // namespace winxnu::kernel
