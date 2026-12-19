#include "common/config.h"
#include "kernel/kernel_ctx.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

int main(int argc, char** argv) {
    winxnu::kernel::KernelContext ctx;
    std::string app_path;

    for (int i = 1; i < argc; ++i) {
        if (argv[i] == nullptr) {
            continue;
        }
        std::string_view arg(argv[i]);
        if (arg == "--pid" && i + 1 < argc) {
            ctx.guest_pid = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--ppid" && i + 1 < argc) {
            ctx.guest_ppid = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--uid" && i + 1 < argc) {
            ctx.uid = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--gid" && i + 1 < argc) {
            ctx.gid = static_cast<std::uint32_t>(std::strtoul(argv[++i], nullptr, 10));
        } else if (arg == "--bundle-id" && i + 1 < argc) {
            ctx.bundle_id = argv[++i];
        } else if (arg == "--exec" && i + 1 < argc) {
            app_path = argv[++i];
        } else if (arg == "--help" || arg == "-h") {
            std::printf("Usage: winxnu-proc.exe --exec <path> [--pid N] [--ppid N] [--uid N] [--gid N] [--bundle-id ID]\n");
            return 0;
        }
    }

    if (app_path.empty()) {
        std::fprintf(stderr, "winxnu-proc: missing --exec <path>\n");
        return 2;
    }

    ctx.exe_path = app_path;
    std::printf("winxnu-proc: hosting guest pid=%u uid=%u exec=%s\n",
                ctx.guest_pid, ctx.uid, ctx.exe_path.c_str());
    return ctx.exit_status;
}
