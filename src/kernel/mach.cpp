// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/mach.h"

#include "kernel/ipc.h"
#include "kernel/mig.h"
#include "kernel/sem.h"
#include "pal/time_win.h"
#include "pal/vm_win.h"

#include <chrono>
#include <cstring>
#include <thread>

namespace winxnu::kernel {

namespace {

bool resolve_sem_id(KernelContext& ctx, std::uint32_t sem_port, std::uint64_t* out_id) {
    if (ctx.ipc == nullptr || out_id == nullptr) {
        return false;
    }
    KernelObjKind kind = KernelObjKind::None;
    return ctx.ipc->query_kobject(ctx.guest_pid, sem_port, &kind, out_id) &&
           kind == KernelObjKind::Semaphore;
}

} // namespace

std::int64_t dispatch_mach_trap(KernelContext& ctx,
                                std::int32_t num,
                                const std::uint64_t args[8]) {
    switch (num) {
        case kMachTrapTaskSelfTrap:
            return ctx.ipc ? static_cast<std::int64_t>(ctx.ipc->task_self_port(ctx.guest_pid)) : 0;

        case kMachTrapHostSelfTrap:
            return ctx.ipc ? static_cast<std::int64_t>(ctx.ipc->host_self_port(ctx.guest_pid)) : 0;

        case kMachTrapThreadSelfTrap:
            return ctx.ipc ? static_cast<std::int64_t>(ctx.ipc->thread_self_port(ctx.guest_pid)) : 0;

        case kMachTrapMachReplyPort: {
            if (ctx.ipc == nullptr) {
                return kMachPortNull;
            }
            std::uint32_t port = kMachPortNull;
            if (ctx.ipc->port_allocate(ctx.guest_pid, kMachPortRightReceive, &port) != kKernSuccess) {
                return kMachPortNull;
            }
            return static_cast<std::int64_t>(port);
        }

        case kMachTrapMachMsgTrap: {
            if (ctx.ipc == nullptr) {
                return kMachSendInvalidDest;
            }
            auto* hdr = reinterpret_cast<darwin::MachMsgHeader*>(static_cast<std::uintptr_t>(args[0]));
            const auto option = static_cast<std::uint32_t>(args[1]);
            const auto send_size = static_cast<std::uint32_t>(args[2]);
            const auto rcv_size = static_cast<std::uint32_t>(args[3]);
            const auto rcv_name = static_cast<std::uint32_t>(args[4]);
            const auto timeout_ms = static_cast<std::uint32_t>(args[5]);
            if ((option & kMachSendMsg) != 0u) {
                const auto rc = ctx.ipc->mach_msg_send(ctx.guest_pid, hdr, send_size, option, timeout_ms);
                if (rc != kMachMsgSuccess) {
                    return rc;
                }
            }
            if ((option & kMachRcvMsg) != 0u) {
                return ctx.ipc->mach_msg_receive(ctx.guest_pid, hdr, rcv_size, rcv_name, option, timeout_ms);
            }
            return kMachMsgSuccess;
        }

        case kMachTrapMachMsg2Trap: {
            // mach_msg2_trap(data, option64, header_and_send_size, rcv_name, timeout, priority)
            if (ctx.ipc == nullptr) {
                return kMachSendInvalidDest;
            }
            auto* hdr = reinterpret_cast<darwin::MachMsgHeader*>(static_cast<std::uintptr_t>(args[0]));
            const auto option = static_cast<std::uint32_t>(args[1] & 0xFFFFFFFFu);
            const auto send_size = static_cast<std::uint32_t>(args[2] & 0xFFFFFFFFu);
            const auto rcv_size = static_cast<std::uint32_t>((args[2] >> 32) & 0xFFFFFFFFu);
            const auto rcv_name = static_cast<std::uint32_t>(args[3] & 0xFFFFFFFFu);
            const auto timeout_ms = static_cast<std::uint32_t>(args[4] & 0xFFFFFFFFu);
            if ((option & kMachSendMsg) != 0u) {
                const auto rc = ctx.ipc->mach_msg_send(ctx.guest_pid, hdr, send_size, option, timeout_ms);
                if (rc != kMachMsgSuccess) {
                    return rc;
                }
            }
            if ((option & kMachRcvMsg) != 0u) {
                return ctx.ipc->mach_msg_receive(ctx.guest_pid, hdr, rcv_size, rcv_name, option, timeout_ms);
            }
            return kMachMsgSuccess;
        }

        case kMachTrapMachTimebaseInfoTrap: {
            auto* info = reinterpret_cast<MachTimebaseInfo*>(static_cast<std::uintptr_t>(args[0]));
            if (info == nullptr) {
                return kKernInvalidArgument;
            }
            info->numer = 125u;
            info->denom = 3u;
            return kKernSuccess;
        }

        case kMachTrapMachWaitUntilTrap: {
            const std::uint64_t deadline_ticks = args[0];
            const std::uint64_t now_ticks = pal::mach_absolute_ticks_24mhz();
            if (deadline_ticks > now_ticks) {
                const std::uint64_t delta_ticks = deadline_ticks - now_ticks;
                const std::uint64_t delta_ns = (delta_ticks * 125ULL) / 3ULL;
                std::this_thread::sleep_for(std::chrono::nanoseconds(delta_ns));
            }
            return kKernSuccess;
        }

        case kMachTrapSemaphoreSignalTrap: {
            std::uint64_t sem_id = 0;
            if (!resolve_sem_id(ctx, static_cast<std::uint32_t>(args[0]), &sem_id)) {
                return kKernInvalidName;
            }
            return default_semaphore_registry().signal(sem_id);
        }

        case kMachTrapSemaphoreSignalAllTrap: {
            std::uint64_t sem_id = 0;
            if (!resolve_sem_id(ctx, static_cast<std::uint32_t>(args[0]), &sem_id)) {
                return kKernInvalidName;
            }
            return default_semaphore_registry().signal_all(sem_id);
        }

        case kMachTrapSemaphoreWaitTrap: {
            std::uint64_t sem_id = 0;
            if (!resolve_sem_id(ctx, static_cast<std::uint32_t>(args[0]), &sem_id)) {
                return kKernInvalidName;
            }
            return default_semaphore_registry().wait(sem_id);
        }

        case kMachTrapSemaphoreTimedwaitTrap: {
            std::uint64_t sem_id = 0;
            if (!resolve_sem_id(ctx, static_cast<std::uint32_t>(args[0]), &sem_id)) {
                return kKernInvalidName;
            }
            return default_semaphore_registry().timedwait(
                sem_id, static_cast<std::uint32_t>(args[1]), static_cast<std::uint32_t>(args[2]));
        }

        case kMachTrapKernrpcVmAllocate: {
            if (ctx.mig == nullptr) {
                return kKernFailure;
            }
            auto* addr = reinterpret_cast<std::uint64_t*>(static_cast<std::uintptr_t>(args[1]));
            return ctx.mig->mach_vm_allocate(ctx, addr, args[2], static_cast<std::uint32_t>(args[3]));
        }

        case kMachTrapKernrpcVmDeallocate: {
            if (ctx.mig == nullptr) {
                return kKernFailure;
            }
            return ctx.mig->mach_vm_deallocate(ctx, args[1], args[2]);
        }

        case kMachTrapKernrpcVmProtect: {
            if (ctx.mig == nullptr) {
                return kKernFailure;
            }
            return ctx.mig->mach_vm_protect(
                ctx, args[1], args[2], args[3] != 0, static_cast<std::uint32_t>(args[4]));
        }

        case kMachTrapKernrpcVmMap: {
            if (ctx.mig == nullptr) {
                return kKernFailure;
            }
            auto* addr = reinterpret_cast<std::uint64_t*>(static_cast<std::uintptr_t>(args[1]));
            return ctx.mig->mach_vm_map(ctx,
                                        addr,
                                        args[2],
                                        args[3],
                                        static_cast<std::uint32_t>(args[4]),
                                        static_cast<std::uint32_t>(args[5]),
                                        args[6],
                                        false,
                                        pal::kVmProtRW,
                                        kVmProtAll);
        }

        case kMachTrapKernrpcPortAllocate: {
            if (ctx.ipc == nullptr) {
                return kKernInvalidTask;
            }
            auto* out_name = reinterpret_cast<std::uint32_t*>(static_cast<std::uintptr_t>(args[2]));
            return ctx.ipc->port_allocate(
                ctx.guest_pid, static_cast<std::uint32_t>(args[1]), out_name);
        }

        case kMachTrapKernrpcPortDestroy:
            return ctx.ipc ? ctx.ipc->port_destroy(ctx.guest_pid, static_cast<std::uint32_t>(args[1]))
                           : kKernInvalidTask;

        case kMachTrapKernrpcPortDeallocate:
            return ctx.ipc ? ctx.ipc->port_deallocate(ctx.guest_pid, static_cast<std::uint32_t>(args[1]))
                           : kKernInvalidTask;

        case kMachTrapKernrpcPortModRefs:
            return ctx.ipc ? ctx.ipc->port_mod_refs(ctx.guest_pid,
                                                    static_cast<std::uint32_t>(args[1]),
                                                    static_cast<std::uint32_t>(args[2]),
                                                    static_cast<std::int32_t>(args[3]))
                           : kKernInvalidTask;

        case kMachTrapKernrpcPortMoveMember:
            return ctx.ipc ? ctx.ipc->port_move_member(ctx.guest_pid,
                                                       static_cast<std::uint32_t>(args[1]),
                                                       static_cast<std::uint32_t>(args[2]))
                           : kKernInvalidTask;

        case kMachTrapKernrpcPortInsertRight:
            return ctx.ipc ? ctx.ipc->port_insert_right(ctx.guest_pid,
                                                        static_cast<std::uint32_t>(args[1]),
                                                        static_cast<std::uint32_t>(args[2]),
                                                        static_cast<std::uint32_t>(args[3]))
                           : kKernInvalidTask;

        case kMachTrapKernrpcPortInsertMember:
            return ctx.ipc ? ctx.ipc->port_insert_member(ctx.guest_pid,
                                                         static_cast<std::uint32_t>(args[1]),
                                                         static_cast<std::uint32_t>(args[2]))
                           : kKernInvalidTask;

        case kMachTrapKernrpcPortExtractMember:
            return ctx.ipc ? ctx.ipc->port_extract_member(ctx.guest_pid,
                                                          static_cast<std::uint32_t>(args[1]),
                                                          static_cast<std::uint32_t>(args[2]))
                           : kKernInvalidTask;

        case kMachTrapPidForTask: {
            auto* out_pid = reinterpret_cast<std::uint32_t*>(static_cast<std::uintptr_t>(args[1]));
            if (out_pid == nullptr) {
                return kKernInvalidArgument;
            }
            if (ctx.ipc == nullptr) {
                return kKernInvalidTask;
            }
            KernelObjKind kind = KernelObjKind::None;
            std::uint64_t pid = 0;
            if (!ctx.ipc->query_kobject(ctx.guest_pid, static_cast<std::uint32_t>(args[0]), &kind, &pid) ||
                kind != KernelObjKind::Task) {
                return kKernFailure;
            }
            *out_pid = static_cast<std::uint32_t>(pid);
            return kKernSuccess;
        }

        case kMachTrapTaskForPid: {
            auto* out_port = reinterpret_cast<std::uint32_t*>(static_cast<std::uintptr_t>(args[2]));
            if (out_port == nullptr || ctx.ipc == nullptr) {
                return kKernInvalidArgument;
            }
            if (static_cast<std::uint32_t>(args[1]) == ctx.guest_pid) {
                *out_port = ctx.ipc->task_self_port(ctx.guest_pid);
                return kKernSuccess;
            }
            return kKernFailure;
        }

        default:
            return kKernNotSupported;
    }
}

} // namespace winxnu::kernel
