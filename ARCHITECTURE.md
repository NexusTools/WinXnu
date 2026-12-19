# WinXNU Architecture

WinXNU is a native Windows x64 translation layer for running ARM64 macOS
applications directly on Windows NT without a full virtual machine. The design
is organized into six core pillars.

## 1. XNU Translation Kernel (`winxnu_darwin`)
Translates Darwin/XNU syscalls, Mach traps, Mach ports, and BSD process/thread
primitives onto native Windows NT synchronization, virtual memory, and IPC
objects.

## 2. ARM64-to-x64 JIT Translator
A Rosetta-like dynamic binary translator that lowers ARM64 (AArch64) basic
blocks into native x64 machine code, handles ABI register mapping and flag
semantics, and integrates with Windows Structured/Vectored Exception Handling
for traps and signal delivery.

## 3. WindowServer Override & Desktop Integration
Replaces macOS WindowServer with a native Win32 compositor bridge:
- Each macOS application gets its own Windows taskbar entry and window lifecycle.
- A floating, focus-gated macOS MenuBar tracks the currently active translated
  application window and mirrors its menu structure.
- Backed by software/DirectComposition (`SoftwareDComp`) or Vulkan rendering.

## 4. Unified Windows <-> macOS VFS
Maps POSIX/Darwin filesystem paths onto the host Windows filesystem with an
isolated per-session `~/Library` directory (`isolate_library = true` by default)
so translated applications cannot pollute host configuration state.

## 5. Kernel-Native DMG Mounting & Shell Handler
Implements in-kernel `.dmg` image mounting with IPC request/response headers
(`DmgMountReq` / `DmgMountResp`) and an optional per-user (`HKCU`) `.dmg` shell
handler for double-click mount-and-open workflows.

## 6. First-Run Installer Disc Wizard
Provides a guided first-run experience for importing required macOS runtime
assets from user-supplied installer media into the WinXNU session root.
