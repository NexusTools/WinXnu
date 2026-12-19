// SPDX-License-Identifier: GPL-3.0-or-later
#include "kernel/kevent.h"

#include "kernel/proc.h"
#include "pal/io_win.h"

#include <algorithm>
#include <chrono>
#include <deque>
#include <utility>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace winxnu::kernel {

namespace {

struct FilterKey {
    std::uint64_t ident = 0;
    std::int16_t filter = 0;
    bool operator==(const FilterKey& other) const noexcept {
        return ident == other.ident && filter == other.filter;
    }
};

struct FilterKeyHash {
    std::size_t operator()(const FilterKey& k) const noexcept {
        const std::size_t h1 = std::hash<std::uint64_t>{}(k.ident);
        const std::size_t h2 = std::hash<std::int16_t>{}(k.filter);
        return h1 ^ (h2 + 0x9e3779b9u + (h1 << 6) + (h1 >> 2));
    }
};

struct ReadyEvent {
    std::uint64_t ident = 0;
    std::int16_t filter = 0;
    std::uint16_t flags = 0;
    std::uint32_t fflags = 0;
    std::int64_t data = 0;
    std::uint64_t udata = 0;
    std::uint32_t qos = 0;
};

} // namespace

struct KeventSubsystem::KqueueState {
    int id = 0;
    std::unordered_map<FilterKey, Registration, FilterKeyHash> regs;
    std::unordered_map<std::uint64_t, FilterKey> pal_id_to_key;
    std::deque<ReadyEvent> ready;
};

KeventSubsystem::KeventSubsystem(KernelContext* ctx) : ctx_(ctx) {}

KeventSubsystem::~KeventSubsystem() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (ctx_ != nullptr && ctx_->event_loop != nullptr && ctx_->event_loop->is_open()) {
        for (auto& [kq_id, q] : queues_) {
            (void)kq_id;
            for (const auto& [key, reg] : q->regs) {
                if (reg.pal_id == 0) {
                    continue;
                }
                if (key.filter == kEvfiltTimer) {
                    (void)ctx_->event_loop->cancel_timer(reg.pal_id);
                } else if (key.filter == kEvfiltProc) {
                    (void)ctx_->event_loop->cancel_process_watch(reg.pal_id);
                } else if (key.filter == kEvfiltVnode) {
                    (void)ctx_->event_loop->cancel_directory_watch(reg.pal_id);
                } else if (key.filter == kEvfiltRead || key.filter == kEvfiltWrite) {
                    (void)ctx_->event_loop->cancel_socket_watch(reg.pal_id);
                }
            }
        }
    }
    queues_.clear();
}

void KeventSubsystem::register_vnode_path(std::uint64_t ident, std::string utf8_dir_path) {
    std::lock_guard<std::mutex> lock(mutex_);
    vnode_paths_[ident] = std::move(utf8_dir_path);
}

SysResult KeventSubsystem::kqueue() {
    std::lock_guard<std::mutex> lock(mutex_);
    const int id = next_kq_++;
    auto state = std::make_unique<KqueueState>();
    state->id = id;
    queues_[id] = std::move(state);
    return {static_cast<std::uint64_t>(id), 0, 0};
}

SysResult KeventSubsystem::close_kqueue(int kq) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = queues_.find(kq);
    if (it == queues_.end()) {
        return {0, 0, darwin::EBADF_};
    }
    if (ctx_ != nullptr && ctx_->event_loop != nullptr && ctx_->event_loop->is_open()) {
        for (const auto& [key, reg] : it->second->regs) {
            if (reg.pal_id == 0) {
                continue;
            }
            if (key.filter == kEvfiltTimer) {
                (void)ctx_->event_loop->cancel_timer(reg.pal_id);
            } else if (key.filter == kEvfiltProc) {
                (void)ctx_->event_loop->cancel_process_watch(reg.pal_id);
            } else if (key.filter == kEvfiltVnode) {
                (void)ctx_->event_loop->cancel_directory_watch(reg.pal_id);
            } else if (key.filter == kEvfiltRead || key.filter == kEvfiltWrite) {
                (void)ctx_->event_loop->cancel_socket_watch(reg.pal_id);
            }
        }
    }
    queues_.erase(it);
    return {0, 0, 0};
}

std::uint64_t KeventSubsystem::compute_timer_ns(std::uint32_t fflags, std::int64_t data) const noexcept {
    if (data <= 0) {
        return 1000ULL; // 1 us minimum
    }
    const std::uint64_t d = static_cast<std::uint64_t>(data);
    if ((fflags & kNoteSeconds) != 0) {
        return d * 1000000000ULL;
    }
    if ((fflags & kNoteUseconds) != 0) {
        return d * 1000ULL;
    }
    if ((fflags & kNoteNseconds) != 0) {
        return d;
    }
    return d * 1000000ULL; // default: milliseconds
}

std::uint32_t KeventSubsystem::timeout_to_ms(const darwin::DarwinTimespec* timeout) const noexcept {
    if (timeout == nullptr) {
        return 0xFFFFFFFFu;
    }
    if (timeout->tv_sec < 0 || timeout->tv_nsec < 0) {
        return 0u;
    }
    const std::uint64_t ms =
        static_cast<std::uint64_t>(timeout->tv_sec) * 1000ULL +
        static_cast<std::uint64_t>(timeout->tv_nsec) / 1000000ULL;
    if (ms > 0xFFFFFFFEULL) {
        return 0xFFFFFFFEu;
    }
    return static_cast<std::uint32_t>(ms);
}

void KeventSubsystem::apply_change(KqueueState& q, const Registration& incoming) {
    const FilterKey key{incoming.ident, incoming.filter};

    if ((incoming.flags & kEvDelete) != 0) {
        auto it = q.regs.find(key);
        if (it != q.regs.end()) {
            if (it->second.pal_id != 0 && ctx_ != nullptr && ctx_->event_loop != nullptr &&
                ctx_->event_loop->is_open()) {
                if (key.filter == kEvfiltTimer) {
                    (void)ctx_->event_loop->cancel_timer(it->second.pal_id);
                } else if (key.filter == kEvfiltProc) {
                    (void)ctx_->event_loop->cancel_process_watch(it->second.pal_id);
                } else if (key.filter == kEvfiltVnode) {
                    (void)ctx_->event_loop->cancel_directory_watch(it->second.pal_id);
                } else if (key.filter == kEvfiltRead || key.filter == kEvfiltWrite) {
                    (void)ctx_->event_loop->cancel_socket_watch(it->second.pal_id);
                }
                q.pal_id_to_key.erase(it->second.pal_id);
            }
            q.regs.erase(it);
        }
        return;
    }

    Registration& reg = q.regs[key];
    if ((incoming.flags & kEvAdd) != 0) {
        reg = incoming;
        reg.enabled = (incoming.flags & kEvDisable) == 0;
    } else {
        reg.fflags = incoming.fflags;
        reg.data = incoming.data;
        reg.udata = incoming.udata;
        reg.qos = incoming.qos;
    }

    if ((incoming.flags & kEvEnable) != 0) {
        reg.enabled = true;
    }
    if ((incoming.flags & kEvDisable) != 0) {
        reg.enabled = false;
    }

    if (incoming.filter == kEvfiltUser || incoming.filter == kEvfiltWorkloop) {
        if ((incoming.fflags & kNoteTrigger) != 0 && reg.enabled) {
            ReadyEvent ev{};
            ev.ident = reg.ident;
            ev.filter = reg.filter;
            ev.flags = reg.flags & static_cast<std::uint16_t>(~kEvAdd);
            ev.fflags = incoming.fflags & ~kNoteTrigger;
            ev.data = 1;
            ev.udata = reg.udata;
            ev.qos = reg.qos;
            q.ready.push_back(ev);
        }
        return;
    }

    if (ctx_ == nullptr || ctx_->event_loop == nullptr || !ctx_->event_loop->is_open()) {
        return;
    }

    if (incoming.filter == kEvfiltTimer && (incoming.flags & kEvAdd) != 0) {
        const std::uint64_t delay_ns = compute_timer_ns(incoming.fflags, incoming.data);
        const std::uint64_t interval_ns = (incoming.flags & kEvOneshot) != 0 ? 0ULL : delay_ns;
        auto res = ctx_->event_loop->add_timer(delay_ns, interval_ns, incoming.udata);
        if (res) {
            reg.pal_id = res.value();
            q.pal_id_to_key[reg.pal_id] = key;
        }
        return;
    }

    if (incoming.filter == kEvfiltProc && (incoming.flags & kEvAdd) != 0) {
        if (ctx_->procs != nullptr) {
            void* proc_handle = ctx_->procs->get_process_handle(static_cast<std::uint32_t>(incoming.ident));
            if (proc_handle != nullptr) {
                auto res = ctx_->event_loop->watch_process_exit(proc_handle, incoming.udata);
                if (res) {
                    reg.pal_id = res.value();
                    q.pal_id_to_key[reg.pal_id] = key;
                }
            }
        }
        return;
    }

    if (incoming.filter == kEvfiltVnode && (incoming.flags & kEvAdd) != 0) {
        auto pit = vnode_paths_.find(incoming.ident);
        if (pit != vnode_paths_.end()) {
            constexpr std::uint32_t kDefaultNotify =
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_SIZE;
            auto res = ctx_->event_loop->watch_directory(pit->second, false, kDefaultNotify, incoming.udata);
            if (res) {
                reg.pal_id = res.value();
                q.pal_id_to_key[reg.pal_id] = key;
            }
        }
        return;
    }

    if ((incoming.filter == kEvfiltRead || incoming.filter == kEvfiltWrite) &&
        (incoming.flags & kEvAdd) != 0) {
        const pal::SocketInterest interest = incoming.filter == kEvfiltRead
                                                 ? pal::SocketInterest::Read
                                                 : pal::SocketInterest::Write;
        auto res = ctx_->event_loop->watch_socket(static_cast<std::uintptr_t>(incoming.ident),
                                                  interest,
                                                  incoming.udata);
        if (res) {
            reg.pal_id = res.value();
            q.pal_id_to_key[reg.pal_id] = key;
        }
    }
}

void KeventSubsystem::drain_loop_events(KqueueState& q, std::uint32_t timeout_ms) {
    if (ctx_ == nullptr || ctx_->event_loop == nullptr || !ctx_->event_loop->is_open()) {
        return;
    }

    pal::EventItem item{};
    auto res = ctx_->event_loop->poll_one(item, timeout_ms);
    if (!res || !res.value()) {
        return;
    }

    auto process_item = [&](const pal::EventItem& ev_item) {
        auto kit = q.pal_id_to_key.find(ev_item.id);
        if (kit == q.pal_id_to_key.end()) {
            return;
        }
        auto rit = q.regs.find(kit->second);
        if (rit == q.regs.end() || !rit->second.enabled) {
            return;
        }
        ReadyEvent out{};
        out.ident = rit->second.ident;
        out.filter = rit->second.filter;
        out.flags = rit->second.flags & static_cast<std::uint16_t>(~kEvAdd);
        out.fflags = rit->second.fflags;
        out.data = 1;
        out.udata = rit->second.udata;
        out.qos = rit->second.qos;
        if (out.filter == kEvfiltProc) {
            out.fflags |= kNoteExit;
        } else if (out.filter == kEvfiltVnode) {
            out.fflags |= kNoteWrite;
        }
        q.ready.push_back(out);

        if ((rit->second.flags & kEvOneshot) != 0) {
            q.pal_id_to_key.erase(kit);
            q.regs.erase(rit);
        }
    };

    process_item(item);

    // Drain any additional immediately queued events without blocking.
    for (int i = 0; i < 16; ++i) {
        pal::EventItem extra{};
        auto extra_res = ctx_->event_loop->poll_one(extra, 0);
        if (!extra_res || !extra_res.value()) {
            break;
        }
        process_item(extra);
    }
}

SysResult KeventSubsystem::kevent64(int kq,
                                    const darwin::DarwinKevent64* changelist,
                                    int nchanges,
                                    darwin::DarwinKevent64* eventlist,
                                    int nevents,
                                    std::uint32_t flags,
                                    const darwin::DarwinTimespec* timeout) {
    (void)flags;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = queues_.find(kq);
    if (it == queues_.end()) {
        return {0, 0, darwin::EBADF_};
    }
    KqueueState& q = *it->second;

    if (changelist != nullptr && nchanges > 0) {
        for (int i = 0; i < nchanges; ++i) {
            Registration reg;
            reg.ident = changelist[i].ident;
            reg.filter = changelist[i].filter;
            reg.flags = changelist[i].flags;
            reg.fflags = changelist[i].fflags;
            reg.data = changelist[i].data;
            reg.udata = changelist[i].udata;
            apply_change(q, reg);
        }
    }

    if (eventlist == nullptr || nevents <= 0) {
        return {0, 0, 0};
    }

    if (q.ready.empty()) {
        const std::uint32_t ms = timeout_to_ms(timeout);
        drain_loop_events(q, ms);
    }

    int count = 0;
    while (count < nevents && !q.ready.empty()) {
        const ReadyEvent ev = q.ready.front();
        q.ready.pop_front();
        eventlist[count].ident = ev.ident;
        eventlist[count].filter = ev.filter;
        eventlist[count].flags = ev.flags;
        eventlist[count].fflags = ev.fflags;
        eventlist[count].data = ev.data;
        eventlist[count].udata = ev.udata;
        eventlist[count].ext[0] = 0;
        eventlist[count].ext[1] = 0;
        ++count;
    }

    return {static_cast<std::uint64_t>(count), 0, 0};
}

SysResult KeventSubsystem::kevent_qos(int kq,
                                      const darwin::DarwinKeventQos* changelist,
                                      int nchanges,
                                      darwin::DarwinKeventQos* eventlist,
                                      int nevents,
                                      void* data_out,
                                      std::size_t* data_available,
                                      std::uint32_t flags,
                                      const darwin::DarwinTimespec* timeout) {
    (void)data_out;
    (void)data_available;
    (void)flags;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = queues_.find(kq);
    if (it == queues_.end()) {
        return {0, 0, darwin::EBADF_};
    }
    KqueueState& q = *it->second;

    if (changelist != nullptr && nchanges > 0) {
        for (int i = 0; i < nchanges; ++i) {
            Registration reg;
            reg.ident = changelist[i].ident;
            reg.filter = changelist[i].filter;
            reg.flags = changelist[i].flags;
            reg.fflags = changelist[i].fflags;
            reg.data = changelist[i].data;
            reg.udata = changelist[i].udata;
            reg.qos = changelist[i].qos;
            apply_change(q, reg);
        }
    }

    if (eventlist == nullptr || nevents <= 0) {
        return {0, 0, 0};
    }

    if (q.ready.empty()) {
        const std::uint32_t ms = timeout_to_ms(timeout);
        drain_loop_events(q, ms);
    }

    int count = 0;
    while (count < nevents && !q.ready.empty()) {
        const ReadyEvent ev = q.ready.front();
        q.ready.pop_front();
        eventlist[count].ident = ev.ident;
        eventlist[count].filter = ev.filter;
        eventlist[count].flags = ev.flags;
        eventlist[count].qos = ev.qos;
        eventlist[count].udata = ev.udata;
        eventlist[count].fflags = ev.fflags;
        eventlist[count].xflags = 0;
        eventlist[count].data = ev.data;
        eventlist[count].ext[0] = 0;
        eventlist[count].ext[1] = 0;
        eventlist[count].ext[2] = 0;
        ++count;
    }

    return {static_cast<std::uint64_t>(count), 0, 0};
}

SysResult KeventSubsystem::kevent(int kq,
                                  const darwin::DarwinKevent64* changelist,
                                  int nchanges,
                                  darwin::DarwinKevent64* eventlist,
                                  int nevents,
                                  const darwin::DarwinTimespec* timeout) {
    return kevent64(kq, changelist, nchanges, eventlist, nevents, 0, timeout);
}

void KeventSubsystem::notify_signal(int sig) {
    std::lock_guard<std::mutex> lock(mutex_);
    const FilterKey key{static_cast<std::uint64_t>(sig), kEvfiltSignal};
    for (auto& [kq_id, q] : queues_) {
        (void)kq_id;
        auto it = q->regs.find(key);
        if (it != q->regs.end() && it->second.enabled) {
            ReadyEvent ev{};
            ev.ident = static_cast<std::uint64_t>(sig);
            ev.filter = kEvfiltSignal;
            ev.flags = it->second.flags & static_cast<std::uint16_t>(~kEvAdd);
            ev.data = 1;
            ev.udata = it->second.udata;
            ev.qos = it->second.qos;
            q->ready.push_back(ev);
        }
    }
}

void KeventSubsystem::notify_machport(std::uint32_t port_name) {
    std::lock_guard<std::mutex> lock(mutex_);
    const FilterKey key{static_cast<std::uint64_t>(port_name), kEvfiltMachPort};
    for (auto& [kq_id, q] : queues_) {
        (void)kq_id;
        auto it = q->regs.find(key);
        if (it != q->regs.end() && it->second.enabled) {
            ReadyEvent ev{};
            ev.ident = static_cast<std::uint64_t>(port_name);
            ev.filter = kEvfiltMachPort;
            ev.flags = it->second.flags & static_cast<std::uint16_t>(~kEvAdd);
            ev.data = 1;
            ev.udata = it->second.udata;
            ev.qos = it->second.qos;
            q->ready.push_back(ev);
        }
    }
}

} // namespace winxnu::kernel
