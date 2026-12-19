#pragma once

#include "common/protocol.h"
#include "common/status.h"
#include "pal/shm_win.h"

#include <atomic>
#include <cstdint>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace winxnu::broker {

enum class MsgKind : std::uint16_t {
    Ping               = 1,
    RegisterProcess    = 2,
    UnregisterProcess  = 3,
    DuplicateHandleReq = 4,
    ListProcesses      = 5,
    RegisterDmgMount   = 6,
    UnregisterDmgMount = 7,
    ListDmgMounts      = 8,
};

struct ProcessInfo {
    std::uint32_t win_pid = 0;
    std::uint32_t guest_pid = 0;
    std::uint32_t parent_guest_pid = 0;
    std::uint32_t flags = 0;
    std::string name;
};

struct DmgMountInfo {
    std::uint32_t mount_id = 0;
    std::uint32_t owner_win_pid = 0;
    std::uint32_t flags = 0;
    std::string dmg_path;
    std::string volume_path;
};

struct RegisterProcessPayload {
    std::uint32_t win_pid = 0;
    std::uint32_t parent_guest_pid = 0;
    std::uint32_t flags = 0;
    std::uint32_t reserved = 0;
    char name[128]{};
};

struct RegisterProcessReply {
    std::int32_t status_code = 0;
    std::uint32_t guest_pid = 0;
};

struct UnregisterProcessPayload {
    std::uint32_t guest_pid = 0;
    std::uint32_t win_pid = 0;
};

struct DuplicateHandlePayload {
    std::uint32_t source_pid = 0;
    std::uint32_t target_pid = 0;
    std::uint64_t source_handle = 0;
    std::uint32_t desired_access = 0;
    std::uint32_t same_access = 1;
};

struct DuplicateHandleReply {
    std::int32_t status_code = 0;
    std::uint32_t reserved = 0;
    std::uint64_t duplicated_handle = 0;
};

struct RegisterDmgMountPayload {
    std::uint32_t owner_win_pid = 0;
    std::uint32_t flags = 0;
    char dmg_path[260]{};
    char volume_path[260]{};
};

struct RegisterDmgMountReply {
    std::int32_t status_code = 0;
    std::uint32_t mount_id = 0;
};

struct UnregisterDmgMountPayload {
    std::uint32_t mount_id = 0;
};

struct StatusReply {
    std::int32_t status_code = 0;
    std::uint32_t reserved = 0;
};

struct ProcessRecordWire {
    std::uint32_t win_pid = 0;
    std::uint32_t guest_pid = 0;
    std::uint32_t parent_guest_pid = 0;
    std::uint32_t flags = 0;
    char name[128]{};
};

struct DmgMountRecordWire {
    std::uint32_t mount_id = 0;
    std::uint32_t owner_win_pid = 0;
    std::uint32_t flags = 0;
    std::uint32_t reserved = 0;
    char dmg_path[260]{};
    char volume_path[260]{};
};

[[nodiscard]] std::string broker_pipe_name(std::string_view session_name);

class BrokerServer {
public:
    BrokerServer() = default;
    ~BrokerServer();

    BrokerServer(const BrokerServer&) = delete;
    BrokerServer& operator=(const BrokerServer&) = delete;

    // Creates the SHM arena and starts the Named Pipe server thread.
    [[nodiscard]] Status start(std::string_view session_name);

    // Stops the server loop and closes the SHM arena.
    void stop() noexcept;

    [[nodiscard]] bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    [[nodiscard]] const std::string& session_name() const noexcept { return session_name_; }
    [[nodiscard]] const std::string& pipe_name() const noexcept { return pipe_name_; }
    [[nodiscard]] pal::ShmArena& shm() noexcept { return shm_; }

private:
    void serve_loop();
    void handle_client(void* pipe_handle);
    void dispatch_message(void* pipe_handle,
                          const BrokerMsgHeader& req_hdr,
                          const std::vector<std::uint8_t>& payload);

    std::string session_name_;
    std::string pipe_name_;
    pal::ShmArena shm_;
    std::atomic<bool> running_{false};
    std::thread server_thread_;
};

} // namespace winxnu::broker
