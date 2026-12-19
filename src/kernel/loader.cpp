// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/loader.h"

#include "pal/vm_win.h"

#include <algorithm>
#include <cstring>

namespace winxnu::kernel {
namespace {

constexpr std::uintptr_t align_down_page(std::uintptr_t v) noexcept {
    return v & ~(pal::kGuestPageSize - 1);
}

constexpr std::size_t align_up_page(std::size_t v) noexcept {
    return (v + pal::kGuestPageSize - 1) & ~(pal::kGuestPageSize - 1);
}

constexpr std::uintptr_t align_down_16(std::uintptr_t v) noexcept {
    return v & ~static_cast<std::uintptr_t>(0xFULL);
}

std::uint32_t segment_prot_for_name(const char segname[16], std::uint32_t initprot) noexcept {
    std::string_view name(segname, strnlen(segname, 16));
    if (name == "__TEXT") {
        return pal::kVmProtRX;
    }
    if (name == "__DATA_CONST") {
        return pal::kVmProtRead;
    }
    if (name == "__DATA") {
        return pal::kVmProtRW;
    }
    if (name == "__PAGEZERO") {
        return pal::kVmProtNone;
    }
    std::uint32_t out = pal::kVmProtNone;
    if (initprot & 1u) out |= pal::kVmProtRead;
    if (initprot & 2u) out |= pal::kVmProtWrite;
    if (initprot & 4u) out |= pal::kVmProtExec;
    return out;
}

} // namespace

Result<std::pair<const std::uint8_t*, std::size_t>>
LoaderSubsystem::select_arm64_slice(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr || size < sizeof(macho::MachHeader64)) {
        return Status::Error(ErrorCode::InvalidArgument, "Mach-O buffer too small");
    }

    std::uint32_t magic = 0;
    std::memcpy(&magic, data, sizeof(magic));

    if (magic == macho::MH_MAGIC_64) {
        return std::make_pair(data, size);
    }

    if (magic == macho::FAT_MAGIC || magic == macho::FAT_CIGAM) {
        if (size < sizeof(macho::FatHeader)) {
            return Status::Error(ErrorCode::InvalidArgument, "FAT header truncated");
        }
        macho::FatHeader fh{};
        std::memcpy(&fh, data, sizeof(fh));
        const bool swap = (magic == macho::FAT_CIGAM);
        const std::uint32_t nfat = swap ? macho::bswap32(fh.nfat_arch) : fh.nfat_arch;

        if (sizeof(macho::FatHeader) + static_cast<std::size_t>(nfat) * sizeof(macho::FatArch) > size) {
            return Status::Error(ErrorCode::InvalidArgument, "FAT arch table truncated");
        }

        const std::uint8_t* best_ptr = nullptr;
        std::size_t best_size = 0;
        for (std::uint32_t i = 0; i < nfat; ++i) {
            macho::FatArch arch{};
            std::memcpy(&arch, data + sizeof(macho::FatHeader) + i * sizeof(macho::FatArch), sizeof(arch));
            const std::uint32_t cputype = swap ? macho::bswap32(arch.cputype) : arch.cputype;
            const std::uint32_t cpusubtype = (swap ? macho::bswap32(arch.cpusubtype) : arch.cpusubtype) & ~macho::CPU_SUBTYPE_MASK;
            const std::uint32_t offset = swap ? macho::bswap32(arch.offset) : arch.offset;
            const std::uint32_t slice_size = swap ? macho::bswap32(arch.size) : arch.size;

            if (cputype != macho::CPU_TYPE_ARM64) {
                continue;
            }
            if (static_cast<std::size_t>(offset) + slice_size > size) {
                return Status::Error(ErrorCode::InvalidArgument, "FAT ARM64 slice out of bounds");
            }
            if (cpusubtype == macho::CPU_SUBTYPE_ARM64E) {
                return std::make_pair(data + offset, static_cast<std::size_t>(slice_size));
            }
            if (best_ptr == nullptr) {
                best_ptr = data + offset;
                best_size = static_cast<std::size_t>(slice_size);
            }
        }
        if (best_ptr != nullptr) {
            return std::make_pair(best_ptr, best_size);
        }
        return Status::Error(ErrorCode::NotFound, "no ARM64 slice in FAT binary");
    }

    return Status::Error(ErrorCode::InvalidArgument, "unsupported Mach-O magic");
}

Result<DyldCacheInfo>
LoaderSubsystem::parse_dyld_cache_header(const std::uint8_t* data, std::size_t size) {
    if (data == nullptr || size < sizeof(macho::DyldCacheHeader)) {
        return Status::Error(ErrorCode::InvalidArgument, "dyld shared cache header too small");
    }

    macho::DyldCacheHeader hdr{};
    std::memcpy(&hdr, data, sizeof(hdr));
    std::string_view magic(hdr.magic, strnlen(hdr.magic, sizeof(hdr.magic)));
    if (!magic.starts_with("dyld_v1")) {
        return Status::Error(ErrorCode::InvalidArgument, "invalid dyld shared cache magic");
    }

    const std::size_t map_end = static_cast<std::size_t>(hdr.mapping_offset) +
                                static_cast<std::size_t>(hdr.mapping_count) * sizeof(macho::DyldCacheMappingInfo);
    if (map_end > size) {
        return Status::Error(ErrorCode::InvalidArgument, "dyld shared cache mapping table truncated");
    }

    DyldCacheInfo info{};
    info.magic.assign(magic);
    info.mapping_count = hdr.mapping_count;
    info.dyld_base_address = hdr.dyld_base_address;
    std::memcpy(info.uuid.data(), hdr.uuid, info.uuid.size());
    info.mappings.reserve(hdr.mapping_count);
    for (std::uint32_t i = 0; i < hdr.mapping_count; ++i) {
        macho::DyldCacheMappingInfo m{};
        std::memcpy(&m, data + hdr.mapping_offset + i * sizeof(m), sizeof(m));
        info.mappings.push_back(m);
    }
    return info;
}

Result<LoadedImage> LoaderSubsystem::load_macho(pal::VmSpace& vm,
                                                const std::uint8_t* data,
                                                std::size_t size,
                                                std::uintptr_t preferred_base) {
    auto slice_res = select_arm64_slice(data, size);
    if (!slice_res.ok()) {
        return slice_res.status();
    }
    const std::uint8_t* bin = slice_res.value().first;
    const std::size_t bin_size = slice_res.value().second;

    if (bin_size < sizeof(macho::MachHeader64)) {
        return Status::Error(ErrorCode::InvalidArgument, "Mach-O header truncated");
    }

    macho::MachHeader64 mh{};
    std::memcpy(&mh, bin, sizeof(mh));
    if (mh.magic != macho::MH_MAGIC_64) {
        return Status::Error(ErrorCode::InvalidArgument, "expected MH_MAGIC_64");
    }
    if (mh.cputype != macho::CPU_TYPE_ARM64) {
        return Status::Error(ErrorCode::InvalidArgument, "expected CPU_TYPE_ARM64");
    }
    if (sizeof(macho::MachHeader64) + mh.sizeofcmds > bin_size) {
        return Status::Error(ErrorCode::InvalidArgument, "Mach-O load commands out of bounds");
    }

    LoadedImage image{};
    image.filetype = mh.filetype;
    image.cpusubtype = mh.cpusubtype & ~macho::CPU_SUBTYPE_MASK;

    bool has_main = false;
    std::uint64_t main_entryoff = 0;
    bool has_unixthread = false;
    std::uint64_t unixthread_pc = 0;

    std::size_t cmd_off = sizeof(macho::MachHeader64);
    const std::size_t cmds_end = sizeof(macho::MachHeader64) + mh.sizeofcmds;

    for (std::uint32_t i = 0; i < mh.ncmds; ++i) {
        if (cmd_off + sizeof(macho::LoadCommand) > cmds_end) {
            return Status::Error(ErrorCode::InvalidArgument, "truncated load command header");
        }
        macho::LoadCommand lc{};
        std::memcpy(&lc, bin + cmd_off, sizeof(lc));
        if (lc.cmdsize < sizeof(macho::LoadCommand) || cmd_off + lc.cmdsize > cmds_end) {
            return Status::Error(ErrorCode::InvalidArgument, "invalid load command size");
        }

        switch (lc.cmd) {
            case macho::LC_SEGMENT_64: {
                if (lc.cmdsize < sizeof(macho::SegmentCommand64)) {
                    return Status::Error(ErrorCode::InvalidArgument, "LC_SEGMENT_64 too small");
                }
                macho::SegmentCommand64 seg{};
                std::memcpy(&seg, bin + cmd_off, sizeof(seg));
                std::string segname(seg.segname, strnlen(seg.segname, 16));
                if (segname == "__PAGEZERO" || seg.vmsize == 0) {
                    break;
                }
                if (seg.fileoff + seg.filesize > bin_size) {
                    return Status::Error(ErrorCode::InvalidArgument, "segment file data out of bounds");
                }

                const std::uintptr_t seg_start = align_down_page(static_cast<std::uintptr_t>(seg.vmaddr));
                const std::size_t seg_pad = static_cast<std::size_t>(seg.vmaddr - seg_start);
                const std::size_t seg_size = align_up_page(static_cast<std::size_t>(seg.vmsize) + seg_pad);
                const std::uintptr_t hint = (preferred_base != 0) ? (preferred_base + (seg_start - image.text_base)) : seg_start;

                auto alloc_res = vm.alloc_anon(hint, seg_size, pal::kVmProtRW);
                if (!alloc_res.ok()) {
                    // Fallback to any free gap in VmSpace if preferred hint was unavailable.
                    alloc_res = vm.alloc_anon(0, seg_size, pal::kVmProtRW);
                    if (!alloc_res.ok()) {
                        return alloc_res.status();
                    }
                }
                const std::uintptr_t mapped_base = alloc_res.value();
                std::memset(reinterpret_cast<void*>(mapped_base), 0, seg_size);
                if (seg.filesize > 0) {
                    std::memcpy(reinterpret_cast<void*>(mapped_base + seg_pad),
                                bin + seg.fileoff,
                                static_cast<std::size_t>(seg.filesize));
                }

                const std::uint32_t final_prot = segment_prot_for_name(seg.segname, seg.initprot);
                Status prot_st = vm.protect(mapped_base, seg_size, final_prot);
                if (!prot_st.ok()) {
                    return prot_st;
                }

                if (segname == "__TEXT") {
                    image.text_base = mapped_base + seg_pad;
                    image.load_bias = (mapped_base + seg_pad) - static_cast<std::uintptr_t>(seg.vmaddr);
                }

                image.segments.push_back(LoadedSegment{
                    std::move(segname),
                    mapped_base,
                    seg_size,
                    final_prot,
                    seg.maxprot,
                });
                break;
            }
            case macho::LC_MAIN: {
                if (lc.cmdsize < sizeof(macho::EntryPointCommand)) {
                    return Status::Error(ErrorCode::InvalidArgument, "LC_MAIN too small");
                }
                macho::EntryPointCommand ep{};
                std::memcpy(&ep, bin + cmd_off, sizeof(ep));
                has_main = true;
                main_entryoff = ep.entryoff;
                image.stack_size = ep.stacksize;
                break;
            }
            case macho::LC_UNIXTHREAD: {
                if (lc.cmdsize >= sizeof(macho::LoadCommand) + 8 + sizeof(macho::ArmThreadState64)) {
                    std::uint32_t flavor = 0;
                    std::memcpy(&flavor, bin + cmd_off + 8, sizeof(flavor));
                    if (flavor == macho::ARM_THREAD_STATE64) {
                        macho::ArmThreadState64 ts{};
                        std::memcpy(&ts, bin + cmd_off + 16, sizeof(ts));
                        has_unixthread = true;
                        unixthread_pc = ts.pc;
                    }
                }
                break;
            }
            case macho::LC_LOAD_DYLINKER: {
                if (lc.cmdsize >= sizeof(macho::DylinkerCommand)) {
                    macho::DylinkerCommand dl{};
                    std::memcpy(&dl, bin + cmd_off, sizeof(dl));
                    if (dl.name_offset < lc.cmdsize) {
                        const char* s = reinterpret_cast<const char*>(bin + cmd_off + dl.name_offset);
                        const std::size_t max_len = lc.cmdsize - dl.name_offset;
                        image.dylinker.assign(s, strnlen(s, max_len));
                    }
                }
                break;
            }
            case macho::LC_UUID: {
                if (lc.cmdsize >= sizeof(macho::UuidCommand)) {
                    macho::UuidCommand u{};
                    std::memcpy(&u, bin + cmd_off, sizeof(u));
                    image.has_uuid = true;
                    std::memcpy(image.uuid.data(), u.uuid, 16);
                }
                break;
            }
            case macho::LC_BUILD_VERSION: {
                if (lc.cmdsize >= sizeof(macho::BuildVersionCommand)) {
                    macho::BuildVersionCommand bv{};
                    std::memcpy(&bv, bin + cmd_off, sizeof(bv));
                    image.has_build_version = true;
                    image.platform = bv.platform;
                    image.minos = bv.minos;
                    image.sdk = bv.sdk;
                }
                break;
            }
            case macho::LC_DYLD_CHAINED_FIXUPS: {
                image.has_chained_fixups = true;
                break;
            }
            case macho::LC_CODE_SIGNATURE: {
                if (lc.cmdsize >= sizeof(macho::LinkeditDataCommand)) {
                    macho::LinkeditDataCommand ld{};
                    std::memcpy(&ld, bin + cmd_off, sizeof(ld));
                    if (static_cast<std::size_t>(ld.dataoff) + ld.datasize <= bin_size) {
                        auto cs_res = parse_code_signature(bin + ld.dataoff, ld.datasize);
                        if (cs_res.ok()) {
                            image.has_code_signature = true;
                            image.code_directory = std::move(cs_res.value());
                        }
                    }
                }
                break;
            }
            default:
                break;
        }

        cmd_off += lc.cmdsize;
    }

    if (has_main) {
        image.entry_pc = image.text_base + static_cast<std::uintptr_t>(main_entryoff);
    } else if (has_unixthread) {
        image.entry_pc = static_cast<std::uintptr_t>(unixthread_pc) + image.load_bias;
    }

    return image;
}

Status LoaderSubsystem::setup_initial_stack_and_state(
    pal::VmSpace& vm,
    LoadedImage& image,
    jit::Arm64CpuState& state,
    const std::vector<std::string>& argv,
    const std::vector<std::string>& envp,
    const std::vector<std::string>& apple,
    std::size_t stack_size) {
    const std::size_t mapped_size = align_up_page(stack_size > 0 ? stack_size : kDefaultStackSize);
    auto stack_res = vm.alloc_anon(0, mapped_size, pal::kVmProtRW);
    if (!stack_res.ok()) {
        return stack_res.status();
    }

    const std::uintptr_t stack_base = stack_res.value();
    const std::uintptr_t stack_top = stack_base + mapped_size;
    std::memset(reinterpret_cast<void*>(stack_base), 0, mapped_size);

    std::uintptr_t sp = stack_top;

    auto push_string = [&](const std::string& s) -> std::uintptr_t {
        const std::size_t len = s.size() + 1;
        sp -= len;
        std::memcpy(reinterpret_cast<void*>(sp), s.c_str(), len);
        return sp;
    };

    std::vector<std::uintptr_t> apple_ptrs;
    apple_ptrs.reserve(apple.size());
    for (const auto& s : apple) {
        apple_ptrs.push_back(push_string(s));
    }

    std::vector<std::uintptr_t> env_ptrs;
    env_ptrs.reserve(envp.size());
    for (const auto& s : envp) {
        env_ptrs.push_back(push_string(s));
    }

    std::vector<std::uintptr_t> arg_ptrs;
    arg_ptrs.reserve(argv.size());
    for (const auto& s : argv) {
        arg_ptrs.push_back(push_string(s));
    }

    // Compute pointer table size in bytes:
    // argc (1) + argv (N+1) + envp (M+1) + apple (K+1)
    const std::size_t qwords = 1 + (arg_ptrs.size() + 1) + (env_ptrs.size() + 1) + (apple_ptrs.size() + 1);
    const std::size_t table_bytes = qwords * sizeof(std::uint64_t);

    sp = align_down_16(sp - table_bytes);
    auto* slot = reinterpret_cast<std::uint64_t*>(sp);

    *slot++ = static_cast<std::uint64_t>(arg_ptrs.size());
    for (std::uintptr_t p : arg_ptrs) {
        *slot++ = static_cast<std::uint64_t>(p);
    }
    *slot++ = 0;

    for (std::uintptr_t p : env_ptrs) {
        *slot++ = static_cast<std::uint64_t>(p);
    }
    *slot++ = 0;

    for (std::uintptr_t p : apple_ptrs) {
        *slot++ = static_cast<std::uint64_t>(p);
    }
    *slot++ = 0;

    image.stack_base = stack_base;
    image.stack_mapped_size = mapped_size;
    image.initial_sp = sp;

    state = jit::Arm64CpuState{};
    state.sp = static_cast<std::uint64_t>(sp);
    state.pc = static_cast<std::uint64_t>(image.entry_pc);
    return Status::Ok();
}

} // namespace winxnu::kernel
