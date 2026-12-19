// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "common/status.h"
#include "jit/cpu_state.h"
#include "kernel/codesign.h"
#include "kernel/macho.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace winxnu::pal {
class VmSpace;
} // namespace winxnu::pal

namespace winxnu::kernel {

struct LoadedSegment {
    std::string name;
    std::uintptr_t vmaddr = 0;
    std::size_t vmsize = 0;
    std::uint32_t initprot = 0;
    std::uint32_t maxprot = 0;
};

struct LoadedImage {
    std::uintptr_t load_bias = 0;
    std::uintptr_t text_base = 0;
    std::uintptr_t entry_pc = 0;
    std::uint64_t stack_size = 0;
    std::uint32_t filetype = 0;
    std::uint32_t cpusubtype = 0;
    std::string dylinker;
    bool has_uuid = false;
    std::array<std::uint8_t, 16> uuid{};
    bool has_build_version = false;
    std::uint32_t platform = 0;
    std::uint32_t minos = 0;
    std::uint32_t sdk = 0;
    bool has_chained_fixups = false;
    bool has_code_signature = false;
    CodeDirectoryInfo code_directory{};
    std::vector<LoadedSegment> segments;
    std::uintptr_t stack_base = 0;
    std::size_t stack_mapped_size = 0;
    std::uintptr_t initial_sp = 0;
};

struct DyldCacheInfo {
    std::string magic;
    std::uint32_t mapping_count = 0;
    std::uint64_t dyld_base_address = 0;
    std::array<std::uint8_t, 16> uuid{};
    std::vector<macho::DyldCacheMappingInfo> mappings;
};

class LoaderSubsystem {
public:
    static constexpr std::size_t kDefaultStackSize = 8 * 1024 * 1024; // 8 MiB

    LoaderSubsystem() noexcept = default;

    // Selects the ARM64 (or ARM64E) slice from a FAT binary or returns the
    // input buffer unchanged if it is already a thin MH_MAGIC_64 ARM64 image.
    [[nodiscard]] static Result<std::pair<const std::uint8_t*, std::size_t>>
    select_arm64_slice(const std::uint8_t* data, std::size_t size);

    // Parses a slide-0 dyld_shared_cache_arm64e header and its mapping table.
    [[nodiscard]] static Result<DyldCacheInfo>
    parse_dyld_cache_header(const std::uint8_t* data, std::size_t size);

    // Loads an ARM64 Mach-O 64-bit binary from memory into `vm`:
    //   - maps 16 KiB aligned segments (__TEXT RX, __DATA_CONST RO, __DATA RW, zero-fill)
    //   - extracts LC_MAIN/LC_UNIXTHREAD, LC_LOAD_DYLINKER, LC_UUID, LC_BUILD_VERSION,
    //     LC_DYLD_CHAINED_FIXUPS, and LC_CODE_SIGNATURE (CDHash).
    [[nodiscard]] Result<LoadedImage> load_macho(pal::VmSpace& vm,
                                                 const std::uint8_t* data,
                                                 std::size_t size,
                                                 std::uintptr_t preferred_base = 0);

    // Allocates a guest stack in `vm`, writes the XNU ARM64 initial stack frame:
    //   [mach_header_ptr? omitted for direct entry]
    //   argc (uint64_t)
    //   argv[0..argc-1], nullptr
    //   envp[0..envc-1], nullptr
    //   apple[0..applec-1], nullptr
    // aligned to 16 bytes, and initializes `state` (pc, sp, x0..x30 = 0).
    [[nodiscard]] Status setup_initial_stack_and_state(
        pal::VmSpace& vm,
        LoadedImage& image,
        jit::Arm64CpuState& state,
        const std::vector<std::string>& argv,
        const std::vector<std::string>& envp,
        const std::vector<std::string>& apple,
        std::size_t stack_size = kDefaultStackSize);
};

} // namespace winxnu::kernel
