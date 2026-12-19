// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>

namespace winxnu::macho {

// Mach-O magic numbers
inline constexpr std::uint32_t MH_MAGIC_64 = 0xFEEDFACFu;
inline constexpr std::uint32_t MH_CIGAM_64 = 0xCFFAEDFEu;
inline constexpr std::uint32_t FAT_MAGIC = 0xCAFEBABEu;
inline constexpr std::uint32_t FAT_CIGAM = 0xBEBAFECA;
inline constexpr std::uint32_t FAT_MAGIC_64 = 0xCAFEBABFu;
inline constexpr std::uint32_t FAT_CIGAM_64 = 0xBFBAFECA;

// CPU types & subtypes
inline constexpr std::uint32_t CPU_ARCH_ABI64 = 0x01000000u;
inline constexpr std::uint32_t CPU_TYPE_ARM = 12u;
inline constexpr std::uint32_t CPU_TYPE_ARM64 = CPU_TYPE_ARM | CPU_ARCH_ABI64;
inline constexpr std::uint32_t CPU_SUBTYPE_ARM64_ALL = 0u;
inline constexpr std::uint32_t CPU_SUBTYPE_ARM64E = 2u;
inline constexpr std::uint32_t CPU_SUBTYPE_MASK = 0xFF000000u;

// File types
inline constexpr std::uint32_t MH_EXECUTE = 0x2u;
inline constexpr std::uint32_t MH_DYLIB = 0x6u;
inline constexpr std::uint32_t MH_DYLINKER = 0x7u;
inline constexpr std::uint32_t MH_BUNDLE = 0x8u;

// Load commands
inline constexpr std::uint32_t LC_REQ_DYLD = 0x80000000u;
inline constexpr std::uint32_t LC_UNIXTHREAD = 0x5u;
inline constexpr std::uint32_t LC_LOAD_DYLINKER = 0xEu;
inline constexpr std::uint32_t LC_SEGMENT_64 = 0x19u;
inline constexpr std::uint32_t LC_UUID = 0x1Bu;
inline constexpr std::uint32_t LC_CODE_SIGNATURE = 0x1Du;
inline constexpr std::uint32_t LC_MAIN = (0x28u | LC_REQ_DYLD);
inline constexpr std::uint32_t LC_BUILD_VERSION = 0x32u;
inline constexpr std::uint32_t LC_DYLD_CHAINED_FIXUPS = (0x34u | LC_REQ_DYLD);

// Thread flavor for ARM64
inline constexpr std::uint32_t ARM_THREAD_STATE64 = 6u;

// Code signature magics (big-endian on disk)
inline constexpr std::uint32_t CSMAGIC_EMBEDDED_SIGNATURE = 0xFADE0CC0u;
inline constexpr std::uint32_t CSMAGIC_CODEDIRECTORY = 0xFADE0C02u;
inline constexpr std::uint32_t CSSLOT_CODEDIRECTORY = 0u;

// Hash types for code directory
inline constexpr std::uint8_t CS_HASHTYPE_SHA1 = 1u;
inline constexpr std::uint8_t CS_HASHTYPE_SHA256 = 2u;
inline constexpr std::uint8_t CS_HASHTYPE_SHA256_TRUNCATED = 3u;
inline constexpr std::uint8_t CS_HASHTYPE_SHA384 = 4u;

#pragma pack(push, 1)

struct FatHeader {
    std::uint32_t magic;
    std::uint32_t nfat_arch;
};
static_assert(sizeof(FatHeader) == 8);

struct FatArch {
    std::uint32_t cputype;
    std::uint32_t cpusubtype;
    std::uint32_t offset;
    std::uint32_t size;
    std::uint32_t align;
};
static_assert(sizeof(FatArch) == 20);

struct MachHeader64 {
    std::uint32_t magic;
    std::uint32_t cputype;
    std::uint32_t cpusubtype;
    std::uint32_t filetype;
    std::uint32_t ncmds;
    std::uint32_t sizeofcmds;
    std::uint32_t flags;
    std::uint32_t reserved;
};
static_assert(sizeof(MachHeader64) == 32);

struct LoadCommand {
    std::uint32_t cmd;
    std::uint32_t cmdsize;
};
static_assert(sizeof(LoadCommand) == 8);

struct SegmentCommand64 {
    std::uint32_t cmd;
    std::uint32_t cmdsize;
    char segname[16];
    std::uint64_t vmaddr;
    std::uint64_t vmsize;
    std::uint64_t fileoff;
    std::uint64_t filesize;
    std::uint32_t maxprot;
    std::uint32_t initprot;
    std::uint32_t nsects;
    std::uint32_t flags;
};
static_assert(sizeof(SegmentCommand64) == 72);

struct Section64 {
    char sectname[16];
    char segname[16];
    std::uint64_t addr;
    std::uint64_t size;
    std::uint32_t offset;
    std::uint32_t align;
    std::uint32_t reloff;
    std::uint32_t nreloc;
    std::uint32_t flags;
    std::uint32_t reserved1;
    std::uint32_t reserved2;
    std::uint32_t reserved3;
};
static_assert(sizeof(Section64) == 80);

struct EntryPointCommand {
    std::uint32_t cmd;
    std::uint32_t cmdsize;
    std::uint64_t entryoff;
    std::uint64_t stacksize;
};
static_assert(sizeof(EntryPointCommand) == 24);

struct DylinkerCommand {
    std::uint32_t cmd;
    std::uint32_t cmdsize;
    std::uint32_t name_offset;
};
static_assert(sizeof(DylinkerCommand) == 12);

struct UuidCommand {
    std::uint32_t cmd;
    std::uint32_t cmdsize;
    std::uint8_t uuid[16];
};
static_assert(sizeof(UuidCommand) == 24);

struct BuildVersionCommand {
    std::uint32_t cmd;
    std::uint32_t cmdsize;
    std::uint32_t platform;
    std::uint32_t minos;
    std::uint32_t sdk;
    std::uint32_t ntools;
};
static_assert(sizeof(BuildVersionCommand) == 24);

struct LinkeditDataCommand {
    std::uint32_t cmd;
    std::uint32_t cmdsize;
    std::uint32_t dataoff;
    std::uint32_t datasize;
};
static_assert(sizeof(LinkeditDataCommand) == 16);

struct ArmThreadState64 {
    std::uint64_t x[29];
    std::uint64_t fp;
    std::uint64_t lr;
    std::uint64_t sp;
    std::uint64_t pc;
    std::uint32_t cpsr;
    std::uint32_t pad;
};
static_assert(sizeof(ArmThreadState64) == 272);

struct DyldCacheHeader {
    char magic[16];
    std::uint32_t mapping_offset;
    std::uint32_t mapping_count;
    std::uint32_t images_offset_old;
    std::uint32_t images_count_old;
    std::uint64_t dyld_base_address;
    std::uint64_t code_signature_offset;
    std::uint64_t code_signature_size;
    std::uint64_t slide_info_offset_unused;
    std::uint64_t slide_info_size_unused;
    std::uint64_t local_symbols_offset;
    std::uint64_t local_symbols_size;
    std::uint8_t uuid[16];
    std::uint64_t cache_type;
    std::uint32_t branch_pools_offset;
    std::uint32_t branch_pools_count;
    std::uint64_t accelerate_info_addr;
    std::uint64_t accelerate_info_size;
    std::uint64_t images_text_offset;
    std::uint64_t images_text_count;
};

struct DyldCacheMappingInfo {
    std::uint64_t address;
    std::uint64_t size;
    std::uint64_t file_offset;
    std::uint32_t max_prot;
    std::uint32_t init_prot;
};
static_assert(sizeof(DyldCacheMappingInfo) == 32);

#pragma pack(pop)

// Big-endian byte swap helper for FAT headers and code signatures.
[[nodiscard]] constexpr std::uint32_t bswap32(std::uint32_t v) noexcept {
    return ((v & 0x000000FFu) << 24) |
           ((v & 0x0000FF00u) << 8) |
           ((v & 0x00FF0000u) >> 8) |
           ((v & 0xFF000000u) >> 24);
}

} // namespace winxnu::macho
