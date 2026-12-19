#include "broker/broker_server.h"
#include "common/log.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <atomic>
#include <string>
#include <string_view>

namespace {

std::atomic<bool> g_shutdown{false};

BOOL WINAPI console_ctrl_handler(DWORD ctrl_type) noexcept {
    switch (ctrl_type) {
        case CTRL_C_EVENT:
        case CTRL_BREAK_EVENT:
        case CTRL_CLOSE_EVENT:
        case CTRL_SHUTDOWN_EVENT:
            g_shutdown.store(true, std::memory_order_release);
            return TRUE;
        default:
            return FALSE;
    }
}

} // namespace

int main(int argc, char** argv) {
    std::string session = "default";
    for (int i = 1; i < argc; ++i) {
        if (argv[i] == nullptr) {
            continue;
        }
        std::string_view arg(argv[i]);
        constexpr std::string_view kPrefix = "--session=";
        if (arg.starts_with(kPrefix)) {
            session = std::string(arg.substr(kPrefix.size()));
        }
    }

    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    winxnu::broker::BrokerServer server;
    winxnu::Status st = server.start(session);
    if (!st.ok()) {
        WINXNU_LOG(winxnu::LogChannel::Error,
                   "winxnu-broker failed to start session '%s': %s (os=%u)",
                   session.c_str(), st.message.c_str(), st.os_error);
        return 1;
    }

    while (!g_shutdown.load(std::memory_order_acquire)) {
        Sleep(50);
    }

    server.stop();
    return 0;
}
