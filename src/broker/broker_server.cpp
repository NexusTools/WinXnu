#include "broker/broker_server.h"

#include "common/log.h"
#include "pal/time_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <algorithm>
#include <cstring>

namespace winxnu::broker {
namespace {

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

bool read_exact(HANDLE pipe, void* buf, std::size_t len) noexcept {
    auto* dst = static_cast<std::uint8_t*>(buf);
    std::size_t total = 0;
    while (total < len) {
        DWORD read_now = 0;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(len - total, 65536));
        if (!ReadFile(pipe, dst + total, want, &read_now, nullptr) || read_now == 0) {
            return false;
        }
        total += read_now;
    }
    return true;
}

bool write_exact(HANDLE pipe, const void* buf, std::size_t len) noexcept {
    const auto* src = static_cast<const std::uint8_t*>(buf);
    std::size_t total = 0;
    while (total < len) {
        DWORD written = 0;
        const DWORD want = static_cast<DWORD>(std::min<std::size_t>(len - total, 65536));
        if (!WriteFile(pipe, src + total, want, &written, nullptr) || written == 0) {
            return false;
        }
        total += written;
    }
    return true;
}

bool send_reply(HANDLE pipe,
                std::uint16_t kind,
                std::uint32_t seq_id,
                const void* payload,
                std::uint32_t payload_size) noexcept {
    BrokerMsgHeader hdr{};
    hdr.magic = kProtocolMagic;
    hdr.version = kProtocolVersion;
    hdr.kind = kind;
    hdr.payload_size = payload_size;
    hdr.sequence_id = seq_id;
    if (!write_exact(pipe, &hdr, sizeof(hdr))) {
        return false;
    }
    if (payload_size > 0 && payload != nullptr) {
        return write_exact(pipe, payload, payload_size);
    }
    return true;
}

} // namespace

std::string broker_pipe_name(std::string_view session_name) {
    return std::string("\\\\.\\pipe\\winxnu-broker-") + std::string(session_name);
}

BrokerServer::~BrokerServer() {
    stop();
}

Status BrokerServer::start(std::string_view session_name) {
    if (running_.load(std::memory_order_acquire)) {
        return Status::Error(ErrorCode::AlreadyExists, "BrokerServer already running");
    }
    if (session_name.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "session_name must not be empty");
    }

    Status st = shm_.create(session_name);
    if (!st.ok()) {
        return st;
    }

    session_name_ = std::string(session_name);
    pipe_name_ = broker_pipe_name(session_name);
    running_.store(true, std::memory_order_release);

    server_thread_ = std::thread([this]() { serve_loop(); });
    WINXNU_LOG(LogChannel::Info, "BrokerServer started on %s", pipe_name_.c_str());
    return Status::Ok();
}

void BrokerServer::stop() noexcept {
    if (!running_.exchange(false, std::memory_order_acq_rel)) {
        return;
    }

    // Wake the blocking ConnectNamedPipe call with a dummy connection.
    const std::wstring wpipe = utf8_to_wide(pipe_name_);
    HANDLE wake = CreateFileW(
        wpipe.c_str(),
        GENERIC_READ | GENERIC_WRITE,
        0,
        nullptr,
        OPEN_EXISTING,
        0,
        nullptr);
    if (wake != INVALID_HANDLE_VALUE) {
        CloseHandle(wake);
    }

    if (server_thread_.joinable()) {
        server_thread_.join();
    }
    shm_.close();
    WINXNU_LOG(LogChannel::Info, "BrokerServer stopped (%s)", pipe_name_.c_str());
}

void BrokerServer::serve_loop() {
    const std::wstring wpipe = utf8_to_wide(pipe_name_);
    while (running_.load(std::memory_order_acquire)) {
        HANDLE pipe = CreateNamedPipeW(
            wpipe.c_str(),
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT,
            PIPE_UNLIMITED_INSTANCES,
            64 * 1024,
            64 * 1024,
            0,
            nullptr);
        if (pipe == INVALID_HANDLE_VALUE) {
            Sleep(10);
            continue;
        }

        const BOOL connected = ConnectNamedPipe(pipe, nullptr) || GetLastError() == ERROR_PIPE_CONNECTED;
        if (!connected || !running_.load(std::memory_order_acquire)) {
            CloseHandle(pipe);
            continue;
        }

        handle_client(pipe);
        FlushFileBuffers(pipe);
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
    }
}

void BrokerServer::handle_client(void* pipe_void) {
    HANDLE pipe = static_cast<HANDLE>(pipe_void);
    std::vector<std::uint8_t> payload;

    while (running_.load(std::memory_order_acquire)) {
        BrokerMsgHeader hdr{};
        if (!read_exact(pipe, &hdr, sizeof(hdr))) {
            break;
        }
        if (hdr.magic != kProtocolMagic || hdr.version != kProtocolVersion) {
            break;
        }
        if (hdr.payload_size > 16u * 1024u * 1024u) {
            break;
        }
        payload.resize(hdr.payload_size);
        if (hdr.payload_size > 0 && !read_exact(pipe, payload.data(), hdr.payload_size)) {
            break;
        }
        dispatch_message(pipe, hdr, payload);
    }
}

void BrokerServer::dispatch_message(void* pipe_void,
                                    const BrokerMsgHeader& req_hdr,
                                    const std::vector<std::uint8_t>& payload) {
    HANDLE pipe = static_cast<HANDLE>(pipe_void);
    pal::ShmHeader* shm_hdr = shm_.header();
    const auto kind = static_cast<MsgKind>(req_hdr.kind);

    switch (kind) {
        case MsgKind::Ping: {
            StatusReply reply{0, 0};
            send_reply(pipe, req_hdr.kind, req_hdr.sequence_id, &reply, sizeof(reply));
            break;
        }

        case MsgKind::RegisterProcess: {
            RegisterProcessReply reply{-1, 0};
            if (payload.size() == sizeof(RegisterProcessPayload) && shm_hdr != nullptr) {
                RegisterProcessPayload req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                for (std::size_t i = 0; i < pal::kShmMaxProcs; ++i) {
                    std::uint32_t expected = 0;
                    if (shm_hdr->procs[i].state.compare_exchange_strong(
                            expected, 1, std::memory_order_acq_rel)) {
                        const std::uint32_t gpid = shm_hdr->next_guest_pid.fetch_add(1, std::memory_order_relaxed);
                        shm_hdr->procs[i].win_pid = req.win_pid;
                        shm_hdr->procs[i].guest_pid = gpid;
                        shm_hdr->procs[i].parent_guest_pid = req.parent_guest_pid;
                        shm_hdr->procs[i].flags = req.flags;
                        shm_hdr->procs[i].start_time_ns = pal::mach_absolute_time_ns();
                        std::memcpy(shm_hdr->procs[i].name, req.name, sizeof(shm_hdr->procs[i].name));
                        shm_hdr->procs[i].name[sizeof(shm_hdr->procs[i].name) - 1] = '\0';
                        reply.status_code = 0;
                        reply.guest_pid = gpid;
                        break;
                    }
                }
            }
            send_reply(pipe, req_hdr.kind, req_hdr.sequence_id, &reply, sizeof(reply));
            break;
        }

        case MsgKind::UnregisterProcess: {
            StatusReply reply{-1, 0};
            if (payload.size() == sizeof(UnregisterProcessPayload) && shm_hdr != nullptr) {
                UnregisterProcessPayload req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                for (std::size_t i = 0; i < pal::kShmMaxProcs; ++i) {
                    if (shm_hdr->procs[i].state.load(std::memory_order_acquire) != 0 &&
                        (shm_hdr->procs[i].guest_pid == req.guest_pid ||
                         (req.win_pid != 0 && shm_hdr->procs[i].win_pid == req.win_pid))) {
                        shm_hdr->procs[i].state.store(0, std::memory_order_release);
                        reply.status_code = 0;
                        break;
                    }
                }
            }
            send_reply(pipe, req_hdr.kind, req_hdr.sequence_id, &reply, sizeof(reply));
            break;
        }

        case MsgKind::DuplicateHandleReq: {
            DuplicateHandleReply reply{-1, 0, 0};
            if (payload.size() == sizeof(DuplicateHandlePayload)) {
                DuplicateHandlePayload req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                HANDLE src_proc = OpenProcess(PROCESS_DUP_HANDLE, FALSE, req.source_pid);
                HANDLE dst_proc = OpenProcess(PROCESS_DUP_HANDLE, FALSE, req.target_pid);
                if (src_proc != nullptr && dst_proc != nullptr) {
                    HANDLE dup = nullptr;
                    const DWORD opts = req.same_access != 0 ? DUPLICATE_SAME_ACCESS : 0;
                    if (DuplicateHandle(
                            src_proc,
                            reinterpret_cast<HANDLE>(static_cast<std::uintptr_t>(req.source_handle)),
                            dst_proc,
                            &dup,
                            req.desired_access,
                            FALSE,
                            opts)) {
                        reply.status_code = 0;
                        reply.duplicated_handle = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(dup));
                    }
                }
                if (src_proc) CloseHandle(src_proc);
                if (dst_proc) CloseHandle(dst_proc);
            }
            send_reply(pipe, req_hdr.kind, req_hdr.sequence_id, &reply, sizeof(reply));
            break;
        }

        case MsgKind::ListProcesses: {
            std::vector<ProcessRecordWire> records;
            if (shm_hdr != nullptr) {
                for (std::size_t i = 0; i < pal::kShmMaxProcs; ++i) {
                    if (shm_hdr->procs[i].state.load(std::memory_order_acquire) != 0) {
                        ProcessRecordWire rec{};
                        rec.win_pid = shm_hdr->procs[i].win_pid;
                        rec.guest_pid = shm_hdr->procs[i].guest_pid;
                        rec.parent_guest_pid = shm_hdr->procs[i].parent_guest_pid;
                        rec.flags = shm_hdr->procs[i].flags;
                        std::memcpy(rec.name, shm_hdr->procs[i].name, sizeof(rec.name));
                        records.push_back(rec);
                    }
                }
            }
            const std::uint32_t bytes = static_cast<std::uint32_t>(records.size() * sizeof(ProcessRecordWire));
            send_reply(pipe, req_hdr.kind, req_hdr.sequence_id,
                       records.empty() ? nullptr : records.data(), bytes);
            break;
        }

        case MsgKind::RegisterDmgMount: {
            RegisterDmgMountReply reply{-1, 0};
            if (payload.size() == sizeof(RegisterDmgMountPayload) && shm_hdr != nullptr) {
                RegisterDmgMountPayload req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                for (std::size_t i = 0; i < pal::kShmMaxDmgMounts; ++i) {
                    std::uint32_t expected = 0;
                    if (shm_hdr->dmg_mounts[i].state.compare_exchange_strong(
                            expected, 1, std::memory_order_acq_rel)) {
                        const std::uint32_t mid = shm_hdr->next_mount_id.fetch_add(1, std::memory_order_relaxed);
                        shm_hdr->dmg_mounts[i].mount_id = mid;
                        shm_hdr->dmg_mounts[i].owner_win_pid = req.owner_win_pid;
                        shm_hdr->dmg_mounts[i].flags = req.flags;
                        std::memcpy(shm_hdr->dmg_mounts[i].dmg_path, req.dmg_path, sizeof(shm_hdr->dmg_mounts[i].dmg_path));
                        shm_hdr->dmg_mounts[i].dmg_path[sizeof(shm_hdr->dmg_mounts[i].dmg_path) - 1] = '\0';
                        std::memcpy(shm_hdr->dmg_mounts[i].volume_path, req.volume_path, sizeof(shm_hdr->dmg_mounts[i].volume_path));
                        shm_hdr->dmg_mounts[i].volume_path[sizeof(shm_hdr->dmg_mounts[i].volume_path) - 1] = '\0';
                        reply.status_code = 0;
                        reply.mount_id = mid;
                        break;
                    }
                }
            }
            send_reply(pipe, req_hdr.kind, req_hdr.sequence_id, &reply, sizeof(reply));
            break;
        }

        case MsgKind::UnregisterDmgMount: {
            StatusReply reply{-1, 0};
            if (payload.size() == sizeof(UnregisterDmgMountPayload) && shm_hdr != nullptr) {
                UnregisterDmgMountPayload req{};
                std::memcpy(&req, payload.data(), sizeof(req));
                for (std::size_t i = 0; i < pal::kShmMaxDmgMounts; ++i) {
                    if (shm_hdr->dmg_mounts[i].state.load(std::memory_order_acquire) != 0 &&
                        shm_hdr->dmg_mounts[i].mount_id == req.mount_id) {
                        shm_hdr->dmg_mounts[i].state.store(0, std::memory_order_release);
                        reply.status_code = 0;
                        break;
                    }
                }
            }
            send_reply(pipe, req_hdr.kind, req_hdr.sequence_id, &reply, sizeof(reply));
            break;
        }

        case MsgKind::ListDmgMounts: {
            std::vector<DmgMountRecordWire> records;
            if (shm_hdr != nullptr) {
                for (std::size_t i = 0; i < pal::kShmMaxDmgMounts; ++i) {
                    if (shm_hdr->dmg_mounts[i].state.load(std::memory_order_acquire) != 0) {
                        DmgMountRecordWire rec{};
                        rec.mount_id = shm_hdr->dmg_mounts[i].mount_id;
                        rec.owner_win_pid = shm_hdr->dmg_mounts[i].owner_win_pid;
                        rec.flags = shm_hdr->dmg_mounts[i].flags;
                        std::memcpy(rec.dmg_path, shm_hdr->dmg_mounts[i].dmg_path, sizeof(rec.dmg_path));
                        std::memcpy(rec.volume_path, shm_hdr->dmg_mounts[i].volume_path, sizeof(rec.volume_path));
                        records.push_back(rec);
                    }
                }
            }
            const std::uint32_t bytes = static_cast<std::uint32_t>(records.size() * sizeof(DmgMountRecordWire));
            send_reply(pipe, req_hdr.kind, req_hdr.sequence_id,
                       records.empty() ? nullptr : records.data(), bytes);
            break;
        }

        default: {
            StatusReply reply{-1, 0};
            send_reply(pipe, req_hdr.kind, req_hdr.sequence_id, &reply, sizeof(reply));
            break;
        }
    }
}

} // namespace winxnu::broker
