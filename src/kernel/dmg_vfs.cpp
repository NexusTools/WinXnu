// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/dmg_vfs.h"

#include "fs_images/apfs_reader.h"
#include "fs_images/hfsplus_reader.h"
#include "fs_images/iso9660_reader.h"
#include "fs_images/partition_map.h"
#include "fs_images/udif_dmg.h"
#include "pal/shm_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cstring>

namespace winxnu::kernel {

namespace {

std::string normalize_rel_path(std::string_view rel_path) {
    if (rel_path.empty() || rel_path == "/") {
        return "/";
    }
    std::string out(rel_path);
    if (out.front() != '/') {
        out.insert(out.begin(), '/');
    }
    while (out.size() > 1 && out.back() == '/') {
        out.pop_back();
    }
    return out;
}

std::string basename_no_ext(std::string_view path) {
    const std::size_t slash = path.find_last_of("/\\");
    std::string_view name = (slash == std::string_view::npos) ? path : path.substr(slash + 1);
    const std::size_t dot = name.find_last_of('.');
    if (dot != std::string_view::npos && dot > 0) {
        name = name.substr(0, dot);
    }
    return std::string(name);
}

void copy_cstr(char* dst, std::size_t dst_size, std::string_view src) {
    if (dst_size == 0) {
        return;
    }
    const std::size_t n = std::min(src.size(), dst_size - 1);
    if (n > 0) {
        std::memcpy(dst, src.data(), n);
    }
    dst[n] = '\0';
}

bool iequals(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) {
        return false;
    }
    for (std::size_t i = 0; i < a.size(); ++i) {
        const unsigned char ca = static_cast<unsigned char>(a[i]);
        const unsigned char cb = static_cast<unsigned char>(b[i]);
        const unsigned char la = (ca >= 'A' && ca <= 'Z') ? static_cast<unsigned char>(ca + 32) : ca;
        const unsigned char lb = (cb >= 'A' && cb <= 'Z') ? static_cast<unsigned char>(cb + 32) : cb;
        if (la != lb) {
            return false;
        }
    }
    return true;
}

} // namespace

DmgVfs::DmgVfs(pal::ShmArena* shm) : shm_(shm) {}

DmgVfs::~DmgVfs() {
    unmount_all();
}

std::string DmgVfs::derive_volume_name(std::string_view host_path,
                                       std::string_view image_name,
                                       std::string_view requested_name) {
    if (!requested_name.empty()) {
        return std::string(requested_name);
    }
    if (!image_name.empty()) {
        return std::string(image_name);
    }
    std::string base = basename_no_ext(host_path);
    return base.empty() ? std::string("Untitled") : base;
}

std::shared_ptr<fs::VfsImage> DmgVfs::open_best_fs_image(
    const std::shared_ptr<fs::BlockDevice>& disk,
    std::shared_ptr<fs::BlockDevice>& out_part_dev,
    std::string* out_err) {
    if (!disk) {
        if (out_err != nullptr) {
            *out_err = "null block device";
        }
        return nullptr;
    }

    std::string err;
    const fs::PartitionTable table = fs::parse_partition_map(disk, &err);

    // 1. Try explicit partitions first (APFS, then HFS+, then ISO9660).
    for (std::size_t i = 0; i < table.partitions.size(); ++i) {
        auto part = table.open_partition(disk, i);
        if (!part) {
            continue;
        }
        if (auto apfs = fs::ApfsReader::open(part, 0, nullptr)) {
            out_part_dev = part;
            return apfs;
        }
        if (auto hfs = fs::HfsPlusReader::open(part, nullptr)) {
            out_part_dev = part;
            return hfs;
        }
        if (auto iso = fs::Iso9660Reader::open(part, nullptr)) {
            out_part_dev = part;
            return iso;
        }
    }

    // 2. Fall back to trying the whole disk directly (raw / partitionless image).
    if (auto iso = fs::Iso9660Reader::open(disk, nullptr)) {
        out_part_dev = disk;
        return iso;
    }
    if (auto hfs = fs::HfsPlusReader::open(disk, nullptr)) {
        out_part_dev = disk;
        return hfs;
    }
    if (auto apfs = fs::ApfsReader::open(disk, 0, nullptr)) {
        out_part_dev = disk;
        return apfs;
    }

    if (out_err != nullptr) {
        *out_err = "unsupported or corrupted filesystem inside image";
    }
    return nullptr;
}

void DmgVfs::register_shm_slot(const DmgMountInfo& info) {
    if (shm_ == nullptr || !shm_->is_open() || shm_->header() == nullptr) {
        return;
    }
    auto* hdr = shm_->header();
    for (auto& slot : hdr->dmg_mounts) {
        std::uint32_t expected = 0;
        if (slot.state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
            slot.mount_id = info.mount_id;
            slot.owner_win_pid = info.owner_win_pid;
            slot.flags = 1; // mac-only
            copy_cstr(slot.dmg_path, sizeof(slot.dmg_path), info.host_path);
            copy_cstr(slot.volume_path, sizeof(slot.volume_path), info.mount_point);
            return;
        }
    }
}

void DmgVfs::unregister_shm_slot(std::uint32_t mount_id) {
    if (shm_ == nullptr || !shm_->is_open() || shm_->header() == nullptr) {
        return;
    }
    auto* hdr = shm_->header();
    for (auto& slot : hdr->dmg_mounts) {
        if (slot.state.load(std::memory_order_acquire) == 1 && slot.mount_id == mount_id) {
            slot.mount_id = 0;
            slot.owner_win_pid = 0;
            slot.flags = 0;
            slot.dmg_path[0] = '\0';
            slot.volume_path[0] = '\0';
            slot.state.store(0, std::memory_order_release);
            return;
        }
    }
}

Result<DmgMountInfo> DmgVfs::mount_dmg(std::string_view host_path,
                                       std::string_view requested_name,
                                       std::string_view passphrase) {
    if (host_path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "empty DMG path");
    }

    std::string err;
    auto file_dev = fs::FileBlockDevice::open(std::string(host_path), 512, &err);
    if (!file_dev) {
        return Status::Error(ErrorCode::NotFound, err.empty() ? "failed to open image file" : err);
    }

    std::shared_ptr<fs::BlockDevice> logical_dev = file_dev;

    // Handle encrypted DMGs ("encrcdsa") if a passphrase is provided.
    if (!passphrase.empty()) {
        auto dec = fs::UdifDmgDevice::decrypt_encrcdsa(logical_dev, std::string(passphrase), &err);
        if (!dec) {
            return Status::Error(ErrorCode::PermissionDenied,
                                 err.empty() ? "failed to decrypt DMG" : err);
        }
        logical_dev = dec;
    }

    // Try UDIF (.dmg) wrapper, then sparseimage, otherwise treat as raw/ISO.
    if (auto udif = fs::UdifDmgDevice::open(logical_dev, 64, nullptr)) {
        logical_dev = udif;
    } else if (auto sparse = fs::SparseImageDevice::open(logical_dev, nullptr)) {
        logical_dev = sparse;
    }

    return mount_device(std::move(logical_dev), host_path, requested_name);
}

Result<DmgMountInfo> DmgVfs::mount_device(std::shared_ptr<fs::BlockDevice> device,
                                          std::string_view host_path,
                                          std::string_view requested_name) {
    if (!device) {
        return Status::Error(ErrorCode::InvalidArgument, "null block device");
    }

    std::string err;
    std::shared_ptr<fs::BlockDevice> part_dev;
    auto image = open_best_fs_image(device, part_dev, &err);
    if (!image) {
        return Status::Error(ErrorCode::ProtocolError,
                             err.empty() ? "failed to open filesystem image" : err);
    }

    std::lock_guard<std::mutex> lock(mutex_);

    const std::string base_name = derive_volume_name(host_path, image->volume_name(), requested_name);
    std::string final_name = base_name;
    int suffix = 1;
    auto name_exists = [&](std::string_view candidate) {
        return std::any_of(mounts_.begin(), mounts_.end(), [&](const MountRecord& rec) {
            return iequals(rec.info.volume_name, candidate);
        });
    };
    while (name_exists(final_name)) {
        final_name = base_name + " " + std::to_string(suffix++);
    }

    MountRecord rec;
    rec.info.mount_id = next_mount_id_++;
    rec.info.disk_number = next_disk_num_++;
    rec.info.owner_win_pid = ::GetCurrentProcessId();
    rec.info.volume_name = final_name;
    rec.info.mount_point = "/Volumes/" + final_name;
    rec.info.dev_path = "/dev/disk" + std::to_string(rec.info.disk_number);
    rec.info.raw_dev_path = "/dev/rdisk" + std::to_string(rec.info.disk_number);
    rec.info.host_path = std::string(host_path);
    rec.info.fs_type = image->fs_type();
    rec.info.image_size = device->size();
    rec.raw_device = std::move(device);
    rec.partition_device = std::move(part_dev);
    rec.image = std::move(image);

    DmgMountInfo result_info = rec.info;
    mounts_.push_back(std::move(rec));
    register_shm_slot(result_info);
    return result_info;
}

Status DmgVfs::unmount_dmg(std::string_view target) {
    if (target.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "empty unmount target");
    }

    MountRecord removed;
    bool found = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = mounts_.begin(); it != mounts_.end(); ++it) {
            if (iequals(it->info.volume_name, target) ||
                iequals(it->info.mount_point, target) ||
                it->info.dev_path == target ||
                it->info.raw_dev_path == target) {
                removed = std::move(*it);
                mounts_.erase(it);
                found = true;
                break;
            }
        }
    }

    if (!found) {
        return Status::Error(ErrorCode::NotFound, "DMG volume not mounted");
    }

    unregister_shm_slot(removed.info.mount_id);
    // Explicitly drop shared_ptrs outside the lock so the host Win32 HANDLE closes immediately.
    removed.image.reset();
    removed.partition_device.reset();
    removed.raw_device.reset();
    return Status::Ok();
}

void DmgVfs::unmount_all() {
    std::vector<MountRecord> to_drop;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        to_drop = std::move(mounts_);
        mounts_.clear();
    }
    for (auto& rec : to_drop) {
        unregister_shm_slot(rec.info.mount_id);
        rec.image.reset();
        rec.partition_device.reset();
        rec.raw_device.reset();
    }
}

std::vector<DmgMountInfo> DmgVfs::list_mounts() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DmgMountInfo> out;
    out.reserve(mounts_.size());
    for (const auto& rec : mounts_) {
        out.push_back(rec.info);
    }
    return out;
}

bool DmgVfs::find_mount_by_name(std::string_view volume_name, DmgMountInfo& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& rec : mounts_) {
        if (iequals(rec.info.volume_name, volume_name)) {
            out = rec.info;
            return true;
        }
    }
    return false;
}

bool DmgVfs::find_mount_by_dev(std::string_view dev_path, DmgMountInfo& out) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& rec : mounts_) {
        if (rec.info.dev_path == dev_path || rec.info.raw_dev_path == dev_path) {
            out = rec.info;
            return true;
        }
    }
    return false;
}

bool DmgVfs::is_volume_mounted(std::string_view volume_name) const {
    DmgMountInfo info;
    return find_mount_by_name(volume_name, info);
}

bool DmgVfs::stat(std::string_view volume_name,
                  std::string_view rel_path,
                  fs::VfsStat& out,
                  std::string* out_err) const {
    std::shared_ptr<fs::VfsImage> img;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& rec : mounts_) {
            if (iequals(rec.info.volume_name, volume_name)) {
                img = rec.image;
                break;
            }
        }
    }
    if (!img) {
        if (out_err != nullptr) {
            *out_err = "volume not mounted";
        }
        return false;
    }
    return img->stat(normalize_rel_path(rel_path), out, out_err);
}

bool DmgVfs::readdir(std::string_view volume_name,
                     std::string_view rel_path,
                     std::vector<fs::VfsDirEntry>& out,
                     std::string* out_err) const {
    std::shared_ptr<fs::VfsImage> img;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& rec : mounts_) {
            if (iequals(rec.info.volume_name, volume_name)) {
                img = rec.image;
                break;
            }
        }
    }
    if (!img) {
        if (out_err != nullptr) {
            *out_err = "volume not mounted";
        }
        return false;
    }
    return img->readdir(normalize_rel_path(rel_path), out, out_err);
}

bool DmgVfs::read_file(std::string_view volume_name,
                       std::string_view rel_path,
                       std::vector<std::uint8_t>& out,
                       std::string* out_err) const {
    std::shared_ptr<fs::VfsImage> img;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& rec : mounts_) {
            if (iequals(rec.info.volume_name, volume_name)) {
                img = rec.image;
                break;
            }
        }
    }
    if (!img) {
        if (out_err != nullptr) {
            *out_err = "volume not mounted";
        }
        return false;
    }
    return img->open_read(normalize_rel_path(rel_path), out, out_err);
}

bool DmgVfs::readlink(std::string_view volume_name,
                      std::string_view rel_path,
                      std::string& out,
                      std::string* out_err) const {
    std::shared_ptr<fs::VfsImage> img;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& rec : mounts_) {
            if (iequals(rec.info.volume_name, volume_name)) {
                img = rec.image;
                break;
            }
        }
    }
    if (!img) {
        if (out_err != nullptr) {
            *out_err = "volume not mounted";
        }
        return false;
    }
    return img->readlink(normalize_rel_path(rel_path), out, out_err);
}

bool DmgVfs::getxattr(std::string_view volume_name,
                      std::string_view rel_path,
                      std::string_view xattr_name,
                      std::vector<std::uint8_t>& out,
                      std::string* out_err) const {
    std::shared_ptr<fs::VfsImage> img;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& rec : mounts_) {
            if (iequals(rec.info.volume_name, volume_name)) {
                img = rec.image;
                break;
            }
        }
    }
    if (!img) {
        if (out_err != nullptr) {
            *out_err = "volume not mounted";
        }
        return false;
    }
    return img->getxattr(normalize_rel_path(rel_path), std::string(xattr_name), out, out_err);
}

std::size_t DmgVfs::read_dev(std::string_view dev_path,
                             std::uint64_t offset,
                             void* out,
                             std::size_t count,
                             std::string* out_err) const {
    std::shared_ptr<fs::BlockDevice> dev;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& rec : mounts_) {
            if (rec.info.dev_path == dev_path || rec.info.raw_dev_path == dev_path) {
                dev = rec.raw_device;
                break;
            }
        }
    }
    if (!dev) {
        if (out_err != nullptr) {
            *out_err = "device not found";
        }
        return 0;
    }
    return dev->read(offset, out, count, out_err);
}

} // namespace winxnu::kernel
