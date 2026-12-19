// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_harness.h"

#include "jit/cpu_state.h"
#include "kernel/fileport.h"
#include "kernel/ipc.h"
#include "kernel/mach.h"
#include "kernel/mig.h"
#include "kernel/sem.h"
#include "kernel/trap.h"
#include "pal/vm_win.h"

#include <cstdlib>
#include <cstring>
#include <thread>
#include <vector>

using namespace winxnu;
using namespace winxnu::kernel;

WINXNU_TEST(ipc_portsets) {
    IpcSubsystem ipc;
    ipc.create_task_space(1);

    std::uint32_t pset = kMachPortNull;
    std::uint32_t p1 = kMachPortNull;
    std::uint32_t p2 = kMachPortNull;
    REQUIRE_EQ(ipc.port_allocate(1, kMachPortRightPortSet, &pset), kKernSuccess);
    REQUIRE_EQ(ipc.port_allocate(1, kMachPortRightReceive, &p1), kKernSuccess);
    REQUIRE_EQ(ipc.port_allocate(1, kMachPortRightReceive, &p2), kKernSuccess);
    REQUIRE_EQ(ipc.port_insert_right(1, p1, p1, kMachMsgTypeMakeSend), kKernSuccess);
    REQUIRE_EQ(ipc.port_insert_right(1, p2, p2, kMachMsgTypeMakeSend), kKernSuccess);

    REQUIRE_EQ(ipc.port_insert_member(1, p1, pset), kKernSuccess);
    REQUIRE_EQ(ipc.port_insert_member(1, p2, pset), kKernSuccess);

    darwin::MachMsgHeader msg{};
    msg.msgh_bits = msgh_bits_make(kMachMsgTypePortSend, 0);
    msg.msgh_size = sizeof(msg);
    msg.msgh_remote_port = p2;
    msg.msgh_id = 4242;
    REQUIRE_EQ(ipc.mach_msg_send(1, &msg, sizeof(msg), kMachSendMsg, 0), kMachMsgSuccess);

    darwin::MachMsgHeader rx{};
    REQUIRE_EQ(ipc.mach_msg_receive(1, &rx, sizeof(rx), pset, kMachRcvMsg | kMachRcvTimeout, 100),
               kMachMsgSuccess);
    CHECK_EQ(rx.msgh_id, 4242);
    CHECK_EQ(rx.msgh_local_port, p2);

    REQUIRE_EQ(ipc.port_extract_member(1, p2, pset), kKernSuccess);
}

WINXNU_TEST(ipc_deadname_notification) {
    IpcSubsystem ipc;
    ipc.create_task_space(1);

    std::uint32_t target = kMachPortNull;
    std::uint32_t notify = kMachPortNull;
    REQUIRE_EQ(ipc.port_allocate(1, kMachPortRightReceive, &target), kKernSuccess);
    REQUIRE_EQ(ipc.port_allocate(1, kMachPortRightReceive, &notify), kKernSuccess);
    REQUIRE_EQ(ipc.port_insert_right(1, target, target, kMachMsgTypeMakeSend), kKernSuccess);
    REQUIRE_EQ(ipc.port_insert_right(1, notify, notify, kMachMsgTypeMakeSendOnce), kKernSuccess);

    std::uint32_t prev = 999;
    REQUIRE_EQ(ipc.port_request_notification(1, target, kMachNotifyDeadName, 0, notify, &prev),
               kKernSuccess);
    CHECK_EQ(prev, kMachPortNull);

    REQUIRE_EQ(ipc.port_destroy(1, target), kKernSuccess);

    std::uint8_t buf[64]{};
    auto* hdr = reinterpret_cast<darwin::MachMsgHeader*>(buf);
    REQUIRE_EQ(ipc.mach_msg_receive(1, hdr, sizeof(buf), notify, kMachRcvMsg | kMachRcvTimeout, 100),
               kMachMsgSuccess);
    CHECK_EQ(hdr->msgh_id, kMachNotifyDeadName);
}

WINXNU_TEST(ipc_portpeek) {
    IpcSubsystem ipc;
    ipc.create_task_space(1);

    std::uint32_t port = kMachPortNull;
    REQUIRE_EQ(ipc.port_allocate(1, kMachPortRightReceive, &port), kKernSuccess);
    REQUIRE_EQ(ipc.port_insert_right(1, port, port, kMachMsgTypeMakeSend), kKernSuccess);

    darwin::MachMsgHeader tx{};
    tx.msgh_bits = msgh_bits_make(kMachMsgTypePortSend, 0);
    tx.msgh_size = sizeof(tx);
    tx.msgh_remote_port = port;
    tx.msgh_id = 777;
    REQUIRE_EQ(ipc.mach_msg_send(1, &tx, sizeof(tx), kMachSendMsg, 0), kMachMsgSuccess);

    darwin::MachMsgHeader peek_hdr{};
    std::uint32_t peek_size = 0;
    REQUIRE_EQ(ipc.mach_msg_peek(1, port, &peek_hdr, &peek_size), kMachMsgSuccess);
    CHECK_EQ(peek_hdr.msgh_id, 777);
    CHECK_EQ(peek_size, static_cast<std::uint32_t>(sizeof(tx)));

    // Still queued after peek.
    darwin::MachMsgHeader rx{};
    REQUIRE_EQ(ipc.mach_msg_receive(1, &rx, sizeof(rx), port, kMachRcvMsg | kMachRcvTimeout, 100),
               kMachMsgSuccess);
    CHECK_EQ(rx.msgh_id, 777);
}

WINXNU_TEST(ipc_taskselfrefs) {
    IpcSubsystem ipc;
    const std::uint32_t self_port = ipc.create_task_space(1);
    REQUIRE(self_port != kMachPortNull);

    std::uint32_t refs = 0;
    REQUIRE_EQ(ipc.port_get_refs(1, self_port, kMachPortRightSend, &refs), kKernSuccess);
    CHECK_EQ(refs, 1u);

    REQUIRE_EQ(ipc.port_mod_refs(1, self_port, kMachPortRightSend, 2), kKernSuccess);
    REQUIRE_EQ(ipc.port_get_refs(1, self_port, kMachPortRightSend, &refs), kKernSuccess);
    CHECK_EQ(refs, 3u);

    REQUIRE_EQ(ipc.port_mod_refs(1, self_port, kMachPortRightSend, -2), kKernSuccess);
    REQUIRE_EQ(ipc.port_get_refs(1, self_port, kMachPortRightSend, &refs), kKernSuccess);
    CHECK_EQ(refs, 1u);
}

WINXNU_TEST(ipc_complex_ool_and_port_descriptors) {
    IpcSubsystem ipc;
    ipc.create_task_space(1);

    std::uint32_t dst = kMachPortNull;
    std::uint32_t carried = kMachPortNull;
    REQUIRE_EQ(ipc.port_allocate(1, kMachPortRightReceive, &dst), kKernSuccess);
    REQUIRE_EQ(ipc.port_allocate(1, kMachPortRightReceive, &carried), kKernSuccess);
    REQUIRE_EQ(ipc.port_insert_right(1, dst, dst, kMachMsgTypeMakeSend), kKernSuccess);
    REQUIRE_EQ(ipc.port_insert_right(1, carried, carried, kMachMsgTypeMakeSend), kKernSuccess);

    const char payload[] = "WinXNU-OOL-Data";
    std::vector<std::uint8_t> tx_buf(
        sizeof(darwin::MachMsgHeader) + sizeof(darwin::MachMsgBody) +
        sizeof(darwin::MachMsgPortDescriptor) + sizeof(darwin::MachMsgOolDescriptor));
    auto* tx_hdr = reinterpret_cast<darwin::MachMsgHeader*>(tx_buf.data());
    tx_hdr->msgh_bits = kMsghBitsComplex | msgh_bits_make(kMachMsgTypePortSend, 0);
    tx_hdr->msgh_size = static_cast<std::uint32_t>(tx_buf.size());
    tx_hdr->msgh_remote_port = dst;
    tx_hdr->msgh_id = 9001;

    std::size_t off = sizeof(darwin::MachMsgHeader);
    darwin::MachMsgBody body{2};
    std::memcpy(tx_buf.data() + off, &body, sizeof(body));
    off += sizeof(body);

    darwin::MachMsgPortDescriptor pd{};
    pd.name = carried;
    pd.disposition = kMachMsgTypeCopySend;
    pd.type = kMachMsgPortDescriptor;
    std::memcpy(tx_buf.data() + off, &pd, sizeof(pd));
    off += sizeof(pd);

    darwin::MachMsgOolDescriptor ool{};
    ool.address = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(payload));
    ool.size = static_cast<std::uint32_t>(sizeof(payload));
    ool.type = kMachMsgOolDescriptor;
    std::memcpy(tx_buf.data() + off, &ool, sizeof(ool));

    REQUIRE_EQ(ipc.mach_msg_send(1, tx_hdr, static_cast<std::uint32_t>(tx_buf.size()), kMachSendMsg, 0),
               kMachMsgSuccess);

    std::vector<std::uint8_t> rx_buf(tx_buf.size());
    auto* rx_hdr = reinterpret_cast<darwin::MachMsgHeader*>(rx_buf.data());
    REQUIRE_EQ(ipc.mach_msg_receive(1, rx_hdr, static_cast<std::uint32_t>(rx_buf.size()), dst,
                                    kMachRcvMsg | kMachRcvTimeout, 100),
               kMachMsgSuccess);
    CHECK((rx_hdr->msgh_bits & kMsghBitsComplex) != 0u);

    std::size_t roff = sizeof(darwin::MachMsgHeader) + sizeof(darwin::MachMsgBody);
    darwin::MachMsgPortDescriptor rx_pd{};
    std::memcpy(&rx_pd, rx_buf.data() + roff, sizeof(rx_pd));
    CHECK(rx_pd.name != kMachPortNull);
    roff += sizeof(rx_pd);

    darwin::MachMsgOolDescriptor rx_ool{};
    std::memcpy(&rx_ool, rx_buf.data() + roff, sizeof(rx_ool));
    CHECK_EQ(rx_ool.size, static_cast<std::uint32_t>(sizeof(payload)));
    REQUIRE(rx_ool.address != 0);
    auto* rx_bytes = reinterpret_cast<char*>(static_cast<std::uintptr_t>(rx_ool.address));
    CHECK_EQ(std::strcmp(rx_bytes, payload), 0);
    std::free(rx_bytes);
}

WINXNU_TEST(ipc_bootstrap_registry) {
    IpcSubsystem ipc;
    ipc.create_task_space(1);

    std::uint32_t svc_port = kMachPortNull;
    REQUIRE_EQ(ipc.port_allocate(1, kMachPortRightReceive, &svc_port), kKernSuccess);
    REQUIRE_EQ(ipc.bootstrap_register(1, "com.apple.test.svc", svc_port), kKernSuccess);

    std::uint32_t looked_up = kMachPortNull;
    REQUIRE_EQ(ipc.bootstrap_look_up(1, "com.apple.test.svc", &looked_up), kKernSuccess);
    CHECK(looked_up != kMachPortNull);
    REQUIRE_EQ(ipc.bootstrap_unregister("com.apple.test.svc"), kKernSuccess);
}

WINXNU_TEST(mach_semaphore_basic) {
    SemaphoreRegistry reg;
    const std::uint64_t sid = reg.create(0);
    REQUIRE(sid != 0);

    // Timed wait with count == 0 should time out.
    CHECK_EQ(reg.timedwait(sid, 0, 10'000'000u), kKernOperationTimedOut);

    std::thread signaller([&]() {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
        (void)reg.signal(sid);
    });
    CHECK_EQ(reg.wait(sid), kKernSuccess);
    signaller.join();

    CHECK_EQ(reg.destroy(sid), kKernSuccess);
}

WINXNU_TEST(mig_host_and_vm_and_memory_entry_prot) {
    IpcSubsystem ipc;
    ipc.create_task_space(1);
    pal::VmSpace vm;
    REQUIRE(vm.reserve_guest_space(pal::kGuestVaBase, 64ULL * 1024ULL * 1024ULL).ok());
    MigSubsystem mig;

    KernelContext ctx;
    ctx.ipc = &ipc;
    ctx.vm = &vm;
    ctx.mig = &mig;
    ctx.guest_pid = 1;

    std::size_t page_size = 0;
    REQUIRE_EQ(mig.host_page_size(&page_size), kKernSuccess);
    CHECK_EQ(page_size, static_cast<std::size_t>(16384));

    HostBasicInfo hinfo{};
    REQUIRE_EQ(mig.host_info(1, &hinfo), kKernSuccess);
    CHECK(hinfo.physical_cpu >= 1);

    std::uint64_t addr = 0;
    REQUIRE_EQ(mig.mach_vm_allocate(ctx, &addr, 16384, kVmFlagsAnywhere), kKernSuccess);
    REQUIRE(addr != 0);
    REQUIRE_EQ(mig.mach_vm_protect(ctx, addr, 16384, false, kVmProtRead | kVmProtWrite), kKernSuccess);

    std::uint64_t entry_size = 16384;
    std::uint32_t entry_port = kMachPortNull;
    REQUIRE_EQ(mig.mach_make_memory_entry_64(ctx, 1, &entry_size, addr, kVmProtRead, &entry_port),
               kKernSuccess);

    std::uint64_t mapped = 0;
    CHECK_EQ(mig.mach_vm_map(ctx, &mapped, 16384, 0, kVmFlagsAnywhere, entry_port, 0, false,
                             kVmProtRead | kVmProtWrite, kVmProtAll),
             kKernProtectionFailure);
    CHECK_EQ(mig.mach_vm_map(ctx, &mapped, 16384, 0, kVmFlagsAnywhere, entry_port, 0, false,
                             kVmProtRead, kVmProtRead),
             kKernSuccess);

    REQUIRE_EQ(mig.mach_vm_deallocate(ctx, addr, 16384), kKernSuccess);
    vm.release_all();
}

WINXNU_TEST(mig_host_reboot_callback) {
    bool fired = false;
    RebootAction seen = RebootAction::None;
    KernelContext ctx;
    ctx.on_reboot = [&](RebootAction action, std::string_view) {
        fired = true;
        seen = action;
    };
    MigSubsystem mig;
    CHECK_EQ(mig.host_reboot(ctx, 0), kKernSuccess);
    CHECK(fired);
    CHECK_EQ(seen, RebootAction::Reboot);
}

WINXNU_TEST(trap_svc_dispatch) {
    IpcSubsystem ipc;
    ipc.create_task_space(1);
    KernelContext ctx;
    ctx.ipc = &ipc;
    ctx.guest_pid = 1;

    jit::Arm64CpuState state{};
    // Fast time trap -3
    state.x[16] = static_cast<std::uint64_t>(static_cast<std::int64_t>(-3));
    dispatch_svc(ctx, state);
    CHECK(state.x[0] != 0);
    CHECK_EQ(state.nzcv & (1u << 29), 0u);

    // Platform call set_cthread / get_cthread
    state.x[16] = 0x80000000u;
    state.x[3] = 2u;
    state.x[0] = 0x12345678ULL;
    dispatch_svc(ctx, state);
    state.x[3] = 3u;
    state.x[0] = 0;
    dispatch_svc(ctx, state);
    CHECK_EQ(state.x[0], 0x12345678ULL);

    // Mach trap task_self_trap (-28)
    state.x[16] = static_cast<std::uint64_t>(static_cast<std::int64_t>(kMachTrapTaskSelfTrap));
    dispatch_svc(ctx, state);
    CHECK_EQ(state.x[0], static_cast<std::uint64_t>(ipc.task_self_port(1)));

    // Unimplemented BSD syscall -> carry flag C=1, X0=ENOSYS
    state.x[16] = 9999u;
    dispatch_svc(ctx, state);
    CHECK((state.nzcv & (1u << 29)) != 0u);
    CHECK_EQ(state.x[0], static_cast<std::uint64_t>(darwin::ENOSYS_));
}
