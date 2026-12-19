// SPDX-License-Identifier: GPL-3.0-or-later
#include <cstddef>
#include <cstring>

#include "kernel/darwin.h"
#include "test_harness.h"

namespace d = winxnu::darwin;

WINXNU_TEST(darwin_bsd_syscall_lookups) {
  REQUIRE(d::bsd_syscall_name(3) != nullptr);
  CHECK_EQ(std::strcmp(d::bsd_syscall_name(3), "read"), 0);
  CHECK_EQ(d::bsd_syscall_nargs(3), static_cast<uint8_t>(3));

  REQUIRE(d::bsd_syscall_name(4) != nullptr);
  CHECK_EQ(std::strcmp(d::bsd_syscall_name(4), "write"), 0);
  CHECK_EQ(d::bsd_syscall_nargs(4), static_cast<uint8_t>(3));

  REQUIRE(d::bsd_syscall_name(374) != nullptr);
  CHECK_EQ(std::strcmp(d::bsd_syscall_name(374), "kevent_qos"), 0);
  CHECK_EQ(d::bsd_syscall_nargs(374), static_cast<uint8_t>(8));

  CHECK(d::bsd_syscall_name(-1) == nullptr);
  CHECK_EQ(d::bsd_syscall_nargs(-1), static_cast<uint8_t>(0));
  CHECK(d::bsd_syscall_name(99999) == nullptr);
  CHECK_EQ(d::bsd_syscall_nargs(99999), static_cast<uint8_t>(0));
}

WINXNU_TEST(darwin_mach_trap_lookups) {
  const char* name_pos = d::mach_trap_name(47);
  const char* name_neg = d::mach_trap_name(-47);
  REQUIRE(name_pos != nullptr);
  REQUIRE(name_neg != nullptr);
  CHECK_EQ(std::strcmp(name_pos, "mach_msg2_trap"), 0);
  CHECK_EQ(std::strcmp(name_neg, "mach_msg2_trap"), 0);
  CHECK(d::mach_trap_name(99999) == nullptr);
}

WINXNU_TEST(darwin_mig_routine_lookups) {
  REQUIRE(d::mig_routine_name(200) != nullptr);
  CHECK_EQ(std::strcmp(d::mig_routine_name(200), "host_info"), 0);

  REQUIRE(d::mig_routine_name(4811) != nullptr);
  CHECK_EQ(std::strcmp(d::mig_routine_name(4811), "mach_vm_map"), 0);

  CHECK(d::mig_routine_name(0xFFFFFFFFu) == nullptr);
}

WINXNU_TEST(darwin_errno_conversions) {
  CHECK_EQ(d::errno_from_win32(0), 0);
  CHECK_EQ(d::errno_from_win32(2), d::ENOENT_);
  CHECK_EQ(d::errno_from_win32(5), d::EACCES_);
  CHECK_EQ(d::errno_from_win32(6), d::EBADF_);
  CHECK_EQ(d::errno_from_win32(87), d::EINVAL_);
  CHECK_EQ(d::errno_from_win32(183), d::EEXIST_);
  CHECK_EQ(d::errno_from_win32(112), d::ENOSPC_);
  CHECK_EQ(d::errno_from_win32(1460), d::ETIMEDOUT_);

  CHECK_EQ(d::errno_from_wsa(0), 0);
  CHECK_EQ(d::errno_from_wsa(10035), d::EWOULDBLOCK_);
  CHECK_EQ(d::errno_from_wsa(10048), d::EADDRINUSE_);
  CHECK_EQ(d::errno_from_wsa(10054), d::ECONNRESET_);
  CHECK_EQ(d::errno_from_wsa(10060), d::ETIMEDOUT_);
  CHECK_EQ(d::errno_from_wsa(10061), d::ECONNREFUSED_);

  CHECK_EQ(d::errno_from_ntstatus(0), 0);
  CHECK_EQ(d::errno_from_ntstatus(static_cast<int32_t>(0xC0000005u)), d::EFAULT_);
  CHECK_EQ(d::errno_from_ntstatus(static_cast<int32_t>(0xC0000022u)), d::EACCES_);
  CHECK_EQ(d::errno_from_ntstatus(static_cast<int32_t>(0xC0000034u)), d::ENOENT_);
  CHECK_EQ(d::errno_from_ntstatus(static_cast<int32_t>(0xC000000Du)), d::EINVAL_);
}

WINXNU_TEST(darwin_arm64_struct_layouts) {
  CHECK_EQ(sizeof(d::DarwinTimespec), static_cast<size_t>(16));
  CHECK_EQ(sizeof(d::DarwinTimeval), static_cast<size_t>(16));
  CHECK_EQ(sizeof(d::DarwinStat64), static_cast<size_t>(144));
  CHECK_EQ(offsetof(d::DarwinStat64, st_ino), static_cast<size_t>(8));
  CHECK_EQ(offsetof(d::DarwinStat64, st_atimespec), static_cast<size_t>(32));
  CHECK_EQ(offsetof(d::DarwinStat64, st_size), static_cast<size_t>(96));
  CHECK_EQ(sizeof(d::DarwinStatfs64), static_cast<size_t>(2168));
  CHECK_EQ(offsetof(d::DarwinStatfs64, f_fstypename), static_cast<size_t>(72));
  CHECK_EQ(offsetof(d::DarwinStatfs64, f_mntonname), static_cast<size_t>(88));
  CHECK_EQ(offsetof(d::DarwinStatfs64, f_mntfromname), static_cast<size_t>(1112));
  CHECK_EQ(sizeof(d::DarwinDirent), static_cast<size_t>(1048));
  CHECK_EQ(offsetof(d::DarwinDirent, d_name), static_cast<size_t>(21));
  CHECK_EQ(sizeof(d::DarwinRlimit), static_cast<size_t>(16));
  CHECK_EQ(sizeof(d::DarwinKevent64), static_cast<size_t>(48));
  CHECK_EQ(sizeof(d::DarwinKeventQos), static_cast<size_t>(64));
  CHECK_EQ(sizeof(d::MachMsgHeader), static_cast<size_t>(24));
  CHECK_EQ(sizeof(d::MachMsgBody), static_cast<size_t>(4));
  CHECK_EQ(sizeof(d::MachMsgPortDescriptor), static_cast<size_t>(12));
  CHECK_EQ(sizeof(d::MachMsgOolDescriptor), static_cast<size_t>(16));
}
