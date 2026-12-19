#pragma once

#include "common/status.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <string_view>

namespace winxnu::pal {

enum class EventKind : std::uint8_t {
    User = 0,
    Timer = 1,
    ProcExit = 2,
    Vnode = 3,
    Socket = 4,
};

enum class SocketInterest : std::uint32_t {
    None  = 0u,
    Read  = 1u << 0,
    Write = 1u << 1,
    Error = 1u << 2,
};

constexpr SocketInterest operator|(SocketInterest a, SocketInterest b) noexcept {
    return static_cast<SocketInterest>(
        static_cast<std::uint32_t>(a) | static_cast<std::uint32_t>(b));
}

constexpr SocketInterest operator&(SocketInterest a, SocketInterest b) noexcept {
    return static_cast<SocketInterest>(
        static_cast<std::uint32_t>(a) & static_cast<std::uint32_t>(b));
}

constexpr bool has_interest(SocketInterest value, SocketInterest flag) noexcept {
    return (static_cast<std::uint32_t>(value) & static_cast<std::uint32_t>(flag)) != 0u;
}

struct EventItem {
    EventKind kind = EventKind::User;
    std::uint64_t id = 0;
    std::uint64_t userdata = 0;
    std::uint32_t flags = 0;
    std::uint32_t status = 0;
};

using EventCallback = std::function<void(const EventItem&)>;

class EventLoop {
public:
    EventLoop();
    ~EventLoop();

    EventLoop(const EventLoop&) = delete;
    EventLoop& operator=(const EventLoop&) = delete;
    EventLoop(EventLoop&&) = delete;
    EventLoop& operator=(EventLoop&&) = delete;

    [[nodiscard]] Status init();
    void shutdown();
    [[nodiscard]] bool is_open() const noexcept;

    void set_external_wake(std::function<void()> hook);
    void wake();

    // UserEvent: immediately posts a completion packet to the IOCP.
    [[nodiscard]] Status post_user(std::uint64_t id, std::uint64_t userdata = 0, std::uint32_t flags = 0);

    // TimerEvent: schedules a high-resolution waitable timer (one-shot or periodic).
    [[nodiscard]] Result<std::uint64_t> add_timer(std::uint64_t delay_ns,
                                                  std::uint64_t interval_ns,
                                                  std::uint64_t userdata = 0);
    [[nodiscard]] Status cancel_timer(std::uint64_t id);

    // ProcExitEvent: watches a Windows process HANDLE (not owned; caller keeps valid until cancelled or fired).
    [[nodiscard]] Result<std::uint64_t> watch_process_exit(void* process_handle, std::uint64_t userdata = 0);
    [[nodiscard]] Status cancel_process_watch(std::uint64_t id);

    // VnodeEvent: watches a directory (UTF-8 path) via overlapped ReadDirectoryChangesW.
    [[nodiscard]] Result<std::uint64_t> watch_directory(std::string_view utf8_dir_path,
                                                        bool recursive,
                                                        std::uint32_t notify_filter,
                                                        std::uint64_t userdata = 0);
    [[nodiscard]] Status cancel_directory_watch(std::uint64_t id);

    // SocketEvent: watches a Winsock SOCKET (cast to uintptr_t) via a WSAPoll watcher thread.
    [[nodiscard]] Result<std::uint64_t> watch_socket(std::uintptr_t sock,
                                                     SocketInterest interest,
                                                     std::uint64_t userdata = 0);
    [[nodiscard]] Status cancel_socket_watch(std::uint64_t id);

    // Waits up to timeout_ms (UINT32_MAX for infinite) for one event.
    // Returns false on timeout; true when an event is populated in `out`.
    [[nodiscard]] Result<bool> poll_one(EventItem& out, std::uint32_t timeout_ms);

    // Polls available events up to max_events and invokes callback.
    [[nodiscard]] Result<std::size_t> dispatch(std::uint32_t timeout_ms,
                                               std::size_t max_events,
                                               const EventCallback& cb);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Winsock2 lifecycle helper (ref-counted / idempotent).
[[nodiscard]] Status ensure_winsock_initialized();

// AF_UNIX Windows socket helpers (uses <afunix.h>).
// Returned socket values are raw Winsock SOCKET handles cast to std::uintptr_t.
inline constexpr std::uintptr_t kInvalidSocket = ~static_cast<std::uintptr_t>(0);

[[nodiscard]] Result<std::uintptr_t> af_unix_listen(std::string_view utf8_path, int backlog = 16);
[[nodiscard]] Result<std::uintptr_t> af_unix_accept(std::uintptr_t listen_sock);
[[nodiscard]] Result<std::uintptr_t> af_unix_connect(std::string_view utf8_path);
void af_unix_close(std::uintptr_t sock) noexcept;

} // namespace winxnu::pal
