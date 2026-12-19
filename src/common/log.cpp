#include "common/log.h"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <mutex>
#include <string>

namespace winxnu {

std::atomic<std::uint32_t> g_log_mask{log_bit(LogChannel::Default)};

namespace {

std::mutex g_log_mutex;
HANDLE g_log_file = INVALID_HANDLE_VALUE;
bool g_console_enabled = true;

std::uint64_t qpc_microseconds() noexcept {
    static const std::uint64_t freq = []() noexcept -> std::uint64_t {
        LARGE_INTEGER f{};
        if (!QueryPerformanceFrequency(&f) || f.QuadPart <= 0) {
            return 1000000ULL;
        }
        return static_cast<std::uint64_t>(f.QuadPart);
    }();
    static const std::uint64_t start = []() noexcept -> std::uint64_t {
        LARGE_INTEGER c{};
        QueryPerformanceCounter(&c);
        return static_cast<std::uint64_t>(c.QuadPart);
    }();

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    const std::uint64_t delta = static_cast<std::uint64_t>(now.QuadPart) - start;
    const std::uint64_t sec = delta / freq;
    const std::uint64_t rem = delta % freq;
    return sec * 1000000ULL + (rem * 1000000ULL) / freq;
}

std::wstring utf8_to_wide(std::string_view utf8) noexcept {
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

void write_all(HANDLE handle, const char* data, DWORD length) noexcept {
    if (handle == nullptr || handle == INVALID_HANDLE_VALUE || length == 0) {
        return;
    }
    DWORD offset = 0;
    while (offset < length) {
        DWORD written = 0;
        if (!WriteFile(handle, data + offset, length - offset, &written, nullptr) || written == 0) {
            break;
        }
        offset += written;
    }
}

} // namespace

void log_set_mask(std::uint32_t mask) noexcept {
    g_log_mask.store(mask, std::memory_order_relaxed);
}

std::uint32_t log_get_mask() noexcept {
    return g_log_mask.load(std::memory_order_relaxed);
}

bool log_set_file(std::string_view utf8_path) noexcept {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_log_file);
        g_log_file = INVALID_HANDLE_VALUE;
    }
    if (utf8_path.empty()) {
        return true;
    }
    const std::wstring wpath = utf8_to_wide(utf8_path);
    if (wpath.empty()) {
        return false;
    }
    HANDLE h = CreateFileW(
        wpath.c_str(),
        GENERIC_WRITE,
        FILE_SHARE_READ | FILE_SHARE_WRITE,
        nullptr,
        OPEN_ALWAYS,
        FILE_ATTRIBUTE_NORMAL,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        return false;
    }
    SetFilePointerEx(h, LARGE_INTEGER{}, nullptr, FILE_END);
    g_log_file = h;
    return true;
}

void log_close_file() noexcept {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file != INVALID_HANDLE_VALUE) {
        CloseHandle(g_log_file);
        g_log_file = INVALID_HANDLE_VALUE;
    }
}

void log_set_console_enabled(bool enabled) noexcept {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    g_console_enabled = enabled;
}

void log_write(LogChannel ch, const char* fmt, ...) noexcept {
    if (!log_enabled(ch) || fmt == nullptr) {
        return;
    }

    const std::uint64_t us = qpc_microseconds();
    const std::uint64_t sec = us / 1000000ULL;
    const std::uint64_t frac = us % 1000000ULL;
    const DWORD tid = GetCurrentThreadId();

    char buf[2048];
    const int prefix_len = std::snprintf(
        buf,
        sizeof(buf),
        "[%llu.%06llu][T%lu][%s] ",
        static_cast<unsigned long long>(sec),
        static_cast<unsigned long long>(frac),
        static_cast<unsigned long>(tid),
        log_channel_name(ch));
    if (prefix_len <= 0) {
        return;
    }

    int total = prefix_len;
    if (static_cast<std::size_t>(prefix_len) < sizeof(buf) - 1) {
        va_list args;
        va_start(args, fmt);
        const int msg_len = std::vsnprintf(
            buf + prefix_len,
            sizeof(buf) - static_cast<std::size_t>(prefix_len) - 1,
            fmt,
            args);
        va_end(args);
        if (msg_len > 0) {
            const std::size_t max_msg = sizeof(buf) - static_cast<std::size_t>(prefix_len) - 2;
            const std::size_t clamped = static_cast<std::size_t>(msg_len) < max_msg
                ? static_cast<std::size_t>(msg_len)
                : max_msg;
            total = prefix_len + static_cast<int>(clamped);
        }
    }

    buf[total++] = '\n';

    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_console_enabled) {
        const DWORD std_id = (ch == LogChannel::Error || ch == LogChannel::Warn)
            ? STD_ERROR_HANDLE
            : STD_OUTPUT_HANDLE;
        write_all(GetStdHandle(std_id), buf, static_cast<DWORD>(total));
    }
    if (g_log_file != INVALID_HANDLE_VALUE) {
        write_all(g_log_file, buf, static_cast<DWORD>(total));
    }
}

} // namespace winxnu
