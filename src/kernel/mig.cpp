// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/mig.h"

#include "kernel/sem.h"
#include "pal/time_win.h"
#include "pal/vm_win.h"

#include <cstring>
#include <string>

namespace winxnu::kernel {

namespace {

constexpr std::uint64_t align_up_page(std::uint64_t val) noexcept {
    const std::uint64_t mask = kHostPageSize - 1u;
    return (val + mask) & ~mask;
}

void write_mig_reply_kr(darwin::MachMsgHeader* reply,
                        std::size_t reply_cap,
                        std::int32_t req_id,
                        std::int32_t kr) noexcept {
    if (reply == nullptr || reply_cap < sizeof(darwin::MachMsgHeader) + sizeof(std::int32_t)) {
        return;
    }
    reply->msgh_bits = msgh_bits_make(kMachMsgTypePortSendOnce, 0);
    reply->msgh_size = static_cast<std::uint32_t>(sizeof(darwin::MachMsgHeader) + sizeof(std::int32_t));
    reply->msgh_remote_port = kMachPortNull;
    reply->msgh_local_port = kMachPortNull;
    reply->msgh_voucher_port = kMachPortNull;
    reply->msgh_id = req_id + 100;
    auto* payload = reinterpret_cast<std::uint8_t*>(reply) + sizeof(darwin::MachMsgHeader);
    std::memcpy(payload, &kr, sizeof(kr));
}

} // namespace

std::int32_t MigSubsystem::host_info(std::int32_t flavor, HostBasicInfo* out_info) {
    (void)flavor;
    if (out_info == nullptr) {
        return kKernInvalidArgument;
    }
    *out_info = HostBasicInfo{};
    return kKernSuccess;
}

std::int32_t MigSubsystem::host_page_size(std::size_t* out_page_size) {
    if (out_page_size == nullptr) {
        return kKernInvalidArgument;
    }
    *out_page_size = kHostPageSize;
    return kKernSuccess;
}

std::int32_t MigSubsystem::host_kernel_version(char* out_buf, std::size_t buf_len) {
    if (out_buf == nullptr || buf_len == 0) {
        return kKernInvalidArgument;
    }
    static constexpr const char kVer[] =
        "Darwin Kernel Version 24.0.0: WinXNU ARM64_T8103; root:winxnu/RELEASE_ARM64";
    std::size_t n = sizeof(kVer) - 1;
    if (n >= buf_len) {
        n = buf_len - 1;
    }
    std::memcpy(out_buf, kVer, n);
    out_buf[n] = '\0';
    return kKernSuccess;
}

std::int32_t MigSubsystem::host_get_clock_service(KernelContext& ctx,
                                                  std::uint32_t task_id,
                                                  std::int32_t clock_id,
                                                  std::uint32_t* out_clock_port) {
    if (ctx.ipc == nullptr || out_clock_port == nullptr) {
        return kKernInvalidArgument;
    }
    return ctx.ipc->allocate_kobject_port(
        task_id, KernelObjKind::Clock, static_cast<std::uint64_t>(clock_id), out_clock_port);
}

std::int32_t MigSubsystem::host_get_io_main(KernelContext& ctx,
                                            std::uint32_t task_id,
                                            std::uint32_t* out_io_main_port) {
    if (ctx.ipc == nullptr || out_io_main_port == nullptr) {
        return kKernInvalidArgument;
    }
    return ctx.ipc->allocate_kobject_port(task_id, KernelObjKind::IoMain, 1, out_io_main_port);
}

std::int32_t MigSubsystem::host_reboot(KernelContext& ctx, std::uint32_t options) {
    const RebootAction action = (options == 0x8u) ? RebootAction::Halt : RebootAction::Reboot;
    if (ctx.on_reboot) {
        ctx.on_reboot(action, "host_reboot");
    }
    return kKernSuccess;
}

std::int32_t MigSubsystem::task_info(KernelContext& ctx, std::int32_t flavor, TaskBasicInfo* out_info) {
    (void)flavor;
    if (out_info == nullptr) {
        return kKernInvalidArgument;
    }
    TaskBasicInfo info{};
    if (ctx.vm != nullptr) {
        const auto vmas = ctx.vm->snapshot_vmas();
        std::uint64_t total = 0;
        for (const auto& v : vmas) {
            total += v.size;
        }
        info.virtual_size = total;
        info.resident_size = total;
    }
    *out_info = info;
    return kKernSuccess;
}

std::int32_t MigSubsystem::task_get_special_port(KernelContext& ctx,
                                                 std::uint32_t task_id,
                                                 std::int32_t which,
                                                 std::uint32_t* out_port) {
    if (ctx.ipc == nullptr) {
        return kKernInvalidTask;
    }
    return ctx.ipc->task_get_special_port(task_id, which, out_port);
}

std::int32_t MigSubsystem::task_set_special_port(KernelContext& ctx,
                                                 std::uint32_t task_id,
                                                 std::int32_t which,
                                                 std::uint32_t port) {
    if (ctx.ipc == nullptr) {
        return kKernInvalidTask;
    }
    return ctx.ipc->task_set_special_port(task_id, which, port);
}

std::int32_t MigSubsystem::clock_get_time(std::int32_t clock_id, darwin::DarwinTimespec* out_ts) {
    if (out_ts == nullptr) {
        return kKernInvalidArgument;
    }
    if (clock_id == 0) {
        // CALENDAR_CLOCK
        const auto ts = pal::wall_clock_timespec();
        out_ts->tv_sec = ts.tv_sec;
        out_ts->tv_nsec = ts.tv_nsec;
    } else {
        // SYSTEM_CLOCK (monotonic)
        const std::uint64_t ns = pal::mach_absolute_time_ns();
        out_ts->tv_sec = static_cast<std::int64_t>(ns / 1000000000ULL);
        out_ts->tv_nsec = static_cast<std::int64_t>(ns % 1000000000ULL);
    }
    return kKernSuccess;
}

std::int32_t MigSubsystem::semaphore_create(KernelContext& ctx,
                                            std::uint32_t task_id,
                                            std::int32_t policy,
                                            std::int32_t value,
                                            std::uint32_t* out_sem_port) {
    (void)policy;
    if (ctx.ipc == nullptr || out_sem_port == nullptr) {
        return kKernInvalidArgument;
    }
    const std::uint64_t sem_id = default_semaphore_registry().create(value);
    return ctx.ipc->allocate_kobject_port(
        task_id, KernelObjKind::Semaphore, sem_id, out_sem_port);
}

std::int32_t MigSubsystem::semaphore_destroy(KernelContext& ctx,
                                             std::uint32_t task_id,
                                             std::uint32_t sem_port) {
    if (ctx.ipc == nullptr) {
        return kKernInvalidArgument;
    }
    KernelObjKind kind = KernelObjKind::None;
    std::uint64_t sem_id = 0;
    if (!ctx.ipc->query_kobject(task_id, sem_port, &kind, &sem_id) ||
        kind != KernelObjKind::Semaphore) {
        return kKernInvalidRight;
    }
    const std::int32_t rc = default_semaphore_registry().destroy(sem_id);
    (void)ctx.ipc->port_deallocate(task_id, sem_port);
    return rc;
}

std::int32_t MigSubsystem::mach_vm_allocate(KernelContext& ctx,
                                            std::uint64_t* address_inout,
                                            std::uint64_t size,
                                            std::uint32_t flags) {
    if (ctx.vm == nullptr || address_inout == nullptr || size == 0) {
        return kKernInvalidArgument;
    }
    const std::uintptr_t hint =
        (flags & kVmFlagsAnywhere) != 0u ? 0u : static_cast<std::uintptr_t>(*address_inout);
    const std::size_t aligned = static_cast<std::size_t>(align_up_page(size));
    auto res = ctx.vm->alloc_anon(hint, aligned, pal::kVmProtRW);
    if (!res.ok()) {
        return kKernNoSpace;
    }
    *address_inout = static_cast<std::uint64_t>(res.value());
    return kKernSuccess;
}

std::int32_t MigSubsystem::mach_vm_deallocate(KernelContext& ctx,
                                              std::uint64_t address,
                                              std::uint64_t size) {
    if (ctx.vm == nullptr || size == 0) {
        return kKernInvalidArgument;
    }
    const std::size_t aligned = static_cast<std::size_t>(align_up_page(size));
    auto st = ctx.vm->unmap(static_cast<std::uintptr_t>(address), aligned);
    return st.ok() ? kKernSuccess : kKernInvalidAddress;
}

std::int32_t MigSubsystem::mach_vm_protect(KernelContext& ctx,
                                           std::uint64_t address,
                                           std::uint64_t size,
                                           bool set_maximum,
                                           std::uint32_t new_protection) {
    (void)set_maximum;
    if (ctx.vm == nullptr || size == 0) {
        return kKernInvalidArgument;
    }
    const std::size_t aligned = static_cast<std::size_t>(align_up_page(size));
    auto st = ctx.vm->protect(
        static_cast<std::uintptr_t>(address), aligned, new_protection & kVmProtAll);
    return st.ok() ? kKernSuccess : kKernProtectionFailure;
}

bool MigSubsystem::lookup_mem_entry(KernelContext& ctx,
                                    std::uint32_t task_id,
                                    std::uint32_t port_name,
                                    MemEntryObject* out_entry) {
    if (ctx.ipc == nullptr || out_entry == nullptr) {
        return false;
    }
    KernelObjKind kind = KernelObjKind::None;
    std::uint64_t id = 0;
    if (!ctx.ipc->query_kobject(task_id, port_name, &kind, &id) ||
        kind != KernelObjKind::MemEntry) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mu_);
    auto it = mem_entries_.find(id);
    if (it == mem_entries_.end()) {
        return false;
    }
    *out_entry = it->second;
    return true;
}

std::int32_t MigSubsystem::mach_vm_map(KernelContext& ctx,
                                       std::uint64_t* address_inout,
                                       std::uint64_t size,
                                       std::uint64_t mask,
                                       std::uint32_t flags,
                                       std::uint32_t mem_entry_port,
                                       std::uint64_t offset,
                                       bool copy,
                                       std::uint32_t cur_prot,
                                       std::uint32_t max_prot) {
    (void)mask;
    (void)offset;
    (void)copy;
    (void)max_prot;
    if (ctx.vm == nullptr || address_inout == nullptr || size == 0) {
        return kKernInvalidArgument;
    }
    std::uint32_t effective_prot = cur_prot & kVmProtAll;
    if (mem_entry_port != kMachPortNull) {
        MemEntryObject entry{};
        if (!lookup_mem_entry(ctx, ctx.guest_pid, mem_entry_port, &entry)) {
            return kKernInvalidCapability;
        }
        if ((effective_prot & ~entry.max_prot) != 0u) {
            return kKernProtectionFailure;
        }
    }
    const std::uintptr_t hint =
        (flags & kVmFlagsAnywhere) != 0u ? 0u : static_cast<std::uintptr_t>(*address_inout);
    const std::size_t aligned = static_cast<std::size_t>(align_up_page(size));
    auto res = ctx.vm->alloc_anon(hint, aligned, effective_prot);
    if (!res.ok()) {
        return kKernNoSpace;
    }
    *address_inout = static_cast<std::uint64_t>(res.value());
    return kKernSuccess;
}

std::int32_t MigSubsystem::mach_vm_remap(KernelContext& ctx,
                                         std::uint64_t* target_address_inout,
                                         std::uint64_t size,
                                         std::uint32_t flags,
                                         std::uint64_t src_address,
                                         bool copy,
                                         std::uint32_t* cur_prot_out,
                                         std::uint32_t* max_prot_out) {
    (void)copy;
    if (ctx.vm == nullptr || target_address_inout == nullptr || size == 0) {
        return kKernInvalidArgument;
    }
    auto src_vma = ctx.vm->query_vma(static_cast<std::uintptr_t>(src_address));
    const std::uint32_t prot = src_vma.ok() ? src_vma->prot : pal::kVmProtRW;
    const std::uintptr_t hint =
        (flags & kVmFlagsAnywhere) != 0u ? 0u : static_cast<std::uintptr_t>(*target_address_inout);
    const std::size_t aligned = static_cast<std::size_t>(align_up_page(size));
    auto res = ctx.vm->alloc_anon(hint, aligned, pal::kVmProtRW);
    if (!res.ok()) {
        return kKernNoSpace;
    }
    std::memcpy(reinterpret_cast<void*>(res.value()),
                reinterpret_cast<const void*>(static_cast<std::uintptr_t>(src_address)),
                static_cast<std::size_t>(size));
    if (prot != pal::kVmProtRW) {
        (void)ctx.vm->protect(res.value(), aligned, prot);
    }
    *target_address_inout = static_cast<std::uint64_t>(res.value());
    if (cur_prot_out != nullptr) {
        *cur_prot_out = prot;
    }
    if (max_prot_out != nullptr) {
        *max_prot_out = kVmProtAll;
    }
    return kKernSuccess;
}

std::int32_t MigSubsystem::mach_vm_read_overwrite(KernelContext& ctx,
                                                  std::uint64_t src_address,
                                                  std::uint64_t size,
                                                  std::uint64_t dst_address,
                                                  std::uint64_t* out_size) {
    (void)ctx;
    if (src_address == 0 || dst_address == 0) {
        return kKernInvalidAddress;
    }
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(dst_address)),
                reinterpret_cast<const void*>(static_cast<std::uintptr_t>(src_address)),
                static_cast<std::size_t>(size));
    if (out_size != nullptr) {
        *out_size = size;
    }
    return kKernSuccess;
}

std::int32_t MigSubsystem::mach_vm_region_recurse(KernelContext& ctx,
                                                  std::uint64_t* address_inout,
                                                  MachVmRegionInfo* out_info) {
    if (ctx.vm == nullptr || address_inout == nullptr || out_info == nullptr) {
        return kKernInvalidArgument;
    }
    const auto vmas = ctx.vm->snapshot_vmas();
    for (const auto& v : vmas) {
        if (static_cast<std::uint64_t>(v.base) + v.size > *address_inout) {
            *address_inout = static_cast<std::uint64_t>(v.base);
            out_info->address = static_cast<std::uint64_t>(v.base);
            out_info->size = static_cast<std::uint64_t>(v.size);
            out_info->protection = v.prot;
            out_info->max_protection = kVmProtAll;
            out_info->inheritance = 1;
            return kKernSuccess;
        }
    }
    return kKernInvalidAddress;
}

std::int32_t MigSubsystem::mach_make_memory_entry_64(KernelContext& ctx,
                                                     std::uint32_t task_id,
                                                     std::uint64_t* size_inout,
                                                     std::uint64_t address,
                                                     std::uint32_t permission,
                                                     std::uint32_t* out_entry_port) {
    if (ctx.ipc == nullptr || size_inout == nullptr || out_entry_port == nullptr) {
        return kKernInvalidArgument;
    }
    std::uint64_t id = 0;
    {
        std::lock_guard<std::mutex> lock(mu_);
        id = next_mem_entry_id_++;
        MemEntryObject obj;
        obj.id = id;
        obj.address = static_cast<std::uintptr_t>(address);
        obj.size = static_cast<std::size_t>(*size_inout);
        obj.max_prot = permission & kVmProtAll;
        mem_entries_.emplace(id, obj);
    }
    return ctx.ipc->allocate_kobject_port(
        task_id, KernelObjKind::MemEntry, id, out_entry_port);
}

std::int32_t MigSubsystem::dispatch(KernelContext& ctx,
                                    std::uint32_t task_id,
                                    std::uint32_t target_port,
                                    const darwin::MachMsgHeader* req,
                                    darwin::MachMsgHeader* reply,
                                    std::size_t reply_cap) {
    if (req == nullptr || ctx.ipc == nullptr) {
        return kKernInvalidArgument;
    }
    KernelObjKind kind = KernelObjKind::None;
    std::uint64_t handle = 0;
    if (!ctx.ipc->query_kobject(task_id, target_port, &kind, &handle)) {
        write_mig_reply_kr(reply, reply_cap, req->msgh_id, kKernInvalidRight);
        return kKernInvalidRight;
    }

    switch (kind) {
        case KernelObjKind::Host:
        case KernelObjKind::HostPriv:
            if (req->msgh_id == kMigHostPageSize) {
                std::size_t ps = kHostPageSize;
                write_mig_reply_kr(reply, reply_cap, req->msgh_id, kKernSuccess);
                if (reply != nullptr && reply_cap >= sizeof(darwin::MachMsgHeader) + 8u) {
                    auto* p = reinterpret_cast<std::uint8_t*>(reply) + sizeof(darwin::MachMsgHeader) + 4u;
                    std::uint32_t ps32 = static_cast<std::uint32_t>(ps);
                    std::memcpy(p, &ps32, sizeof(ps32));
                    reply->msgh_size = static_cast<std::uint32_t>(sizeof(darwin::MachMsgHeader) + 8u);
                }
                return kKernSuccess;
            }
            if (req->msgh_id == kMigHostReboot) {
                const auto kr = host_reboot(ctx, 0);
                write_mig_reply_kr(reply, reply_cap, req->msgh_id, kr);
                return kr;
            }
            if (req->msgh_id == kMigHostInfo) {
                HostBasicInfo info{};
                const auto kr = host_info(1, &info);
                write_mig_reply_kr(reply, reply_cap, req->msgh_id, kr);
                return kr;
            }
            if (req->msgh_id == kMigHostKernelVersion) {
                char ver[128]{};
                const auto kr = host_kernel_version(ver, sizeof(ver));
                write_mig_reply_kr(reply, reply_cap, req->msgh_id, kr);
                return kr;
            }
            if (req->msgh_id == kMigHostGetClockService) {
                std::uint32_t port = kMachPortNull;
                const auto kr = host_get_clock_service(ctx, task_id, 1, &port);
                write_mig_reply_kr(reply, reply_cap, req->msgh_id, kr);
                return kr;
            }
            if (req->msgh_id == kMigHostGetIoMain) {
                std::uint32_t port = kMachPortNull;
                const auto kr = host_get_io_main(ctx, task_id, &port);
                write_mig_reply_kr(reply, reply_cap, req->msgh_id, kr);
                return kr;
            }
            break;

        case KernelObjKind::Clock:
            if (req->msgh_id == kMigClockGetTime) {
                darwin::DarwinTimespec ts{};
                const auto kr = clock_get_time(static_cast<std::int32_t>(handle), &ts);
                write_mig_reply_kr(reply, reply_cap, req->msgh_id, kr);
                return kr;
            }
            break;

        case KernelObjKind::Task:
            if (req->msgh_id == kMigTaskInfo) {
                TaskBasicInfo info{};
                const auto kr = task_info(ctx, 1, &info);
                write_mig_reply_kr(reply, reply_cap, req->msgh_id, kr);
                return kr;
            }
            break;

        case KernelObjKind::Semaphore:
            if (req->msgh_id == kMigSemaphoreDestroy) {
                const auto kr = default_semaphore_registry().destroy(handle);
                write_mig_reply_kr(reply, reply_cap, req->msgh_id, kr);
                return kr;
            }
            break;

        case KernelObjKind::Thread:
        case KernelObjKind::MemEntry:
        case KernelObjKind::IoMain:
        case KernelObjKind::IoObject:
        case KernelObjKind::IoConnect:
        case KernelObjKind::IoSurface:
        case KernelObjKind::Fileport:
        case KernelObjKind::None:
            break;
    }

    write_mig_reply_kr(reply, reply_cap, req->msgh_id, kKernNotSupported);
    return kKernNotSupported;
}

} // namespace winxnu::kernel
