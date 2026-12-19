// SPDX-License-Identifier: GPL-3.0-or-later
#include "test_harness.h"

#include "jit/cpu_state.h"
#include "jit/tier1_jit.h"
#include "kernel/bsd.h"
#include "kernel/codesign.h"
#include "kernel/commpage.h"
#include "kernel/identity.h"
#include "kernel/loader.h"
#include "kernel/macho.h"
#include "kernel/trap.h"
#include "pal/vm_win.h"

#include <array>
#include <cstdint>
#include <cstring>
#include <vector>

namespace {

using namespace winxnu;
using namespace winxnu::kernel;
using namespace winxnu::macho;

void write_be32(std::vector<std::uint8_t>& buf, std::size_t off, std::uint32_t v) {
    buf[off + 0] = static_cast<std::uint8_t>((v >> 24) & 0xFFu);
    buf[off + 1] = static_cast<std::uint8_t>((v >> 16) & 0xFFu);
    buf[off + 2] = static_cast<std::uint8_t>((v >> 8) & 0xFFu);
    buf[off + 3] = static_cast<std::uint8_t>(v & 0xFFu);
}

// Builds a minimal big-endian SuperBlob containing a single ad-hoc CodeDirectory.
std::vector<std::uint8_t> build_adhoc_codesig(const char* ident) {
    const std::size_t ident_len = std::strlen(ident) + 1;
    const std::uint32_t cd_header_size = 44;
    const std::uint32_t cd_len = static_cast<std::uint32_t>(cd_header_size + ident_len);
    const std::uint32_t sb_header_size = 12 + 8; // header + 1 BlobIndex
    const std::uint32_t total_len = sb_header_size + cd_len;

    std::vector<std::uint8_t> out(total_len, 0);
    // SuperBlob header
    write_be32(out, 0, CSMAGIC_EMBEDDED_SIGNATURE);
    write_be32(out, 4, total_len);
    write_be32(out, 8, 1); // count
    // BlobIndex[0]
    write_be32(out, 12, CSSLOT_CODEDIRECTORY);
    write_be32(out, 16, sb_header_size);
    // CodeDirectory
    write_be32(out, sb_header_size + 0, CSMAGIC_CODEDIRECTORY);
    write_be32(out, sb_header_size + 4, cd_len);
    write_be32(out, sb_header_size + 8, 0x20100u); // version
    write_be32(out, sb_header_size + 12, 0x00000002u); // CS_ADHOC
    write_be32(out, sb_header_size + 16, cd_len); // hashOffset
    write_be32(out, sb_header_size + 20, cd_header_size); // identOffset
    out[sb_header_size + 36] = 32; // hashSize
    out[sb_header_size + 37] = CS_HASHTYPE_SHA256;
    std::memcpy(out.data() + sb_header_size + cd_header_size, ident, ident_len);
    return out;
}

// Builds a synthetic ARM64 Mach-O 64-bit executable that reads the commpage
// at 0x0000000FFFFFC000, adds ncpu (0x22) + cacheline (0x26), and exits via SVC #0x80.
std::vector<std::uint8_t> build_synthetic_macho() {
    // ARM64 machine code:
    //   0: movz x1, #0xC000               -> 0xD2980001
    //   4: movk x1, #0xFFFF, lsl #16      -> 0xF2BFFFE1
    //   8: movk x1, #0x000F, lsl #32      -> 0xF2C001E1
    //  12: ldrb w2, [x1, #0x22]           -> 0x39408822
    //  16: ldrh w3, [x1, #0x26]           -> 0x79404C23
    //  20: add  w0, w2, w3                -> 0x0B030040
    //  24: movz x16, #1                   -> 0xD2800030
    //  28: svc  #0x80                     -> 0xD4001001
    const std::array<std::uint32_t, 8> code = {
        0xD2980001u,
        0xF2BFFFE1u,
        0xF2C001E1u,
        0x39408822u,
        0x79404C23u,
        0x0B030040u,
        0xD2800030u,
        0xD4001001u,
    };

    const auto cs_blob = build_adhoc_codesig("com.winxnu.test");
    const std::uint32_t code_offset = 0x1000u;
    const std::uint32_t cs_offset = 0x1100u;
    const std::uint32_t file_size = cs_offset + static_cast<std::uint32_t>(cs_blob.size());

    std::vector<std::uint8_t> bin(file_size, 0);

    const std::uint32_t sizeofcmds =
        static_cast<std::uint32_t>(sizeof(SegmentCommand64) + sizeof(EntryPointCommand) +
                                   sizeof(UuidCommand) + sizeof(LinkeditDataCommand));

    MachHeader64 mh{};
    mh.magic = MH_MAGIC_64;
    mh.cputype = CPU_TYPE_ARM64;
    mh.cpusubtype = CPU_SUBTYPE_ARM64_ALL;
    mh.filetype = MH_EXECUTE;
    mh.ncmds = 4;
    mh.sizeofcmds = sizeofcmds;
    std::memcpy(bin.data(), &mh, sizeof(mh));

    std::size_t off = sizeof(MachHeader64);

    SegmentCommand64 seg{};
    seg.cmd = LC_SEGMENT_64;
    seg.cmdsize = sizeof(seg);
    std::memcpy(seg.segname, "__TEXT", 6);
    seg.vmaddr = 0x0000000100000000ULL;
    seg.vmsize = pal::kGuestPageSize;
    seg.fileoff = 0;
    seg.filesize = file_size;
    seg.maxprot = 5;  // RX
    seg.initprot = 5; // RX
    std::memcpy(bin.data() + off, &seg, sizeof(seg));
    off += sizeof(seg);

    EntryPointCommand ep{};
    ep.cmd = LC_MAIN;
    ep.cmdsize = sizeof(ep);
    ep.entryoff = code_offset;
    ep.stacksize = 0x10000;
    std::memcpy(bin.data() + off, &ep, sizeof(ep));
    off += sizeof(ep);

    UuidCommand uuid{};
    uuid.cmd = LC_UUID;
    uuid.cmdsize = sizeof(uuid);
    for (std::uint8_t i = 0; i < 16; ++i) {
        uuid.uuid[i] = static_cast<std::uint8_t>(0xA0u + i);
    }
    std::memcpy(bin.data() + off, &uuid, sizeof(uuid));
    off += sizeof(uuid);

    LinkeditDataCommand ld{};
    ld.cmd = LC_CODE_SIGNATURE;
    ld.cmdsize = sizeof(ld);
    ld.dataoff = cs_offset;
    ld.datasize = static_cast<std::uint32_t>(cs_blob.size());
    std::memcpy(bin.data() + off, &ld, sizeof(ld));

    std::memcpy(bin.data() + code_offset, code.data(), sizeof(code));
    std::memcpy(bin.data() + cs_offset, cs_blob.data(), cs_blob.size());
    return bin;
}

bool direct_guest_read(std::uint64_t addr, void* out, std::size_t size, void*) {
    if (addr == 0 || out == nullptr) {
        return false;
    }
    std::memcpy(out, reinterpret_cast<const void*>(static_cast<std::uintptr_t>(addr)), size);
    return true;
}

bool direct_guest_write(std::uint64_t addr, const void* in, std::size_t size, void*) {
    if (addr == 0 || in == nullptr) {
        return false;
    }
    std::memcpy(reinterpret_cast<void*>(static_cast<std::uintptr_t>(addr)), in, size);
    return true;
}

struct SvcCapture {
    bool called = false;
    std::uint32_t imm = 0;
    std::uint64_t x0 = 0;
    std::uint64_t x2 = 0;
    std::uint64_t x3 = 0;
    std::uint64_t x16 = 0;
};

bool capture_svc(jit::Arm64CpuState& state, std::uint32_t imm, void* ctx) {
    auto* cap = static_cast<SvcCapture*>(ctx);
    cap->called = true;
    cap->imm = imm;
    cap->x0 = state.x[0];
    cap->x2 = state.x[2];
    cap->x3 = state.x[3];
    cap->x16 = state.x[16];
    state.exit_reason = static_cast<std::uint32_t>(jit::ExitReason::Halt);
    return false;
}

} // namespace

WINXNU_TEST(identity_m6_defaults_and_overrides) {
    HardwareIdentity id = default_hardware_identity();
    CHECK_EQ(id.model, std::string("Mac18,5"));
    CHECK_EQ(id.product, std::string("Mac18,5"));
    CHECK_EQ(id.model_number, std::string("A3534"));
    CHECK_EQ(id.board, std::string("J773AP"));
    CHECK_EQ(id.brand_string, std::string("Apple M6"));
    CHECK_EQ(id.machine, std::string("arm64"));
    CHECK_EQ(id.os_version, std::string("27.3"));
    CHECK_EQ(id.os_build, std::string("26C100"));
    CHECK(id.is_desktop);
    CHECK(id.ncpu >= 1u);
    CHECK(id.memsize > 0u);

    apply_identity_overrides(id, "# comment\nbrand_string = Apple M6 Max\nncpu=16\nis_desktop=false\n");
    CHECK_EQ(id.brand_string, std::string("Apple M6 Max"));
    CHECK_EQ(id.ncpu, 16u);
    CHECK(!id.is_desktop);
}

struct SharedVmFixture {
    pal::VmSpace vm;
    CommPage cp;
    HardwareIdentity id;

    SharedVmFixture() {
        id = default_hardware_identity();
        id.ncpu = 8;
        id.cacheline = 64;
        REQUIRE(vm.reserve_guest_space(0x0000000100000000ULL, 0x02000000ULL).ok());
        REQUIRE(cp.init(vm, id).ok());
    }
};

SharedVmFixture& shared_vm() {
    static SharedVmFixture fixture;
    return fixture;
}

WINXNU_TEST(commpage_populate_and_quiescent_tick) {
    auto& f = shared_vm();

    const auto* guest_rw = reinterpret_cast<const std::uint8_t*>(kCommPageRwAddr);
    std::uint16_t version = 0;
    std::uint16_t cacheline = 0;
    std::uint64_t caps = 0;
    std::uint64_t timebase = 0;
    std::memcpy(&version, guest_rw + kCommPageVersionOffset, sizeof(version));
    std::memcpy(&cacheline, guest_rw + kCommPageCachelineOffset, sizeof(cacheline));
    std::memcpy(&caps, guest_rw + kCommPageCpuCaps64Offset, sizeof(caps));
    std::memcpy(&timebase, guest_rw + kCommPageTimebaseOffset, sizeof(timebase));

    CHECK_EQ(version, kCommPageVersion);
    CHECK_EQ(guest_rw[kCommPageNcpuOffset], static_cast<std::uint8_t>(f.id.ncpu));
    CHECK_EQ(cacheline, static_cast<std::uint16_t>(f.id.cacheline));
    CHECK_EQ(caps, kCpuCapDefaultArm64);
    CHECK_EQ(timebase, kCommPageTimebase24Mhz);

    const std::uint64_t q0 = f.cp.quiescent_counter();
    const std::uint64_t q1 = f.cp.quiescent_tick();
    CHECK_EQ(q1, q0 + 1);
    std::uint64_t q_guest = 0;
    std::memcpy(&q_guest, guest_rw + kCommPageQuiescentCounterOffset, sizeof(q_guest));
    CHECK_EQ(q_guest, q1);
}

WINXNU_TEST(loader_macho_exec_via_tier1_jit) {
    auto& f = shared_vm();
    pal::VmSpace& vm = f.vm;

    const auto bin = build_synthetic_macho();
    LoaderSubsystem loader;
    auto img_res = loader.load_macho(vm, bin.data(), bin.size());
    REQUIRE(img_res.ok());
    LoadedImage image = std::move(img_res.value());

    CHECK(image.has_uuid);
    CHECK(image.has_code_signature);
    CHECK(image.code_directory.is_adhoc);
    CHECK_EQ(image.code_directory.identifier, std::string("com.winxnu.test"));

    jit::Arm64CpuState state{};
    const std::vector<std::string> argv = {"/bin/test", "--hello"};
    const std::vector<std::string> envp = {"PATH=/usr/bin"};
    const std::vector<std::string> apple = {"executable_path=/bin/test"};
    REQUIRE(loader.setup_initial_stack_and_state(vm, image, state, argv, envp, apple, 0x10000).ok());

    CHECK_EQ(state.sp & 0xFULL, 0ULL);
    const auto* sp_words = reinterpret_cast<const std::uint64_t*>(static_cast<std::uintptr_t>(state.sp));
    CHECK_EQ(sp_words[0], 2ULL); // argc
    CHECK_EQ(sp_words[3], 0ULL); // argv terminator
    CHECK_EQ(sp_words[5], 0ULL); // envp terminator
    CHECK_EQ(sp_words[7], 0ULL); // apple terminator

    SvcCapture cap{};
    jit::InterpMemory mem{&direct_guest_read, &direct_guest_write, nullptr};
    jit::Tier1Jit jit(mem, &capture_svc, &cap);
    jit.run(state, 16);

    REQUIRE(cap.called);
    CHECK_EQ(cap.imm, 0x80u);
    CHECK_EQ(cap.x16, 1ULL);
    CHECK_EQ(cap.x2, 8ULL);
    CHECK_EQ(cap.x3, 64ULL);
    CHECK_EQ(cap.x0, 72ULL);
}

WINXNU_TEST(jit_svc_dispatches_bsd_getpid_and_exit) {
    // ARM64 code:
    //   0: movz x16, #20      -> 0xD2800290  (BSD getpid)
    //   4: svc  #0x80         -> 0xD4001001
    //   8: mov  x20, x0       -> 0xAA0003F4
    //  12: mov  x0, x20       -> 0xAA1403E0
    //  16: movz x16, #1       -> 0xD2800030  (BSD exit)
    //  20: svc  #0x80         -> 0xD4001001
    const std::array<std::uint32_t, 6> code = {
        0xD2800290u,
        0xD4001001u,
        0xAA0003F4u,
        0xAA1403E0u,
        0xD2800030u,
        0xD4001001u,
    };

    BsdSubsystem bsd;
    KernelContext kctx{};
    kctx.bsd = &bsd;
    kctx.guest_pid = 4242u;

    struct BridgeCtx {
        KernelContext* kctx = nullptr;
        std::uint32_t carry_after_getpid = 1u;
    } bctx{&kctx, 1u};

    auto svc_cb = [](jit::Arm64CpuState& st, std::uint32_t, void* user) -> bool {
        auto* b = static_cast<BridgeCtx*>(user);
        const bool is_getpid = (st.x[16] == 20ULL);
        dispatch_svc(*b->kctx, st);
        if (is_getpid) {
            b->carry_after_getpid = (st.nzcv >> 29) & 1u;
        }
        if (b->kctx->exit_requested) {
            st.exit_reason = static_cast<std::uint32_t>(jit::ExitReason::Halt);
            return false;
        }
        return true;
    };

    jit::Arm64CpuState state{};
    state.pc = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(code.data()));
    state.nzcv = (1u << 29); // Pre-set Carry to verify getpid clears it.

    jit::InterpMemory mem{&direct_guest_read, &direct_guest_write, nullptr};
    jit::Tier1Jit jit(mem, svc_cb, &bctx);
    jit.run(state, 16);

    CHECK_EQ(bctx.carry_after_getpid, 0u);
    CHECK_EQ(state.x[20], static_cast<std::uint64_t>(kctx.guest_pid));
    CHECK(kctx.exit_requested);
    CHECK_EQ(kctx.exit_status, static_cast<int>(kctx.guest_pid));
}
