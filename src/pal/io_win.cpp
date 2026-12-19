#include "pal/io_win.h"

#include "common/log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <afunix.h>
#include <windows.h>

#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace winxnu::pal {

namespace {

constexpr ULONG_PTR kKeyUser     = 1;
constexpr ULONG_PTR kKeyTimer    = 2;
constexpr ULONG_PTR kKeyProcExit = 3;
constexpr ULONG_PTR kKeyVnode    = 4;
constexpr ULONG_PTR kKeySocket   = 5;
constexpr ULONG_PTR kKeyWake     = 6;

std::wstring utf8_to_wide(std::string_view utf8) {
    if (utf8.empty()) {
        return {};
    }
    const int needed = MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    if (needed <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(needed), L'\0');
    MultiByteToWideChar(
        CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), needed);
    return out;
}

std::once_flag g_wsa_once;
Status g_wsa_status = Status::Ok();

struct TimerEntry {
    void* owner = nullptr;
    std::uint64_t id = 0;
    std::uint64_t userdata = 0;
    HANDLE timer = nullptr;
    HANDLE wait_handle = nullptr;
};

struct ProcEntry {
    void* owner = nullptr;
    std::uint64_t id = 0;
    std::uint64_t userdata = 0;
    HANDLE proc_handle = nullptr;
    HANDLE wait_handle = nullptr;
    std::atomic<bool> fired{false};
};

struct VnodeEntry {
    OVERLAPPED ov{};
    std::uint64_t id = 0;
    std::uint64_t userdata = 0;
    HANDLE dir_handle = INVALID_HANDLE_VALUE;
    bool recursive = false;
    DWORD notify_filter = 0;
    std::vector<BYTE> buffer;
    std::atomic<bool> cancelled{false};
};

struct SocketEntry {
    std::uint64_t id = 0;
    std::uint64_t userdata = 0;
    SOCKET sock = INVALID_SOCKET;
    SocketInterest interest = SocketInterest::None;
};

} // namespace

Status ensure_winsock_initialized() {
    std::call_once(g_wsa_once, []() {
        WSADATA wsa{};
        const int rc = WSAStartup(MAKEWORD(2, 2), &wsa);
        if (rc != 0) {
            g_wsa_status = Status::Error(
                ErrorCode::OsError, "WSAStartup failed", static_cast<std::uint32_t>(rc));
        }
    });
    return g_wsa_status;
}

struct EventLoop::Impl {
    HANDLE iocp = nullptr;
    std::atomic<std::uint64_t> next_id{1};

    std::mutex mu;
    std::function<void()> external_wake;
    std::unordered_map<std::uint64_t, std::unique_ptr<TimerEntry>> timers;
    std::unordered_map<std::uint64_t, std::unique_ptr<ProcEntry>> procs;
    std::unordered_map<std::uint64_t, std::unique_ptr<VnodeEntry>> vnodes;
    std::unordered_map<LPOVERLAPPED, std::unique_ptr<VnodeEntry>> retiring_vnodes;
    std::unordered_map<std::uint64_t, SocketEntry> sockets;

    std::atomic<bool> sock_thread_stop{false};
    std::thread sock_thread;

    void post_item(ULONG_PTR key, EventItem* item) const noexcept {
        if (iocp == nullptr) {
            delete item;
            return;
        }
        if (!PostQueuedCompletionStatus(iocp, 0, key, reinterpret_cast<LPOVERLAPPED>(item))) {
            delete item;
        }
    }

    static VOID CALLBACK timer_callback(PVOID param, BOOLEAN /*timer_or_wait_fired*/) {
        auto* entry = static_cast<TimerEntry*>(param);
        if (entry == nullptr || entry->owner == nullptr) {
            return;
        }
        auto* item = new EventItem{};
        item->kind = EventKind::Timer;
        item->id = entry->id;
        item->userdata = entry->userdata;
        static_cast<Impl*>(entry->owner)->post_item(kKeyTimer, item);
    }

    static VOID CALLBACK proc_callback(PVOID param, BOOLEAN /*timer_or_wait_fired*/) {
        auto* entry = static_cast<ProcEntry*>(param);
        if (entry == nullptr || entry->owner == nullptr) {
            return;
        }
        bool expected = false;
        if (!entry->fired.compare_exchange_strong(expected, true)) {
            return;
        }
        DWORD exit_code = 0;
        if (entry->proc_handle != nullptr) {
            GetExitCodeProcess(entry->proc_handle, &exit_code);
        }
        auto* item = new EventItem{};
        item->kind = EventKind::ProcExit;
        item->id = entry->id;
        item->userdata = entry->userdata;
        item->status = static_cast<std::uint32_t>(exit_code);
        static_cast<Impl*>(entry->owner)->post_item(kKeyProcExit, item);
    }

    void rearm_vnode(VnodeEntry* entry) noexcept {
        if (entry == nullptr || entry->cancelled.load(std::memory_order_relaxed)) {
            return;
        }
        std::memset(&entry->ov, 0, sizeof(entry->ov));
        ReadDirectoryChangesW(
            entry->dir_handle,
            entry->buffer.data(),
            static_cast<DWORD>(entry->buffer.size()),
            entry->recursive ? TRUE : FALSE,
            entry->notify_filter,
            nullptr,
            &entry->ov,
            nullptr);
    }

    void socket_watcher_loop() {
        std::vector<WSAPOLLFD> pollfds;
        std::vector<SocketEntry> snapshot;

        while (!sock_thread_stop.load(std::memory_order_relaxed)) {
            pollfds.clear();
            snapshot.clear();
            {
                std::lock_guard<std::mutex> lock(mu);
                for (const auto& kv : sockets) {
                    const SocketEntry& e = kv.second;
                    WSAPOLLFD pfd{};
                    pfd.fd = e.sock;
                    if (has_interest(e.interest, SocketInterest::Read)) {
                        pfd.events |= POLLRDNORM;
                    }
                    if (has_interest(e.interest, SocketInterest::Write)) {
                        pfd.events |= POLLWRNORM;
                    }
                    pollfds.push_back(pfd);
                    snapshot.push_back(e);
                }
            }

            if (pollfds.empty()) {
                Sleep(10);
                continue;
            }

            const int rc = WSAPoll(pollfds.data(), static_cast<ULONG>(pollfds.size()), 15);
            if (rc <= 0) {
                continue;
            }

            for (std::size_t i = 0; i < pollfds.size(); ++i) {
                const SHORT rev = pollfds[i].revents;
                if (rev == 0) {
                    continue;
                }
                std::uint32_t ready_flags = 0;
                if ((rev & (POLLRDNORM | POLLIN | POLLHUP)) != 0) {
                    ready_flags |= static_cast<std::uint32_t>(SocketInterest::Read);
                }
                if ((rev & (POLLWRNORM | POLLOUT)) != 0) {
                    ready_flags |= static_cast<std::uint32_t>(SocketInterest::Write);
                }
                if ((rev & (POLLERR | POLLNVAL)) != 0) {
                    ready_flags |= static_cast<std::uint32_t>(SocketInterest::Error);
                }
                auto* item = new EventItem{};
                item->kind = EventKind::Socket;
                item->id = snapshot[i].id;
                item->userdata = snapshot[i].userdata;
                item->flags = ready_flags;
                post_item(kKeySocket, item);
            }
        }
    }

    void ensure_socket_thread_started() {
        if (!sock_thread.joinable()) {
            sock_thread_stop.store(false, std::memory_order_relaxed);
            sock_thread = std::thread([this]() { socket_watcher_loop(); });
        }
    }
};

EventLoop::EventLoop() : impl_(std::make_unique<Impl>()) {}

EventLoop::~EventLoop() {
    shutdown();
}

Status EventLoop::init() {
    if (impl_->iocp != nullptr) {
        return Status::Ok();
    }
    HANDLE h = CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 0);
    if (h == nullptr) {
        return Status::Error(ErrorCode::OsError, "CreateIoCompletionPort failed", GetLastError());
    }
    impl_->iocp = h;
    WINXNU_LOG(LogChannel::Info, "EventLoop IOCP created");
    return Status::Ok();
}

void EventLoop::shutdown() {
    if (impl_ == nullptr) {
        return;
    }

    impl_->sock_thread_stop.store(true, std::memory_order_relaxed);
    if (impl_->sock_thread.joinable()) {
        impl_->sock_thread.join();
    }

    std::unordered_map<std::uint64_t, std::unique_ptr<TimerEntry>> timers;
    std::unordered_map<std::uint64_t, std::unique_ptr<ProcEntry>> procs;
    std::unordered_map<std::uint64_t, std::unique_ptr<VnodeEntry>> vnodes;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        timers.swap(impl_->timers);
        procs.swap(impl_->procs);
        vnodes.swap(impl_->vnodes);
        impl_->sockets.clear();
    }

    for (auto& kv : timers) {
        if (kv.second->wait_handle != nullptr) {
            UnregisterWaitEx(kv.second->wait_handle, INVALID_HANDLE_VALUE);
        }
        if (kv.second->timer != nullptr) {
            CloseHandle(kv.second->timer);
        }
    }
    for (auto& kv : procs) {
        if (kv.second->wait_handle != nullptr) {
            UnregisterWaitEx(kv.second->wait_handle, INVALID_HANDLE_VALUE);
        }
    }
    for (auto& kv : vnodes) {
        kv.second->cancelled.store(true, std::memory_order_relaxed);
        if (kv.second->dir_handle != INVALID_HANDLE_VALUE) {
            CancelIoEx(kv.second->dir_handle, &kv.second->ov);
            CloseHandle(kv.second->dir_handle);
        }
    }

    if (impl_->iocp != nullptr) {
        CloseHandle(impl_->iocp);
        impl_->iocp = nullptr;
    }

    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->retiring_vnodes.clear();
    }
}

bool EventLoop::is_open() const noexcept {
    return impl_ != nullptr && impl_->iocp != nullptr;
}

void EventLoop::set_external_wake(std::function<void()> hook) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    impl_->external_wake = std::move(hook);
}

void EventLoop::wake() {
    if (!is_open()) {
        return;
    }
    PostQueuedCompletionStatus(impl_->iocp, 0, kKeyWake, nullptr);
    std::function<void()> hook;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        hook = impl_->external_wake;
    }
    if (hook) {
        hook();
    }
}

Status EventLoop::post_user(std::uint64_t id, std::uint64_t userdata, std::uint32_t flags) {
    if (!is_open()) {
        return Status::Error(ErrorCode::InternalError, "EventLoop is not initialized");
    }
    auto* item = new EventItem{};
    item->kind = EventKind::User;
    item->id = id;
    item->userdata = userdata;
    item->flags = flags;
    if (!PostQueuedCompletionStatus(impl_->iocp, 0, kKeyUser, reinterpret_cast<LPOVERLAPPED>(item))) {
        const DWORD err = GetLastError();
        delete item;
        return Status::Error(ErrorCode::OsError, "PostQueuedCompletionStatus failed", err);
    }
    return Status::Ok();
}

Result<std::uint64_t> EventLoop::add_timer(std::uint64_t delay_ns,
                                           std::uint64_t interval_ns,
                                           std::uint64_t userdata) {
    if (!is_open()) {
        return Status::Error(ErrorCode::InternalError, "EventLoop is not initialized");
    }
    HANDLE timer = CreateWaitableTimerExW(
        nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (timer == nullptr) {
        timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
        if (timer == nullptr) {
            return Status::Error(ErrorCode::OsError, "CreateWaitableTimerW failed", GetLastError());
        }
    }

    auto entry = std::make_unique<TimerEntry>();
    entry->owner = impl_.get();
    entry->id = impl_->next_id.fetch_add(1, std::memory_order_relaxed);
    entry->userdata = userdata;
    entry->timer = timer;

    LARGE_INTEGER due{};
    // Relative due time in negative 100-nanosecond intervals.
    const std::int64_t delay_100ns = static_cast<std::int64_t>(delay_ns / 100u);
    due.QuadPart = (delay_100ns > 0) ? -delay_100ns : -1;
    const LONG period_ms = static_cast<LONG>(interval_ns / 1000000u);

    if (!SetWaitableTimer(timer, &due, period_ms, nullptr, nullptr, FALSE)) {
        const DWORD err = GetLastError();
        CloseHandle(timer);
        return Status::Error(ErrorCode::OsError, "SetWaitableTimer failed", err);
    }

    ULONG flags = (period_ms == 0) ? WT_EXECUTEONLYONCE : WT_EXECUTEDEFAULT;
    if (!RegisterWaitForSingleObject(&entry->wait_handle, timer, &Impl::timer_callback,
                                     entry.get(), INFINITE, flags)) {
        const DWORD err = GetLastError();
        CloseHandle(timer);
        return Status::Error(ErrorCode::OsError, "RegisterWaitForSingleObject(timer) failed", err);
    }

    const std::uint64_t id = entry->id;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->timers.emplace(id, std::move(entry));
    }
    return id;
}

Status EventLoop::cancel_timer(std::uint64_t id) {
    std::unique_ptr<TimerEntry> entry;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        auto it = impl_->timers.find(id);
        if (it == impl_->timers.end()) {
            return Status::Error(ErrorCode::NotFound, "Timer id not found");
        }
        entry = std::move(it->second);
        impl_->timers.erase(it);
    }
    if (entry->wait_handle != nullptr) {
        UnregisterWaitEx(entry->wait_handle, INVALID_HANDLE_VALUE);
    }
    if (entry->timer != nullptr) {
        CancelWaitableTimer(entry->timer);
        CloseHandle(entry->timer);
    }
    return Status::Ok();
}

Result<std::uint64_t> EventLoop::watch_process_exit(void* process_handle, std::uint64_t userdata) {
    if (!is_open()) {
        return Status::Error(ErrorCode::InternalError, "EventLoop is not initialized");
    }
    if (process_handle == nullptr || process_handle == INVALID_HANDLE_VALUE) {
        return Status::Error(ErrorCode::InvalidArgument, "Invalid process handle");
    }

    auto entry = std::make_unique<ProcEntry>();
    entry->owner = impl_.get();
    entry->id = impl_->next_id.fetch_add(1, std::memory_order_relaxed);
    entry->userdata = userdata;
    entry->proc_handle = static_cast<HANDLE>(process_handle);

    if (!RegisterWaitForSingleObject(&entry->wait_handle, entry->proc_handle,
                                     &Impl::proc_callback, entry.get(),
                                     INFINITE, WT_EXECUTEONLYONCE)) {
        return Status::Error(ErrorCode::OsError, "RegisterWaitForSingleObject(proc) failed", GetLastError());
    }

    const std::uint64_t id = entry->id;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->procs.emplace(id, std::move(entry));
    }
    return id;
}

Status EventLoop::cancel_process_watch(std::uint64_t id) {
    std::unique_ptr<ProcEntry> entry;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        auto it = impl_->procs.find(id);
        if (it == impl_->procs.end()) {
            return Status::Error(ErrorCode::NotFound, "Process watch id not found");
        }
        entry = std::move(it->second);
        impl_->procs.erase(it);
    }
    if (entry->wait_handle != nullptr) {
        UnregisterWaitEx(entry->wait_handle, INVALID_HANDLE_VALUE);
    }
    return Status::Ok();
}

Result<std::uint64_t> EventLoop::watch_directory(std::string_view utf8_dir_path,
                                                 bool recursive,
                                                 std::uint32_t notify_filter,
                                                 std::uint64_t userdata) {
    if (!is_open()) {
        return Status::Error(ErrorCode::InternalError, "EventLoop is not initialized");
    }
    if (utf8_dir_path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "Directory path must not be empty");
    }

    const std::wstring wdir = utf8_to_wide(utf8_dir_path);
    HANDLE dir = CreateFileW(
        wdir.c_str(),
        FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED,
        nullptr);
    if (dir == INVALID_HANDLE_VALUE) {
        return Status::Error(ErrorCode::OsError, "CreateFileW(dir) failed", GetLastError());
    }

    if (CreateIoCompletionPort(dir, impl_->iocp, kKeyVnode, 0) == nullptr) {
        const DWORD err = GetLastError();
        CloseHandle(dir);
        return Status::Error(ErrorCode::OsError, "CreateIoCompletionPort(dir) failed", err);
    }

    auto entry = std::make_unique<VnodeEntry>();
    entry->id = impl_->next_id.fetch_add(1, std::memory_order_relaxed);
    entry->userdata = userdata;
    entry->dir_handle = dir;
    entry->recursive = recursive;
    entry->notify_filter = (notify_filter != 0u)
        ? notify_filter
        : (FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
           FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE);
    entry->buffer.resize(4096);

    const BOOL ok = ReadDirectoryChangesW(
        entry->dir_handle,
        entry->buffer.data(),
        static_cast<DWORD>(entry->buffer.size()),
        entry->recursive ? TRUE : FALSE,
        entry->notify_filter,
        nullptr,
        &entry->ov,
        nullptr);
    if (!ok) {
        const DWORD err = GetLastError();
        CloseHandle(dir);
        return Status::Error(ErrorCode::OsError, "ReadDirectoryChangesW failed", err);
    }

    const std::uint64_t id = entry->id;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->vnodes.emplace(id, std::move(entry));
    }
    return id;
}

Status EventLoop::cancel_directory_watch(std::uint64_t id) {
    HANDLE dir = INVALID_HANDLE_VALUE;
    LPOVERLAPPED ov = nullptr;
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        auto it = impl_->vnodes.find(id);
        if (it == impl_->vnodes.end()) {
            return Status::Error(ErrorCode::NotFound, "Directory watch id not found");
        }
        std::unique_ptr<VnodeEntry> entry = std::move(it->second);
        impl_->vnodes.erase(it);
        entry->cancelled.store(true, std::memory_order_relaxed);
        dir = entry->dir_handle;
        entry->dir_handle = INVALID_HANDLE_VALUE;
        ov = &entry->ov;
        impl_->retiring_vnodes.emplace(ov, std::move(entry));
    }
    if (dir != INVALID_HANDLE_VALUE) {
        CancelIoEx(dir, ov);
        CloseHandle(dir);
    }
    return Status::Ok();
}

Result<std::uint64_t> EventLoop::watch_socket(std::uintptr_t sock,
                                              SocketInterest interest,
                                              std::uint64_t userdata) {
    if (!is_open()) {
        return Status::Error(ErrorCode::InternalError, "EventLoop is not initialized");
    }
    auto wsa = ensure_winsock_initialized();
    if (!wsa.ok()) {
        return wsa;
    }
    if (sock == kInvalidSocket) {
        return Status::Error(ErrorCode::InvalidArgument, "Invalid socket handle");
    }

    const std::uint64_t id = impl_->next_id.fetch_add(1, std::memory_order_relaxed);
    {
        std::lock_guard<std::mutex> lock(impl_->mu);
        impl_->sockets.emplace(id, SocketEntry{id, userdata, static_cast<SOCKET>(sock), interest});
        impl_->ensure_socket_thread_started();
    }
    return id;
}

Status EventLoop::cancel_socket_watch(std::uint64_t id) {
    std::lock_guard<std::mutex> lock(impl_->mu);
    const std::size_t erased = impl_->sockets.erase(id);
    if (erased == 0) {
        return Status::Error(ErrorCode::NotFound, "Socket watch id not found");
    }
    return Status::Ok();
}

Result<bool> EventLoop::poll_one(EventItem& out, std::uint32_t timeout_ms) {
    if (!is_open()) {
        return Status::Error(ErrorCode::InternalError, "EventLoop is not initialized");
    }

    while (true) {
        DWORD bytes = 0;
        ULONG_PTR key = 0;
        LPOVERLAPPED ov = nullptr;
        const DWORD wait_ms = (timeout_ms == UINT32_MAX) ? INFINITE : timeout_ms;
        const BOOL ok = GetQueuedCompletionStatus(impl_->iocp, &bytes, &key, &ov, wait_ms);

        if (!ok && ov == nullptr) {
            const DWORD err = GetLastError();
            if (err == WAIT_TIMEOUT || err == ERROR_ABANDONED_WAIT_0) {
                return false;
            }
            return Status::Error(ErrorCode::OsError, "GetQueuedCompletionStatus failed", err);
        }

        if (key == kKeyWake) {
            continue;
        }

        if (key == kKeyVnode) {
            if (ov == nullptr) {
                continue;
            }
            {
                std::lock_guard<std::mutex> lock(impl_->mu);
                auto rit = impl_->retiring_vnodes.find(ov);
                if (rit != impl_->retiring_vnodes.end()) {
                    impl_->retiring_vnodes.erase(rit);
                    continue;
                }
            }
            auto* entry = reinterpret_cast<VnodeEntry*>(ov);
            if (!ok || entry->cancelled.load(std::memory_order_relaxed)) {
                continue;
            }
            out = EventItem{};
            out.kind = EventKind::Vnode;
            out.id = entry->id;
            out.userdata = entry->userdata;
            out.status = bytes;
            impl_->rearm_vnode(entry);
            return true;
        }

        if (ov != nullptr) {
            std::unique_ptr<EventItem> item(reinterpret_cast<EventItem*>(ov));
            out = *item;
            return true;
        }
    }
}

Result<std::size_t> EventLoop::dispatch(std::uint32_t timeout_ms,
                                        std::size_t max_events,
                                        const EventCallback& cb) {
    if (max_events == 0) {
        return std::size_t{0};
    }
    std::size_t count = 0;
    EventItem item{};
    auto first = poll_one(item, timeout_ms);
    if (!first.ok()) {
        return first.status();
    }
    if (!first.value()) {
        return std::size_t{0};
    }
    if (cb) {
        cb(item);
    }
    ++count;

    while (count < max_events) {
        auto next = poll_one(item, 0);
        if (!next.ok() || !next.value()) {
            break;
        }
        if (cb) {
            cb(item);
        }
        ++count;
    }
    return count;
}

Result<std::uintptr_t> af_unix_listen(std::string_view utf8_path, int backlog) {
    auto wsa = ensure_winsock_initialized();
    if (!wsa.ok()) {
        return wsa;
    }
    if (utf8_path.empty() || utf8_path.size() >= sizeof(SOCKADDR_UN::sun_path)) {
        return Status::Error(ErrorCode::InvalidArgument, "AF_UNIX socket path invalid or too long");
    }

    const std::string path_str(utf8_path);
    DeleteFileA(path_str.c_str());

    SOCKET s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) {
        return Status::Error(ErrorCode::OsError, "socket(AF_UNIX) failed",
                             static_cast<std::uint32_t>(WSAGetLastError()));
    }

    SOCKADDR_UN addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, path_str.data(), path_str.size());

    if (bind(s, reinterpret_cast<const sockaddr*>(&addr), static_cast<int>(sizeof(addr))) == SOCKET_ERROR) {
        const auto err = static_cast<std::uint32_t>(WSAGetLastError());
        closesocket(s);
        return Status::Error(ErrorCode::OsError, "bind(AF_UNIX) failed", err);
    }

    if (listen(s, backlog) == SOCKET_ERROR) {
        const auto err = static_cast<std::uint32_t>(WSAGetLastError());
        closesocket(s);
        return Status::Error(ErrorCode::OsError, "listen(AF_UNIX) failed", err);
    }

    return static_cast<std::uintptr_t>(s);
}

Result<std::uintptr_t> af_unix_accept(std::uintptr_t listen_sock) {
    auto wsa = ensure_winsock_initialized();
    if (!wsa.ok()) {
        return wsa;
    }
    SOCKET c = accept(static_cast<SOCKET>(listen_sock), nullptr, nullptr);
    if (c == INVALID_SOCKET) {
        return Status::Error(ErrorCode::OsError, "accept(AF_UNIX) failed",
                             static_cast<std::uint32_t>(WSAGetLastError()));
    }
    return static_cast<std::uintptr_t>(c);
}

Result<std::uintptr_t> af_unix_connect(std::string_view utf8_path) {
    auto wsa = ensure_winsock_initialized();
    if (!wsa.ok()) {
        return wsa;
    }
    if (utf8_path.empty() || utf8_path.size() >= sizeof(SOCKADDR_UN::sun_path)) {
        return Status::Error(ErrorCode::InvalidArgument, "AF_UNIX socket path invalid or too long");
    }

    SOCKET s = socket(AF_UNIX, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) {
        return Status::Error(ErrorCode::OsError, "socket(AF_UNIX) failed",
                             static_cast<std::uint32_t>(WSAGetLastError()));
    }

    SOCKADDR_UN addr{};
    addr.sun_family = AF_UNIX;
    std::memcpy(addr.sun_path, utf8_path.data(), utf8_path.size());

    if (connect(s, reinterpret_cast<const sockaddr*>(&addr), static_cast<int>(sizeof(addr))) == SOCKET_ERROR) {
        const auto err = static_cast<std::uint32_t>(WSAGetLastError());
        closesocket(s);
        return Status::Error(ErrorCode::OsError, "connect(AF_UNIX) failed", err);
    }

    return static_cast<std::uintptr_t>(s);
}

void af_unix_close(std::uintptr_t sock) noexcept {
    if (sock != kInvalidSocket) {
        closesocket(static_cast<SOCKET>(sock));
    }
}

} // namespace winxnu::pal
