#pragma once

#include "broker/broker_server.h"
#include "common/status.h"

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace winxnu::broker {

class BrokerClient {
public:
    BrokerClient() = default;
    ~BrokerClient();

    BrokerClient(const BrokerClient&) = delete;
    BrokerClient& operator=(const BrokerClient&) = delete;

    [[nodiscard]] Status connect(std::string_view session_name, std::uint32_t timeout_ms = 5000);
    void disconnect() noexcept;

    [[nodiscard]] bool is_connected() const noexcept { return pipe_ != nullptr; }

    [[nodiscard]] Status ping();

    [[nodiscard]] Result<std::uint32_t> register_process(std::uint32_t win_pid,
                                                         std::uint32_t parent_guest_pid,
                                                         std::uint32_t flags,
                                                         std::string_view name);

    [[nodiscard]] Status unregister_process(std::uint32_t guest_pid, std::uint32_t win_pid = 0);

    [[nodiscard]] Result<std::uint64_t> duplicate_handle(std::uint32_t source_pid,
                                                         std::uint32_t target_pid,
                                                         std::uint64_t source_handle,
                                                         std::uint32_t desired_access = 0,
                                                         bool same_access = true);

    [[nodiscard]] Result<std::vector<ProcessInfo>> list_processes();

    [[nodiscard]] Result<std::uint32_t> register_dmg_mount(std::uint32_t owner_win_pid,
                                                           std::uint32_t flags,
                                                           std::string_view dmg_path,
                                                           std::string_view volume_path);

    [[nodiscard]] Status unregister_dmg_mount(std::uint32_t mount_id);

    [[nodiscard]] Result<std::vector<DmgMountInfo>> list_dmg_mounts();

private:
    [[nodiscard]] Result<std::vector<std::uint8_t>> transact(MsgKind kind,
                                                             const void* payload,
                                                             std::uint32_t payload_size);

    void* pipe_ = nullptr;
    std::uint32_t next_seq_ = 1;
    std::string session_name_;
};

} // namespace winxnu::broker
