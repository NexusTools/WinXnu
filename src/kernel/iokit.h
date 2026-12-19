// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "kernel/darwin.h"
#include "kernel/kernel_ctx.h"

#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <variant>
#include <vector>

namespace winxnu::kernel {

using IoPropertyValue = std::variant<std::string, std::uint64_t, std::int64_t, bool, std::vector<std::uint8_t>>;

struct IoRegistryEntry {
    std::uint32_t id = 0;
    std::string class_name;
    std::string name;
    std::uint32_t parent_id = 0;
    std::unordered_map<std::string, IoPropertyValue> properties;
    std::vector<std::uint32_t> children;
};

using IoMethodHandler = std::function<SysResult(std::uint32_t selector,
                                                const std::uint64_t* scalar_in,
                                                std::uint32_t scalar_in_count,
                                                const void* struct_in,
                                                std::size_t struct_in_size,
                                                std::uint64_t* scalar_out,
                                                std::uint32_t* scalar_out_count,
                                                void* struct_out,
                                                std::size_t* struct_out_size)>;

class IoKitSubsystem {
public:
    explicit IoKitSubsystem(KernelContext* ctx = nullptr);
    ~IoKitSubsystem() = default;

    IoKitSubsystem(const IoKitSubsystem&) = delete;
    IoKitSubsystem& operator=(const IoKitSubsystem&) = delete;

    void set_context(KernelContext* ctx) noexcept { ctx_ = ctx; }

    // Populates the default in-memory M6 Mac mini (Mac18,5 / A3534 / Apple M6) registry.
    void build_default_registry();

    // Adds a node to the registry and returns its entry ID.
    std::uint32_t add_entry(std::string_view class_name,
                            std::string_view name,
                            std::uint32_t parent_id = 0);

    // Sets a property on an existing entry.
    bool set_property(std::uint32_t entry_id, std::string_view key, IoPropertyValue value);

    // Gets a property from an entry (exact match).
    std::optional<IoPropertyValue> get_property(std::uint32_t entry_id, std::string_view key) const;

    // Convenience helper for string properties.
    std::optional<std::string> get_string_property(std::uint32_t entry_id, std::string_view key) const;

    // Returns the first entry ID matching the given IOProviderClass / class_name.
    std::uint32_t find_matching(std::string_view class_name) const;

    // Returns all entry IDs matching the given class_name.
    std::vector<std::uint32_t> find_all_matching(std::string_view class_name) const;

    // Returns a snapshot of an entry by ID.
    std::optional<IoRegistryEntry> get_entry(std::uint32_t entry_id) const;

    // Registers a method handler for a given service class name.
    void register_method_handler(std::string_view class_name, IoMethodHandler handler);

    // Opens a user-client connection to a registry service entry.
    SysResult open_service(std::uint32_t entry_id, std::uint32_t type, std::uint32_t* out_conn);

    // Closes a user-client connection.
    SysResult close_connection(std::uint32_t conn);

    // Calls an external method on an open user-client connection.
    SysResult call_method(std::uint32_t conn,
                          std::uint32_t selector,
                          const std::uint64_t* scalar_in,
                          std::uint32_t scalar_in_count,
                          const void* struct_in,
                          std::size_t struct_in_size,
                          std::uint64_t* scalar_out,
                          std::uint32_t* scalar_out_count,
                          void* struct_out,
                          std::size_t* struct_out_size);

private:
    struct Connection {
        std::uint32_t id = 0;
        std::uint32_t entry_id = 0;
        std::string class_name;
        std::uint32_t type = 0;
    };

    KernelContext* ctx_ = nullptr;
    mutable std::mutex mutex_;
    std::uint32_t next_entry_id_ = 1;
    std::uint32_t next_conn_id_ = 1;
    std::unordered_map<std::uint32_t, IoRegistryEntry> entries_;
    std::unordered_map<std::uint32_t, Connection> connections_;
    std::unordered_map<std::string, IoMethodHandler> method_handlers_;

    std::uint32_t add_entry_locked(std::string_view class_name,
                                   std::string_view name,
                                   std::uint32_t parent_id);
};

} // namespace winxnu::kernel
