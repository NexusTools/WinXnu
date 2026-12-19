// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "kernel/darwin.h"
#include "kernel/ipc.h"
#include "kernel/kernel_ctx.h"

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace winxnu::kernel {

// ============================================================================
// Mach VM constants
// ============================================================================
inline constexpr std::uint32_t kVmProtNone = 0x0u;
inline constexpr std::uint32_t kVmProtRead = 0x1u;
inline constexpr std::uint32_t kVmProtWrite = 0x2u;
inline constexpr std::uint32_t kVmProtExecute = 0x4u;
inline constexpr std::uint32_t kVmProtAll = 0x7u;
inline constexpr std::uint32_t kVmFlagsAnywhere = 0x0001u;
inline constexpr std::size_t kHostPageSize = 16384u; // Apple Silicon 16 KiB

// ============================================================================
// MIG routine IDs (XNU osfmk/mach/*.defs)
// ============================================================================
inline constexpr std::int32_t kMigHostInfo = 200;
inline constexpr std::int32_t kMigHostKernelVersion = 201;
inline constexpr std::int32_t kMigHostPageSize = 202;
inline constexpr std::int32_t kMigHostGetClockService = 206;
inline constexpr std::int32_t kMigHostGetIoMain = 222;
inline constexpr std::int32_t kMigHostReboot = 413;

inline constexpr std::int32_t kMigClockGetTime = 1000;

inline constexpr std::int32_t kMigMachPortAllocate = 3204;
inline constexpr std::int32_t kMigMachPortDestroy = 3205;
inline constexpr std::int32_t kMigMachPortDeallocate = 3206;
inline constexpr std::int32_t kMigMachPortGetRefs = 3207;
inline constexpr std::int32_t kMigMachPortModRefs = 3208;
inline constexpr std::int32_t kMigMachPortType = 3211;
inline constexpr std::int32_t kMigMachPortRequestNotification = 3213;
inline constexpr std::int32_t kMigMachPortInsertRight = 3214;
inline constexpr std::int32_t kMigMachPortInsertMember = 3224;
inline constexpr std::int32_t kMigMachPortExtractMember = 3225;

inline constexpr std::int32_t kMigTaskInfo = 3405;
inline constexpr std::int32_t kMigTaskGetSpecialPort = 3409;
inline constexpr std::int32_t kMigTaskSetSpecialPort = 3410;
inline constexpr std::int32_t kMigSemaphoreCreate = 3418;
inline constexpr std::int32_t kMigSemaphoreDestroy = 3419;

inline constexpr std::int32_t kMigMachVmAllocate = 4800;
inline constexpr std::int32_t kMigMachVmDeallocate = 4801;
inline constexpr std::int32_t kMigMachVmProtect = 4802;
inline constexpr std::int32_t kMigMachVmReadOverwrite = 4805;
inline constexpr std::int32_t kMigMachVmMap = 4811;
inline constexpr std::int32_t kMigMachVmRemap = 4812;
inline constexpr std::int32_t kMigMachVmRegionRecurse = 4813;
inline constexpr std::int32_t kMigMachMakeMemoryEntry64 = 4814;

struct MemEntryObject {
    std::uint64_t id = 0;
    std::uintptr_t address = 0;
    std::size_t size = 0;
    std::uint32_t max_prot = kVmProtAll;
};

struct HostBasicInfo {
    std::int32_t max_cpus = 8;
    std::int32_t avail_cpus = 8;
    std::uint32_t memory_size = 0x80000000u; // 2 GiB capped 32-bit field
    std::int32_t cpu_type = 0x0100000C;      // CPU_TYPE_ARM64
    std::int32_t cpu_subtype = 2;            // CPU_SUBTYPE_ARM64E
    std::int32_t max_mem = 0x7FFFFFFF;
    std::uint64_t max_mem_u64 = 16ULL * 1024ULL * 1024ULL * 1024ULL;
    std::int32_t physical_cpu = 8;
    std::int32_t physical_cpu_max = 8;
    std::int32_t logical_cpu = 8;
    std::int32_t logical_cpu_max = 8;
    std::int32_t cpu_threadtype = 0;
};

struct TaskBasicInfo {
    std::int32_t suspend_count = 0;
    std::uint64_t virtual_size = 0;
    std::uint64_t resident_size = 0;
    std::uint64_t user_time_sec = 0;
    std::uint64_t system_time_sec = 0;
    std::int32_t policy = 1;
};

struct MachVmRegionInfo {
    std::uint64_t address = 0;
    std::uint64_t size = 0;
    std::uint32_t protection = 0;
    std::uint32_t max_protection = kVmProtAll;
    std::uint32_t inheritance = 1; // VM_INHERIT_COPY
};

class MigSubsystem {
public:
    MigSubsystem() = default;
    ~MigSubsystem() = default;

    // Generic MIG message dispatch over a kernel-object port.
    std::int32_t dispatch(KernelContext& ctx,
                          std::uint32_t task_id,
                          std::uint32_t target_port,
                          const darwin::MachMsgHeader* req,
                          darwin::MachMsgHeader* reply,
                          std::size_t reply_cap);

    // Host routines
    std::int32_t host_info(std::int32_t flavor, HostBasicInfo* out_info);
    std::int32_t host_page_size(std::size_t* out_page_size);
    std::int32_t host_kernel_version(char* out_buf, std::size_t buf_len);
    std::int32_t host_get_clock_service(KernelContext& ctx,
                                        std::uint32_t task_id,
                                        std::int32_t clock_id,
                                        std::uint32_t* out_clock_port);
    std::int32_t host_get_io_main(KernelContext& ctx,
                                  std::uint32_t task_id,
                                  std::uint32_t* out_io_main_port);
    std::int32_t host_reboot(KernelContext& ctx, std::uint32_t options);

    // Task routines
    std::int32_t task_info(KernelContext& ctx, std::int32_t flavor, TaskBasicInfo* out_info);
    std::int32_t task_get_special_port(KernelContext& ctx,
                                       std::uint32_t task_id,
                                       std::int32_t which,
                                       std::uint32_t* out_port);
    std::int32_t task_set_special_port(KernelContext& ctx,
                                       std::uint32_t task_id,
                                       std::int32_t which,
                                       std::uint32_t port);

    // Clock routines
    std::int32_t clock_get_time(std::int32_t clock_id, darwin::DarwinTimespec* out_ts);

    // Semaphore routines
    std::int32_t semaphore_create(KernelContext& ctx,
                                  std::uint32_t task_id,
                                  std::int32_t policy,
                                  std::int32_t value,
                                  std::uint32_t* out_sem_port);
    std::int32_t semaphore_destroy(KernelContext& ctx,
                                   std::uint32_t task_id,
                                   std::uint32_t sem_port);

    // Mach VM routines
    std::int32_t mach_vm_allocate(KernelContext& ctx,
                                  std::uint64_t* address_inout,
                                  std::uint64_t size,
                                  std::uint32_t flags);
    std::int32_t mach_vm_deallocate(KernelContext& ctx,
                                    std::uint64_t address,
                                    std::uint64_t size);
    std::int32_t mach_vm_protect(KernelContext& ctx,
                                 std::uint64_t address,
                                 std::uint64_t size,
                                 bool set_maximum,
                                 std::uint32_t new_protection);
    std::int32_t mach_vm_map(KernelContext& ctx,
                             std::uint64_t* address_inout,
                             std::uint64_t size,
                             std::uint64_t mask,
                             std::uint32_t flags,
                             std::uint32_t mem_entry_port,
                             std::uint64_t offset,
                             bool copy,
                             std::uint32_t cur_prot,
                             std::uint32_t max_prot);
    std::int32_t mach_vm_remap(KernelContext& ctx,
                               std::uint64_t* target_address_inout,
                               std::uint64_t size,
                               std::uint32_t flags,
                               std::uint64_t src_address,
                               bool copy,
                               std::uint32_t* cur_prot_out,
                               std::uint32_t* max_prot_out);
    std::int32_t mach_vm_read_overwrite(KernelContext& ctx,
                                        std::uint64_t src_address,
                                        std::uint64_t size,
                                        std::uint64_t dst_address,
                                        std::uint64_t* out_size);
    std::int32_t mach_vm_region_recurse(KernelContext& ctx,
                                        std::uint64_t* address_inout,
                                        MachVmRegionInfo* out_info);
    std::int32_t mach_make_memory_entry_64(KernelContext& ctx,
                                           std::uint32_t task_id,
                                           std::uint64_t* size_inout,
                                           std::uint64_t address,
                                           std::uint32_t permission,
                                           std::uint32_t* out_entry_port);

private:
    bool lookup_mem_entry(KernelContext& ctx,
                          std::uint32_t task_id,
                          std::uint32_t port_name,
                          MemEntryObject* out_entry);

    std::mutex mu_;
    std::uint64_t next_mem_entry_id_ = 1;
    std::unordered_map<std::uint64_t, MemEntryObject> mem_entries_;
};

} // namespace winxnu::kernel
