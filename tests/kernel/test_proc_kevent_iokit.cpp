// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_harness.h"

#include "jit/cpu_state.h"
#include "jit/tier1_jit.h"
#include "kernel/iokit.h"
#include "kernel/iosurface.h"
#include "kernel/kevent.h"
#include "kernel/kernel_ctx.h"
#include "kernel/proc.h"
#include "kernel/signals.h"
#include "kernel/threads.h"
#include "pal/io_win.h"

#include <atomic>
#include <cstdint>
#include <cstring>
#include <thread>
#include <vector>

using namespace winxnu;
using namespace winxnu::kernel;

WINXNU_TEST(kevent_user_and_qos) {
    pal::EventLoop loop;
    REQUIRE(loop.init().ok());

    KernelContext ctx;
    ctx.event_loop = &loop;
    KeventSubsystem kev(&ctx);

    const auto kq_res = kev.kqueue();
    REQUIRE_EQ(kq_res.err, 0);
    const int kq = static_cast<int>(kq_res.v0);

    darwin::DarwinKevent64 chg{};
    chg.ident = 42;
    chg.filter = kEvfiltUser;
    chg.flags = kEvAdd | kEvClear;
    chg.fflags = kNoteTrigger;
    chg.udata = 0xCAFEBABEULL;

    darwin::DarwinKevent64 out{};
    darwin::DarwinTimespec ts{0, 0};
    const auto res = kev.kevent64(kq, &chg, 1, &out, 1, 0, &ts);
    REQUIRE_EQ(res.err, 0);
    REQUIRE_EQ(res.v0, 1ULL);
    CHECK_EQ(out.ident, 42ULL);
    CHECK_EQ(out.filter, kEvfiltUser);
    CHECK_EQ(out.udata, 0xCAFEBABEULL);

    darwin::DarwinKeventQos qchg{};
    qchg.ident = 99;
    qchg.filter = kEvfiltUser;
    qchg.flags = kEvAdd;
    qchg.qos = 0x0015;
    qchg.fflags = kNoteTrigger;
    qchg.udata = 0x12345678ULL;

    darwin::DarwinKeventQos qout{};
    const auto qres = kev.kevent_qos(kq, &qchg, 1, &qout, 1, nullptr, nullptr, 0, &ts);
    REQUIRE_EQ(qres.err, 0);
    REQUIRE_EQ(qres.v0, 1ULL);
    CHECK_EQ(qout.ident, 99ULL);
    CHECK_EQ(qout.qos, 0x0015u);

    CHECK_EQ(kev.close_kqueue(kq).err, 0);
    loop.shutdown();
}

WINXNU_TEST(kevent_timer_fires) {
    pal::EventLoop loop;
    REQUIRE(loop.init().ok());

    KernelContext ctx;
    ctx.event_loop = &loop;
    KeventSubsystem kev(&ctx);

    const int kq = static_cast<int>(kev.kqueue().v0);

    darwin::DarwinKevent64 chg{};
    chg.ident = 7;
    chg.filter = kEvfiltTimer;
    chg.flags = kEvAdd | kEvOneshot;
    chg.fflags = 0; // ms
    chg.data = 15;  // 15 ms
    chg.udata = 0x55AAULL;

    darwin::DarwinKevent64 out{};
    darwin::DarwinTimespec ts{2, 0};
    const auto res = kev.kevent64(kq, &chg, 1, &out, 1, 0, &ts);
    REQUIRE_EQ(res.err, 0);
    REQUIRE_EQ(res.v0, 1ULL);
    CHECK_EQ(out.ident, 7ULL);
    CHECK_EQ(out.filter, kEvfiltTimer);

    CHECK_EQ(kev.close_kqueue(kq).err, 0);
    loop.shutdown();
}

WINXNU_TEST(ulock_wait_and_wake) {
    KernelContext ctx;
    ThreadSubsystem threads(&ctx);

    std::atomic<std::uint32_t> word{1};
    std::atomic<bool> woken{false};

    std::thread waiter([&]() {
        const auto r = threads.ulock_wait(
            kUlockCompareAndWait,
            reinterpret_cast<std::uint64_t>(&word),
            1,
            2000000u);
        CHECK_EQ(r.err, 0);
        woken.store(true, std::memory_order_release);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(15));
    word.store(2, std::memory_order_release);
    const auto wr = threads.ulock_wake(
        kUlockCompareAndWait | kUlockWakeAll,
        reinterpret_cast<std::uint64_t>(&word),
        0);
    CHECK_EQ(wr.err, 0);

    waiter.join();
    CHECK(woken.load(std::memory_order_acquire));
}

WINXNU_TEST(bsdthread_create_runs_tier1_jit) {
    // Simple ARM64 program:
    //   mov x0, #0x42   (0xD2800840)
    //   hlt #0          (0xD4400000)
    std::uint32_t code[2] = {
        0xD2800840u,
        0xD4400000u,
    };

    jit::InterpMemory mem{};
    mem.ctx = code;
    mem.read_fn = [](std::uint64_t addr, void* dst, std::size_t size, void* c) -> bool {
        if (addr < 0x1000 || addr + size > 0x1000 + sizeof(code)) {
            return false;
        }
        std::memcpy(dst, static_cast<const std::uint8_t*>(c) + (addr - 0x1000), size);
        return true;
    };
    mem.write_fn = [](std::uint64_t, const void*, std::size_t, void*) -> bool {
        return false;
    };

    jit::Tier1Jit jit_engine(mem);
    KernelContext ctx;
    ctx.jit = &jit_engine;

    ThreadSubsystem threads(&ctx);
    std::atomic<bool> hook_called{false};
    std::atomic<std::uint64_t> observed_x0{0};
    std::atomic<std::uint64_t> observed_tpidrro{0};

    threads.set_exit_hook([&](std::uint64_t, jit::Arm64CpuState& st) {
        observed_x0.store(st.x[0], std::memory_order_release);
        observed_tpidrro.store(st.tpidrro_el0, std::memory_order_release);
        hook_called.store(true, std::memory_order_release);
    });

    const auto cr = threads.bsdthread_create(0x1000, 0x1111, 0x2000, 0x9999, 0);
    REQUIRE_EQ(cr.err, 0);
    const std::uint64_t tid = cr.v1;
    REQUIRE(threads.join_thread(tid, 5000));
    CHECK(hook_called.load(std::memory_order_acquire));
    CHECK_EQ(observed_x0.load(std::memory_order_acquire), 0x42ULL);
    CHECK_EQ(observed_tpidrro.load(std::memory_order_acquire), 0x9999ULL);
}

WINXNU_TEST(iosurface_lifecycle_and_pixels) {
    KernelContext ctx;
    IoSurfaceSubsystem surf(&ctx);

    IoSurfaceCreateDesc desc{};
    desc.width = 64;
    desc.height = 64;
    desc.bytes_per_element = 4;

    std::uint32_t id = 0;
    REQUIRE_EQ(surf.create(desc, &id).err, 0);
    REQUIRE(id != 0);

    void* base = nullptr;
    std::uint32_t seed1 = 0;
    REQUIRE_EQ(surf.lock(id, 0, &base, &seed1).err, 0);
    REQUIRE(base != nullptr);
    static_cast<std::uint32_t*>(base)[0] = 0xDEADBEEFu;

    std::uint32_t seed2 = 0;
    REQUIRE_EQ(surf.unlock(id, 0, &seed2).err, 0);
    CHECK(seed2 > seed1);

    REQUIRE_EQ(surf.set_dxgi_shared_handle(id, 0xABCDEF01ULL).err, 0);
    std::uint64_t dxgi = 0;
    REQUIRE_EQ(surf.get_dxgi_shared_handle(id, &dxgi).err, 0);
    CHECK_EQ(dxgi, 0xABCDEF01ULL);

    REQUIRE_EQ(surf.retain(id).v0, 2ULL);
    REQUIRE_EQ(surf.release(id).v0, 1ULL);
    REQUIRE_EQ(surf.release(id).v0, 0ULL);
    CHECK(surf.get_state(id) == nullptr);
}

WINXNU_TEST(iokit_mac18_5_registry) {
    KernelContext ctx;
    IoKitSubsystem iokit(&ctx);

    const std::uint32_t expert = iokit.find_matching("IOPlatformExpertDevice");
    REQUIRE(expert != 0);
    CHECK_EQ(iokit.get_string_property(expert, "model").value_or(""), std::string("Mac18,5"));
    CHECK_EQ(iokit.get_string_property(expert, "model-number").value_or(""), std::string("A3534"));
    CHECK_EQ(iokit.get_string_property(expert, "chip-name").value_or(""), std::string("Apple M6"));

    CHECK(iokit.find_matching("AppleAPFSContainer") != 0);
    CHECK(iokit.find_matching("IOMedia") != 0);
    CHECK(iokit.find_matching("IOHDIXController") != 0);
    CHECK(iokit.find_matching("RgfxAccelerator") != 0);
    CHECK(iokit.find_matching("IOSurfaceRoot") != 0);

    std::uint32_t conn = 0;
    REQUIRE_EQ(iokit.open_service(expert, 0, &conn).err, 0);
    CHECK_EQ(iokit.close_connection(conn).err, 0);
}
