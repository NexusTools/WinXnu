#include "broker/broker_client.h"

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

} // namespace

BrokerClient::~BrokerClient() {
    disconnect();
}

Status BrokerClient::connect(std::string_view session_name, std::uint32_t timeout_ms) {
    disconnect();
    if (session_name.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "session_name must not be empty");
    }

    const std::string pipe_name = broker_pipe_name(session_name);
    const std::wstring wpipe = utf8_to_wide(pipe_name);
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;

    for (;;) {
        HANDLE h = CreateFileW(
            wpipe.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            pipe_ = h;
            session_name_ = std::string(session_name);
            return Status::Ok();
        }

        const DWORD err = GetLastError();
        if (GetTickCount64() >= deadline) {
            return Status::Error(ErrorCode::Timeout, "Timed out connecting to broker pipe", err);
        }
        if (err == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(wpipe.c_str(), 100);
        } else {
            Sleep(25);
        }
    }
}

void BrokerClient::disconnect() noexcept {
    if (pipe_ != nullptr) {
        CloseHandle(static_cast<HANDLE>(pipe_));
        pipe_ = nullptr;
    }
    session_name_.clear();
}

Result<std::vector<std::uint8_t>> BrokerClient::transact(MsgKind kind,
                                                         const void* payload,
                                                         std::uint32_t payload_size) {
    if (pipe_ == nullptr) {
        return Status::Error(ErrorCode::InvalidArgument, "BrokerClient not connected");
    }
    HANDLE pipe = static_cast<HANDLE>(pipe_);

    BrokerMsgHeader req{};
    req.magic = kProtocolMagic;
    req.version = kProtocolVersion;
    req.kind = static_cast<std::uint16_t>(kind);
    req.payload_size = payload_size;
    req.sequence_id = next_seq_++;

    if (!write_exact(pipe, &req, sizeof(req)) ||
        (payload_size > 0 && payload != nullptr && !write_exact(pipe, payload, payload_size))) {
        return Status::Error(ErrorCode::IoError, "Failed to send broker request", GetLastError());
    }

    BrokerMsgHeader resp{};
    if (!read_exact(pipe, &resp, sizeof(resp))) {
        return Status::Error(ErrorCode::IoError, "Failed to read broker response header", GetLastError());
    }
    if (resp.magic != kProtocolMagic || resp.version != kProtocolVersion) {
        return Status::Error(ErrorCode::ProtocolError, "Invalid broker response header");
    }

    std::vector<std::uint8_t> out(resp.payload_size);
    if (resp.payload_size > 0 && !read_exact(pipe, out.data(), resp.payload_size)) {
        return Status::Error(ErrorCode::IoError, "Failed to read broker response payload", GetLastError());
    }
    return out;
}

Status BrokerClient::ping() {
    auto res = transact(MsgKind::Ping, nullptr, 0);
    if (!res.ok()) {
        return res.status();
    }
    if (res->size() < sizeof(StatusReply)) {
        return Status::Error(ErrorCode::ProtocolError, "Short Ping reply");
    }
    StatusReply reply{};
    std::memcpy(&reply, res->data(), sizeof(reply));
    return reply.status_code == 0 ? Status::Ok() : Status::Error(ErrorCode::InternalError, "Ping rejected");
}

Result<std::uint32_t> BrokerClient::register_process(std::uint32_t win_pid,
                                                     std::uint32_t parent_guest_pid,
                                                     std::uint32_t flags,
                                                     std::string_view name) {
    RegisterProcessPayload req{};
    req.win_pid = win_pid;
    req.parent_guest_pid = parent_guest_pid;
    req.flags = flags;
    const std::size_t n = std::min(name.size(), sizeof(req.name) - 1);
    std::memcpy(req.name, name.data(), n);
    req.name[n] = '\0';

    auto res = transact(MsgKind::RegisterProcess, &req, sizeof(req));
    if (!res.ok()) {
        return res.status();
    }
    if (res->size() < sizeof(RegisterProcessReply)) {
        return Status::Error(ErrorCode::ProtocolError, "Short RegisterProcess reply");
    }
    RegisterProcessReply reply{};
    std::memcpy(&reply, res->data(), sizeof(reply));
    if (reply.status_code != 0) {
        return Status::Error(ErrorCode::InternalError, "RegisterProcess failed");
    }
    return reply.guest_pid;
}

Status BrokerClient::unregister_process(std::uint32_t guest_pid, std::uint32_t win_pid) {
    UnregisterProcessPayload req{guest_pid, win_pid};
    auto res = transact(MsgKind::UnregisterProcess, &req, sizeof(req));
    if (!res.ok()) {
        return res.status();
    }
    if (res->size() < sizeof(StatusReply)) {
        return Status::Error(ErrorCode::ProtocolError, "Short UnregisterProcess reply");
    }
    StatusReply reply{};
    std::memcpy(&reply, res->data(), sizeof(reply));
    return reply.status_code == 0 ? Status::Ok() : Status::Error(ErrorCode::NotFound, "Process not found");
}

Result<std::uint64_t> BrokerClient::duplicate_handle(std::uint32_t source_pid,
                                                     std::uint32_t target_pid,
                                                     std::uint64_t source_handle,
                                                     std::uint32_t desired_access,
                                                     bool same_access) {
    DuplicateHandlePayload req{};
    req.source_pid = source_pid;
    req.target_pid = target_pid;
    req.source_handle = source_handle;
    req.desired_access = desired_access;
    req.same_access = same_access ? 1u : 0u;

    auto res = transact(MsgKind::DuplicateHandleReq, &req, sizeof(req));
    if (!res.ok()) {
        return res.status();
    }
    if (res->size() < sizeof(DuplicateHandleReply)) {
        return Status::Error(ErrorCode::ProtocolError, "Short DuplicateHandleReq reply");
    }
    DuplicateHandleReply reply{};
    std::memcpy(&reply, res->data(), sizeof(reply));
    if (reply.status_code != 0) {
        return Status::Error(ErrorCode::OsError, "Broker DuplicateHandle failed");
    }
    return reply.duplicated_handle;
}

Result<std::vector<ProcessInfo>> BrokerClient::list_processes() {
    auto res = transact(MsgKind::ListProcesses, nullptr, 0);
    if (!res.ok()) {
        return res.status();
    }
    if ((res->size() % sizeof(ProcessRecordWire)) != 0) {
        return Status::Error(ErrorCode::ProtocolError, "Misaligned ListProcesses reply");
    }
    const std::size_t count = res->size() / sizeof(ProcessRecordWire);
    std::vector<ProcessInfo> out;
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        ProcessRecordWire rec{};
        std::memcpy(&rec, res->data() + i * sizeof(ProcessRecordWire), sizeof(rec));
        rec.name[sizeof(rec.name) - 1] = '\0';
        out.push_back(ProcessInfo{rec.win_pid, rec.guest_pid, rec.parent_guest_pid, rec.flags, rec.name});
    }
    return out;
}

Result<std::uint32_t> BrokerClient::register_dmg_mount(std::uint32_t owner_win_pid,
                                                       std::uint32_t flags,
                                                       std::string_view dmg_path,
                                                       std::string_view volume_path) {
    RegisterDmgMountPayload req{};
    req.owner_win_pid = owner_win_pid;
    req.flags = flags;
    const std::size_t dn = std::min(dmg_path.size(), sizeof(req.dmg_path) - 1);
    std::memcpy(req.dmg_path, dmg_path.data(), dn);
    req.dmg_path[dn] = '\0';
    const std::size_t vn = std::min(volume_path.size(), sizeof(req.volume_path) - 1);
    std::memcpy(req.volume_path, volume_path.data(), vn);
    req.volume_path[vn] = '\0';

    auto res = transact(MsgKind::RegisterDmgMount, &req, sizeof(req));
    if (!res.ok()) {
        return res.status();
    }
    if (res->size() < sizeof(RegisterDmgMountReply)) {
        return Status::Error(ErrorCode::ProtocolError, "Short RegisterDmgMount reply");
    }
    RegisterDmgMountReply reply{};
    std::memcpy(&reply, res->data(), sizeof(reply));
    if (reply.status_code != 0) {
        return Status::Error(ErrorCode::InternalError, "RegisterDmgMount failed");
    }
    return reply.mount_id;
}

Status BrokerClient::unregister_dmg_mount(std::uint32_t mount_id) {
    UnregisterDmgMountPayload req{mount_id};
    auto res = transact(MsgKind::UnregisterDmgMount, &req, sizeof(req));
    if (!res.ok()) {
        return res.status();
    }
    if (res->size() < sizeof(StatusReply)) {
        return Status::Error(ErrorCode::ProtocolError, "Short UnregisterDmgMount reply");
    }
    StatusReply reply{};
    std::memcpy(&reply, res->data(), sizeof(reply));
    return reply.status_code == 0 ? Status::Ok() : Status::Error(ErrorCode::NotFound, "DMG mount not found");
}

Result<std::vector<DmgMountInfo>> BrokerClient::list_dmg_mounts() {
    auto res = transact(MsgKind::ListDmgMounts, nullptr, 0);
    if (!res.ok()) {
        return res.status();
    }
    if ((res->size() % sizeof(DmgMountRecordWire)) != 0) {
        return Status::Error(ErrorCode::ProtocolError, "Misaligned ListDmgMounts reply");
    }
    const std::size_t count = res->size() / sizeof(DmgMountRecordWire);
    std::vector<DmgMountInfo> out;
    out.reserve(count);
    for (std::size_t i = 0; i < count; ++i) {
        DmgMountRecordWire rec{};
        std::memcpy(&rec, res->data() + i * sizeof(DmgMountRecordWire), sizeof(rec));
        rec.dmg_path[sizeof(rec.dmg_path) - 1] = '\0';
        rec.volume_path[sizeof(rec.volume_path) - 1] = '\0';
        out.push_back(DmgMountInfo{rec.mount_id, rec.owner_win_pid, rec.flags, rec.dmg_path, rec.volume_path});
    }
    return out;
}

} // namespace winxnu::broker
