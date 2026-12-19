// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "kernel/darwin.h"
#include "kernel/kernel_ctx.h"

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace winxnu::kernel {

// XNU kevent filters (bsd/sys/event.h)
inline constexpr std::int16_t kEvfiltRead = -1;
inline constexpr std::int16_t kEvfiltWrite = -2;
inline constexpr std::int16_t kEvfiltVnode = -4;
inline constexpr std::int16_t kEvfiltProc = -5;
inline constexpr std::int16_t kEvfiltSignal = -6;
inline constexpr std::int16_t kEvfiltTimer = -7;
inline constexpr std::int16_t kEvfiltMachPort = -8;
inline constexpr std::int16_t kEvfiltUser = -10;
inline constexpr std::int16_t kEvfiltWorkloop = -18;

// XNU kevent flags (bsd/sys/event.h)
inline constexpr std::uint16_t kEvAdd = 0x0001;
inline constexpr std::uint16_t kEvDelete = 0x0002;
inline constexpr std::uint16_t kEvEnable = 0x0004;
inline constexpr std::uint16_t kEvDisable = 0x0008;
inline constexpr std::uint16_t kEvOneshot = 0x0010;
inline constexpr std::uint16_t kEvClear = 0x0020;
inline constexpr std::uint16_t kEvReceipt = 0x0040;
inline constexpr std::uint16_t kEvDispatch = 0x0080;
inline constexpr std::uint16_t kEvEof = 0x8000;
inline constexpr std::uint16_t kEvError = 0x4000;

// EVFILT_USER fflags
inline constexpr std::uint32_t kNoteFfCtrlMask = 0xC0000000u;
inline constexpr std::uint32_t kNoteTrigger = 0x01000000u;

// EVFILT_TIMER fflags
inline constexpr std::uint32_t kNoteSeconds = 0x00000001u;
inline constexpr std::uint32_t kNoteUseconds = 0x00000002u;
inline constexpr std::uint32_t kNoteNseconds = 0x00000004u;
inline constexpr std::uint32_t kNoteAbsolute = 0x00000008u;

// EVFILT_PROC fflags
inline constexpr std::uint32_t kNoteExit = 0x80000000u;

// EVFILT_VNODE fflags
inline constexpr std::uint32_t kNoteWrite = 0x00000002u;
inline constexpr std::uint32_t kNoteExtend = 0x00000004u;
inline constexpr std::uint32_t kNoteDelete = 0x00000001u;
inline constexpr std::uint32_t kNoteRename = 0x00000020u;

class KeventSubsystem {
public:
    explicit KeventSubsystem(KernelContext* ctx = nullptr);
    ~KeventSubsystem();

    KeventSubsystem(const KeventSubsystem&) = delete;
    KeventSubsystem& operator=(const KeventSubsystem&) = delete;

    void set_context(KernelContext* ctx) noexcept { ctx_ = ctx; }

    // Registers a path hint for EVFILT_VNODE fd-based watches (optional helper for tests/VFS).
    void register_vnode_path(std::uint64_t ident, std::string utf8_dir_path);

    // Creates a new kqueue descriptor.
    SysResult kqueue();

    // Closes a kqueue descriptor and cancels any associated EventLoop watches.
    SysResult close_kqueue(int kq);

    // Darwin kevent64(kq, changelist, nchanges, eventlist, nevents, flags, timeout).
    SysResult kevent64(int kq,
                       const darwin::DarwinKevent64* changelist,
                       int nchanges,
                       darwin::DarwinKevent64* eventlist,
                       int nevents,
                       std::uint32_t flags,
                       const darwin::DarwinTimespec* timeout);

    // Darwin kevent_qos(kq, changelist, nchanges, eventlist, nevents, data_out, data_available, flags).
    SysResult kevent_qos(int kq,
                         const darwin::DarwinKeventQos* changelist,
                         int nchanges,
                         darwin::DarwinKeventQos* eventlist,
                         int nevents,
                         void* data_out,
                         std::size_t* data_available,
                         std::uint32_t flags,
                         const darwin::DarwinTimespec* timeout = nullptr);

    // Convenience wrapper converting 32-bit/legacy kevent requests to kevent64.
    SysResult kevent(int kq,
                     const darwin::DarwinKevent64* changelist,
                     int nchanges,
                     darwin::DarwinKevent64* eventlist,
                     int nevents,
                     const darwin::DarwinTimespec* timeout);

    // Delivers a signal notification to any kqueues watching EVFILT_SIGNAL for `sig`.
    void notify_signal(int sig);

    // Delivers a machport readiness notification to any kqueues watching EVFILT_MACHPORT.
    void notify_machport(std::uint32_t port_name);

private:
    struct Registration {
        std::uint64_t ident = 0;
        std::int16_t filter = 0;
        std::uint16_t flags = 0;
        std::uint32_t fflags = 0;
        std::int64_t data = 0;
        std::uint64_t udata = 0;
        std::uint32_t qos = 0;
        bool enabled = true;
        std::uint64_t pal_id = 0; // timer / proc / vnode / socket watch id in EventLoop
    };

    struct KqueueState;

    KernelContext* ctx_ = nullptr;
    mutable std::mutex mutex_;
    int next_kq_ = 1000;
    std::unordered_map<int, std::unique_ptr<KqueueState>> queues_;
    std::unordered_map<std::uint64_t, std::string> vnode_paths_;

    std::uint64_t compute_timer_ns(std::uint32_t fflags, std::int64_t data) const noexcept;
    std::uint32_t timeout_to_ms(const darwin::DarwinTimespec* timeout) const noexcept;
    void apply_change(KqueueState& q, const Registration& reg);
    void drain_loop_events(KqueueState& q, std::uint32_t timeout_ms);
};

} // namespace winxnu::kernel
