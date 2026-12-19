cmake_minimum_required(VERSION 3.22)
project(winxnu LANGUAGES C CXX ASM_MASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Fetch and configure third-party codecs before enabling strict /W4 /WX for WinXNU targets.
include(cmake/ThirdPartyCodecs.cmake)

if(MSVC)
    add_compile_options(
        $<$<COMPILE_LANGUAGE:CXX>:/W4>
        $<$<COMPILE_LANGUAGE:CXX>:/WX>
        $<$<COMPILE_LANGUAGE:CXX>:/permissive->
        $<$<COMPILE_LANGUAGE:CXX>:/utf-8>
        $<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus>
        $<$<COMPILE_LANGUAGE:CXX>:/EHsc>
    )
endif()

add_compile_definitions(
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
    WINVER=0x0A00
    _WIN32_WINNT=0x0A00
)

enable_testing()

# ---------------------------------------------------------------------------
# Phase 0 Core Libraries
# ---------------------------------------------------------------------------
add_library(winxnu_common STATIC
    src/common/log.cpp
    src/common/config.cpp
)
target_include_directories(winxnu_common PUBLIC src)
target_link_libraries(winxnu_common PUBLIC kernel32)

add_library(winxnu_darwin STATIC
    src/kernel/darwin.cpp
)
target_include_directories(winxnu_darwin PUBLIC src)
target_link_libraries(winxnu_darwin PUBLIC winxnu_common)

# ---------------------------------------------------------------------------
# Phase 1 Wave 1A Libraries & Broker
# ---------------------------------------------------------------------------
add_library(winxnu_pal STATIC
    src/pal/time_win.cpp
    src/pal/shm_win.cpp
    src/pal/vm_win.cpp
    src/pal/sync_win.cpp
    src/pal/proc_win.cpp
    src/pal/io_win.cpp
    src/pal/fs_win.cpp
    src/pal/veh_win.cpp
    src/broker/broker_server.cpp
    src/broker/broker_client.cpp
)
target_include_directories(winxnu_pal PUBLIC src)
target_link_libraries(winxnu_pal PUBLIC
    winxnu_common
    winxnu_darwin
    onecore
    synchronization
    ws2_32
    shell32
    ole32
    advapi32
)

add_executable(winxnu-broker
    src/broker/broker_main.cpp
)
target_link_libraries(winxnu-broker PRIVATE winxnu_pal)

add_library(winxnu_fs_images STATIC
    src/fs_images/block_device.cpp
    src/fs_images/codecs.cpp
    src/fs_images/aea_decrypt.cpp
    src/fs_images/xar_pkg.cpp
    src/fs_images/pbzx_cpio.cpp
    src/fs_images/udif_dmg.cpp
    src/fs_images/partition_map.cpp
    src/fs_images/apfs_reader.cpp
    src/fs_images/apfs_rw.cpp
    src/fs_images/hfsplus_reader.cpp
    src/fs_images/iso9660_reader.cpp
)
target_include_directories(winxnu_fs_images PUBLIC src)
target_link_libraries(winxnu_fs_images PUBLIC
    winxnu_common
    winxnu::zlib
    winxnu::bzip2
    winxnu::lzma
    winxnu::lzfse
    bcrypt
)

add_library(winxnu_jit_core STATIC
    src/jit/arm64_decode.cpp
    src/jit/pac_emu.cpp
    src/jit/interp.cpp
    src/jit/x64_emit.cpp
    src/jit/code_cache.cpp
    src/jit/flags.cpp
    src/jit/regalloc.cpp
    src/jit/neon_x64.cpp
    src/jit/tier1_jit.cpp
    src/jit/ir.cpp
    src/jit/tier2_opt.cpp
    src/jit/tier2_jit.cpp
    src/jit/aot_cache.cpp
    src/jit/runtime_glue.asm
)
target_include_directories(winxnu_jit_core PUBLIC src)
target_link_libraries(winxnu_jit_core PUBLIC winxnu_common bcrypt)

add_library(winxnu_shell_ext STATIC
    src/shell_ext/icns_decoder.cpp
    src/shell_ext/start_menu.cpp
    src/shell_ext/dmg_assoc.cpp
)
target_include_directories(winxnu_shell_ext PUBLIC src)
target_link_libraries(winxnu_shell_ext PUBLIC
    winxnu_common
    shell32
    ole32
    propsys
    user32
    advapi32
    uuid
)

# ---------------------------------------------------------------------------
# Phase 0 Tests & Probes
# ---------------------------------------------------------------------------
add_executable(test_common tests/common/test_common.cpp)
target_include_directories(test_common PRIVATE tests)
target_link_libraries(test_common PRIVATE winxnu_common)
add_test(NAME test_common COMMAND test_common)

add_executable(test_darwin_abi tests/kernel/test_darwin_abi.cpp)
target_include_directories(test_darwin_abi PRIVATE tests)
target_link_libraries(test_darwin_abi PRIVATE winxnu_darwin)
add_test(NAME test_darwin_abi COMMAND test_darwin_abi)

add_executable(probe_vm_placeholders tests/pal/probe_vm_placeholders.cpp)
target_link_libraries(probe_vm_placeholders PRIVATE winxnu_common onecore)
add_test(NAME probe_vm_placeholders COMMAND probe_vm_placeholders)

add_executable(probe_shm_futex tests/pal/probe_shm_futex.cpp)
target_link_libraries(probe_shm_futex PRIVATE winxnu_common onecore)
add_test(NAME probe_shm_futex COMMAND probe_shm_futex)

add_executable(probe_veh tests/pal/probe_veh.cpp)
target_link_libraries(probe_veh PRIVATE winxnu_common)
add_test(NAME probe_veh COMMAND probe_veh)

add_executable(probe_menubar_hwnd tests/pal/probe_menubar_hwnd.cpp)
target_link_libraries(probe_menubar_hwnd PRIVATE winxnu_common user32 dwmapi shcore)
add_test(NAME probe_menubar_hwnd COMMAND probe_menubar_hwnd)

# ---------------------------------------------------------------------------
# Phase 1 Wave 1A Tests
# ---------------------------------------------------------------------------
add_executable(test_pal_core tests/pal/test_pal_core.cpp)
target_include_directories(test_pal_core PRIVATE tests)
target_link_libraries(test_pal_core PRIVATE winxnu_pal)
add_test(NAME test_pal_core COMMAND test_pal_core)

add_executable(test_pal_io_fs tests/pal/test_pal_io_fs.cpp)
target_include_directories(test_pal_io_fs PRIVATE tests)
target_link_libraries(test_pal_io_fs PRIVATE winxnu_pal)
add_test(NAME test_pal_io_fs COMMAND test_pal_io_fs)

add_executable(test_fs_images tests/fs_images/test_fs_images.cpp)
target_include_directories(test_fs_images PRIVATE tests)
target_link_libraries(test_fs_images PRIVATE winxnu_fs_images)
add_test(NAME test_fs_images COMMAND test_fs_images)

add_executable(test_decoder_interp tests/jit/test_decoder_interp.cpp)
target_include_directories(test_decoder_interp PRIVATE tests)
target_link_libraries(test_decoder_interp PRIVATE winxnu_jit_core)
add_test(NAME test_decoder_interp COMMAND test_decoder_interp)

add_executable(test_x64_emit tests/jit/test_x64_emit.cpp)
target_include_directories(test_x64_emit PRIVATE tests)
target_link_libraries(test_x64_emit PRIVATE winxnu_jit_core)
add_test(NAME test_x64_emit COMMAND test_x64_emit)

# ---------------------------------------------------------------------------
# Phase 1 Wave 1B Tests
# ---------------------------------------------------------------------------
add_executable(test_jit_diff_fuzz tests/jit/test_jit_diff_fuzz.cpp)
target_include_directories(test_jit_diff_fuzz PRIVATE tests)
target_link_libraries(test_jit_diff_fuzz PRIVATE winxnu_jit_core)
add_test(NAME test_jit_diff_fuzz COMMAND test_jit_diff_fuzz)

add_executable(test_tier2_and_aot tests/jit/test_tier2_and_aot.cpp)
target_include_directories(test_tier2_and_aot PRIVATE tests)
target_link_libraries(test_tier2_and_aot PRIVATE winxnu_jit_core)
add_test(NAME test_tier2_and_aot COMMAND test_tier2_and_aot)

add_executable(test_apfs_rw tests/fs_images/test_apfs_rw.cpp)
target_include_directories(test_apfs_rw PRIVATE tests)
target_link_libraries(test_apfs_rw PRIVATE winxnu_fs_images)
add_test(NAME test_apfs_rw COMMAND test_apfs_rw)

add_executable(test_shell_ext tests/shell_ext/test_shell_ext.cpp)
target_include_directories(test_shell_ext PRIVATE tests)
target_link_libraries(test_shell_ext PRIVATE winxnu_shell_ext)
add_test(NAME test_shell_ext COMMAND test_shell_ext)

# ---------------------------------------------------------------------------
# Phase 2: XNU Kernel, Installer, Proc Host & CLI
# ---------------------------------------------------------------------------
add_library(winxnu_kernel STATIC
    src/kernel/identity.cpp
    src/kernel/commpage.cpp
    src/kernel/codesign.cpp
    src/kernel/loader.cpp
    src/kernel/ipc.cpp
    src/kernel/sem.cpp
    src/kernel/fileport.cpp
    src/kernel/mig.cpp
    src/kernel/mach.cpp
    src/kernel/trap.cpp
    src/kernel/dmg_vfs.cpp
    src/kernel/vfs_router.cpp
    src/kernel/bsd.cpp
    src/kernel/bsd_fs.cpp
    src/kernel/bsd_net.cpp
    src/kernel/bsd_sysctl.cpp
    src/kernel/proc.cpp
    src/kernel/threads.cpp
    src/kernel/kevent.cpp
    src/kernel/signals.cpp
    src/kernel/iokit.cpp
    src/kernel/iosurface.cpp
    src/kernel/dns_bridge.cpp
    src/kernel/net_bridge.cpp
)
target_include_directories(winxnu_kernel PUBLIC src)
target_link_libraries(winxnu_kernel PUBLIC
    winxnu_common
    winxnu_darwin
    winxnu_pal
    winxnu_fs_images
    winxnu_jit_core
    ws2_32
    iphlpapi
    bcrypt
)

add_library(winxnu_usb STATIC
    src/usb/usb_passthrough.cpp
)
target_include_directories(winxnu_usb PUBLIC src)
target_link_libraries(winxnu_usb PUBLIC
    winxnu_common
    winxnu_kernel
    setupapi
    cfgmgr32
)

add_library(winxnu_installer STATIC
    src/installer/disc_detect.cpp
    src/installer/registry_prep.cpp
    src/installer/cache_prep.cpp
    src/installer/root_config.cpp
    src/installer/updater.cpp
    src/installer/wizard_win32.cpp
)
target_include_directories(winxnu_installer PUBLIC src)
target_link_libraries(winxnu_installer PUBLIC
    winxnu_kernel
    winxnu_shell_ext
    comdlg32
    comctl32
    user32
    gdi32
)

add_executable(winxnu-proc src/proc_main/proc_main.cpp)
target_link_libraries(winxnu-proc PRIVATE winxnu_kernel)

add_executable(winxnu src/cli/cli_main.cpp src/app/winxnu.rc)
target_link_libraries(winxnu PRIVATE winxnu_installer winxnu_kernel winxnu_shell_ext winxnu_usb winxnu_audio winxnu_gpu)

# ---------------------------------------------------------------------------
# Phase 2 Tests
# ---------------------------------------------------------------------------
add_executable(test_loader_commpage tests/kernel/test_loader_commpage.cpp)
target_include_directories(test_loader_commpage PRIVATE tests)
target_link_libraries(test_loader_commpage PRIVATE winxnu_kernel)
add_test(NAME test_loader_commpage COMMAND test_loader_commpage)

add_executable(test_mach_ipc_mig tests/kernel/test_mach_ipc_mig.cpp)
target_include_directories(test_mach_ipc_mig PRIVATE tests)
target_link_libraries(test_mach_ipc_mig PRIVATE winxnu_kernel)
add_test(NAME test_mach_ipc_mig COMMAND test_mach_ipc_mig)

add_executable(test_bsd_vfs_dmg tests/kernel/test_bsd_vfs_dmg.cpp)
target_include_directories(test_bsd_vfs_dmg PRIVATE tests)
target_link_libraries(test_bsd_vfs_dmg PRIVATE winxnu_kernel)
add_test(NAME test_bsd_vfs_dmg COMMAND test_bsd_vfs_dmg)

add_executable(test_proc_kevent_iokit tests/kernel/test_proc_kevent_iokit.cpp)
target_include_directories(test_proc_kevent_iokit PRIVATE tests)
target_link_libraries(test_proc_kevent_iokit PRIVATE winxnu_kernel)
add_test(NAME test_proc_kevent_iokit COMMAND test_proc_kevent_iokit)

add_executable(test_installer tests/installer/test_installer.cpp)
target_include_directories(test_installer PRIVATE tests)
target_link_libraries(test_installer PRIVATE winxnu_installer)
add_test(NAME test_installer COMMAND test_installer)

# ---------------------------------------------------------------------------
# WinXNU Manager Native Windows App (winxnu-app.exe)
# ---------------------------------------------------------------------------
add_library(winxnu_app_lib STATIC
    src/app/app_settings.cpp
    src/app/manager_window.cpp
)
target_include_directories(winxnu_app_lib PUBLIC src)
target_link_libraries(winxnu_app_lib PUBLIC
    winxnu_installer
    winxnu_kernel
    winxnu_shell_ext
    winxnu_usb
    winxnu_audio
    comctl32
    comdlg32
    shell32
    ole32
    user32
    gdi32
    gdiplus
    dwmapi
    uxtheme
)
if(MSVC)
    target_link_options(winxnu_app_lib INTERFACE
        "/MANIFESTDEPENDENCY:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='amd64' publicKeyToken='6595b64144ccf1df' language='*'"
    )
endif()

add_executable(winxnu-app WIN32 src/app/app_main.cpp src/app/winxnu.rc)
target_link_libraries(winxnu-app PRIVATE winxnu_app_lib)

add_executable(test_winxnu_app tests/app/test_winxnu_app.cpp src/app/winxnu.rc)
target_include_directories(test_winxnu_app PRIVATE tests)
target_link_libraries(test_winxnu_app PRIVATE winxnu_app_lib)
add_test(NAME test_winxnu_app COMMAND test_winxnu_app)

# ---------------------------------------------------------------------------
# Phase 4: Rootless macOS Window Manager, CoreAnimation & MenuBar
# ---------------------------------------------------------------------------
add_library(winxnu_wm STATIC
    src/wm/window_table.cpp
    src/wm/display_mgr.cpp
    src/wm/skylight_mig.cpp
    src/wm/animation.cpp
    src/wm/ca_server.cpp
    src/wm/compositor.cpp
    src/wm/app_identity.cpp
    src/wm/input_bridge.cpp
    src/wm/win32_host.cpp
    src/wm/clipboard_dnd.cpp
    src/wm/menubar_win32.cpp
    src/wm/menubar_popup.cpp
)
target_include_directories(winxnu_wm PUBLIC src)
target_link_libraries(winxnu_wm PUBLIC
    winxnu_common
    winxnu_shell_ext
    user32
    gdi32
    gdiplus
    dwmapi
    shcore
    shell32
    ole32
    propsys
    uuid
)

add_executable(winxnu-wm src/wm_main/wm_main.cpp src/app/winxnu.rc)
target_link_libraries(winxnu-wm PRIVATE winxnu_wm)

add_executable(test_wm_and_animations tests/wm/test_wm_and_animations.cpp src/app/winxnu.rc)
target_include_directories(test_wm_and_animations PRIVATE tests)
target_link_libraries(test_wm_and_animations PRIVATE winxnu_wm)
add_test(NAME test_wm_and_animations COMMAND test_wm_and_animations)

# ---------------------------------------------------------------------------
# Phase 5: Vulkan GPU Host, WASAPI Audio Host & E2E Suite
# ---------------------------------------------------------------------------
add_library(winxnu_gpu STATIC
    src/gpu/vulkan_bridge.cpp
)
target_include_directories(winxnu_gpu PUBLIC src)
target_link_libraries(winxnu_gpu PUBLIC winxnu_common)

add_executable(winxnu-gpu-host src/gpu/gpu_host_main.cpp src/app/winxnu.rc)
target_link_libraries(winxnu-gpu-host PRIVATE winxnu_gpu)

add_library(winxnu_audio STATIC
    src/audio/wasapi_host.cpp
)
target_include_directories(winxnu_audio PUBLIC src)
target_link_libraries(winxnu_audio PUBLIC winxnu_common ole32 uuid)

add_executable(winxnu-audio-host src/audio/audio_host_main.cpp src/app/winxnu.rc)
target_link_libraries(winxnu-audio-host PRIVATE winxnu_audio)

add_executable(test_e2e_phase5 tests/e2e/test_e2e_phase5.cpp)
target_include_directories(test_e2e_phase5 PRIVATE tests)
target_link_libraries(test_e2e_phase5 PRIVATE winxnu_gpu winxnu_audio winxnu_kernel winxnu_usb)
add_test(NAME test_e2e_phase5 COMMAND test_e2e_phase5)
