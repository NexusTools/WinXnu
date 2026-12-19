#pragma once

#include <atomic>
#include <cstdint>
#include <string_view>

namespace winxnu {

enum class LogChannel : std::uint32_t {
    None      = 0u,
    Error     = 1u << 0,
    Warn      = 1u << 1,
    Info      = 1u << 2,
    Trap      = 1u << 3,
    Mach      = 1u << 4,
    Bsd       = 1u << 5,
    Vm        = 1u << 6,
    Shm       = 1u << 7,
    Jit       = 1u << 8,
    Wm        = 1u << 9,
    MenuBar   = 1u << 10,
    Vfs       = 1u << 11,
    Dmg       = 1u << 12,
    Gpu       = 1u << 13,
    Installer = 1u << 14,
    Missing   = 1u << 15,
    Default   = Error | Warn | Info,
    All       = 0x0000FFFFu,
};

constexpr std::uint32_t log_bit(LogChannel ch) noexcept {
    return static_cast<std::uint32_t>(ch);
}

constexpr const char* log_channel_name(LogChannel ch) noexcept {
    switch (ch) {
        case LogChannel::Error:     return "ERR";
        case LogChannel::Warn:      return "WRN";
        case LogChannel::Info:      return "INF";
        case LogChannel::Trap:      return "TRP";
        case LogChannel::Mach:      return "MCH";
        case LogChannel::Bsd:       return "BSD";
        case LogChannel::Vm:        return "VM ";
        case LogChannel::Shm:       return "SHM";
        case LogChannel::Jit:       return "JIT";
        case LogChannel::Wm:        return "WM ";
        case LogChannel::MenuBar:   return "MNU";
        case LogChannel::Vfs:       return "VFS";
        case LogChannel::Dmg:       return "DMG";
        case LogChannel::Gpu:       return "GPU";
        case LogChannel::Installer: return "INS";
        case LogChannel::Missing:   return "MIS";
        case LogChannel::None:
        case LogChannel::Default:
        case LogChannel::All:
            break;
    }
    return "???";
}

extern std::atomic<std::uint32_t> g_log_mask;

inline bool log_enabled(LogChannel ch) noexcept {
    return (g_log_mask.load(std::memory_order_relaxed) & log_bit(ch)) != 0u;
}

void log_set_mask(std::uint32_t mask) noexcept;
std::uint32_t log_get_mask() noexcept;

// Opens or replaces the optional log file sink (UTF-8 path).
// Pass an empty string to close the file sink.
bool log_set_file(std::string_view utf8_path) noexcept;
void log_close_file() noexcept;

// Enables or disables stdout/stderr console output (default: enabled).
void log_set_console_enabled(bool enabled) noexcept;

void log_write(LogChannel ch, const char* fmt, ...) noexcept;

} // namespace winxnu

#define WINXNU_LOG(ch, fmt, ...)                                      \
    do {                                                              \
        if (::winxnu::log_enabled(ch)) {                              \
            ::winxnu::log_write((ch), (fmt), ##__VA_ARGS__);          \
        }                                                             \
    } while (0)
