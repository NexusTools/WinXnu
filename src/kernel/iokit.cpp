// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/iokit.h"

namespace winxnu::kernel {

IoKitSubsystem::IoKitSubsystem(KernelContext* ctx) : ctx_(ctx) {
    build_default_registry();
}

std::uint32_t IoKitSubsystem::add_entry_locked(std::string_view class_name,
                                               std::string_view name,
                                               std::uint32_t parent_id) {
    const std::uint32_t id = next_entry_id_++;
    IoRegistryEntry e;
    e.id = id;
    e.class_name.assign(class_name);
    e.name.assign(name);
    e.parent_id = parent_id;
    entries_.emplace(id, std::move(e));
    if (parent_id != 0) {
        auto pit = entries_.find(parent_id);
        if (pit != entries_.end()) {
            pit->second.children.push_back(id);
        }
    }
    return id;
}

void IoKitSubsystem::build_default_registry() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    connections_.clear();
    next_entry_id_ = 1;
    next_conn_id_ = 1;

    // Root: IOPlatformExpertDevice representing M6 Mac mini (Mac18,5 / A3534 / Apple M6)
    const std::uint32_t root = add_entry_locked("IOPlatformExpertDevice", "Mac18,5", 0);
    entries_[root].properties["model"] = std::string("Mac18,5");
    entries_[root].properties["product-name"] = std::string("Mac mini");
    entries_[root].properties["board-id"] = std::string("Mac-A3534");
    entries_[root].properties["model-number"] = std::string("A3534");
    entries_[root].properties["chip-name"] = std::string("Apple M6");
    entries_[root].properties["target-type"] = std::string("J773");
    entries_[root].properties["manufacturer"] = std::string("Apple Inc.");
    entries_[root].properties["serial-number"] = std::string("C02WINXNU001");
    entries_[root].properties["IOPlatformSerialNumber"] = std::string("C02WINXNU001");
    entries_[root].properties["IOPlatformUUID"] = std::string("00000000-0000-4000-8000-57494E584E55");
    entries_[root].properties["cpu-core-count"] = static_cast<std::uint64_t>(10);

    // Storage: AppleAPFSContainer -> IOMedia
    const std::uint32_t apfs = add_entry_locked("AppleAPFSContainer", "AppleAPFSContainer", root);
    entries_[apfs].properties["BSD Name"] = std::string("disk1");
    entries_[apfs].properties["Content"] = std::string("EF57347C-0000-11AA-AA11-00306543ECAC");
    entries_[apfs].properties["Writable"] = true;

    const std::uint32_t media = add_entry_locked("IOMedia", "Macintosh HD", apfs);
    entries_[media].properties["BSD Name"] = std::string("disk1s1");
    entries_[media].properties["Leaf"] = true;
    entries_[media].properties["Ejectable"] = false;
    entries_[media].properties["Removable"] = false;
    entries_[media].properties["Writable"] = true;
    entries_[media].properties["Whole"] = false;
    entries_[media].properties["Size"] = static_cast<std::uint64_t>(512ULL * 1024ULL * 1024ULL * 1024ULL);

    // Disk image controller: IOHDIXController
    const std::uint32_t hdix = add_entry_locked("IOHDIXController", "IOHDIXController", root);
    entries_[hdix].properties["IOClass"] = std::string("IOHDIXController");
    entries_[hdix].properties["IOUserClientClass"] = std::string("IOHDIXControllerUserClient");

    // Graphics accelerator: RgfxAccelerator
    const std::uint32_t gpu = add_entry_locked("RgfxAccelerator", "RgfxAccelerator", root);
    entries_[gpu].properties["model"] = std::string("Apple M6 GPU");
    entries_[gpu].properties["gpu-core-count"] = static_cast<std::uint64_t>(12);
    entries_[gpu].properties["MetalPluginName"] = std::string("WinXNUMetal");
    entries_[gpu].properties["IOUserClientClass"] = std::string("IOAccelDevice");

    // IOSurfaceRoot
    const std::uint32_t iosurf = add_entry_locked("IOSurfaceRoot", "IOSurfaceRoot", root);
    entries_[iosurf].properties["IOClass"] = std::string("IOSurfaceRoot");
    entries_[iosurf].properties["IOUserClientClass"] = std::string("IOSurfaceRootUserClient");

    // Audio: AppleM6Audio (IOAudioEngine)
    const std::uint32_t audio = add_entry_locked("IOAudioEngine", "AppleM6Audio", root);
    entries_[audio].properties["IOAudioEngineSampleRate"] = static_cast<std::uint64_t>(48000ULL);
    entries_[audio].properties["IOAudioEngineNumChannels"] = static_cast<std::uint64_t>(2ULL);
    entries_[audio].properties["IOAudioEngineDescription"] = std::string("WinXNU WASAPI Audio Bridge");

    // USB: AppleUSBXHCI controller
    const std::uint32_t usb = add_entry_locked("AppleUSBXHCI", "AppleUSBXHCI", root);
    entries_[usb].properties["IOClass"] = std::string("AppleUSBXHCI");
    entries_[usb].properties["locationID"] = static_cast<std::uint64_t>(0x01000000ULL);
}

std::uint32_t IoKitSubsystem::add_entry(std::string_view class_name,
                                        std::string_view name,
                                        std::uint32_t parent_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return add_entry_locked(class_name, name, parent_id);
}

bool IoKitSubsystem::set_property(std::uint32_t entry_id,
                                  std::string_view key,
                                  IoPropertyValue value) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(entry_id);
    if (it == entries_.end()) {
        return false;
    }
    it->second.properties[std::string(key)] = std::move(value);
    return true;
}

std::optional<IoPropertyValue> IoKitSubsystem::get_property(std::uint32_t entry_id,
                                                            std::string_view key) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(entry_id);
    if (it == entries_.end()) {
        return std::nullopt;
    }
    auto pit = it->second.properties.find(std::string(key));
    if (pit == it->second.properties.end()) {
        return std::nullopt;
    }
    return pit->second;
}

std::optional<std::string> IoKitSubsystem::get_string_property(std::uint32_t entry_id,
                                                               std::string_view key) const {
    auto val = get_property(entry_id, key);
    if (!val.has_value()) {
        return std::nullopt;
    }
    if (const auto* s = std::get_if<std::string>(&val.value())) {
        return *s;
    }
    return std::nullopt;
}

std::uint32_t IoKitSubsystem::find_matching(std::string_view class_name) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& [id, entry] : entries_) {
        if (entry.class_name == class_name) {
            return id;
        }
    }
    return 0;
}

std::vector<std::uint32_t> IoKitSubsystem::find_all_matching(std::string_view class_name) const {
    std::vector<std::uint32_t> out;
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& [id, entry] : entries_) {
        if (entry.class_name == class_name) {
            out.push_back(id);
        }
    }
    return out;
}

std::optional<IoRegistryEntry> IoKitSubsystem::get_entry(std::uint32_t entry_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(entry_id);
    if (it == entries_.end()) {
        return std::nullopt;
    }
    return it->second;
}

void IoKitSubsystem::register_method_handler(std::string_view class_name,
                                             IoMethodHandler handler) {
    std::lock_guard<std::mutex> lock(mutex_);
    method_handlers_[std::string(class_name)] = std::move(handler);
}

SysResult IoKitSubsystem::open_service(std::uint32_t entry_id,
                                       std::uint32_t type,
                                       std::uint32_t* out_conn) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = entries_.find(entry_id);
    if (it == entries_.end()) {
        return {0, 0, darwin::ENOENT_};
    }
    const std::uint32_t conn_id = next_conn_id_++;
    Connection conn;
    conn.id = conn_id;
    conn.entry_id = entry_id;
    conn.class_name = it->second.class_name;
    conn.type = type;
    connections_.emplace(conn_id, std::move(conn));
    if (out_conn != nullptr) {
        *out_conn = conn_id;
    }
    return {conn_id, 0, 0};
}

SysResult IoKitSubsystem::close_connection(std::uint32_t conn) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = connections_.find(conn);
    if (it == connections_.end()) {
        return {0, 0, darwin::EBADF_};
    }
    connections_.erase(it);
    return {0, 0, 0};
}

SysResult IoKitSubsystem::call_method(std::uint32_t conn,
                                      std::uint32_t selector,
                                      const std::uint64_t* scalar_in,
                                      std::uint32_t scalar_in_count,
                                      const void* struct_in,
                                      std::size_t struct_in_size,
                                      std::uint64_t* scalar_out,
                                      std::uint32_t* scalar_out_count,
                                      void* struct_out,
                                      std::size_t* struct_out_size) {
    IoMethodHandler handler;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto cit = connections_.find(conn);
        if (cit == connections_.end()) {
            return {0, 0, darwin::EBADF_};
        }
        auto hit = method_handlers_.find(cit->second.class_name);
        if (hit == method_handlers_.end() || !hit->second) {
            return {0, 0, darwin::ENOTSUP_};
        }
        handler = hit->second;
    }

    return handler(selector,
                   scalar_in,
                   scalar_in_count,
                   struct_in,
                   struct_in_size,
                   scalar_out,
                   scalar_out_count,
                   struct_out,
                   struct_out_size);
}

} // namespace winxnu::kernel
