<p align="center"><img src="logo.svg" alt="WinXNU Banner" width="960" /></p>

# WinXNU

WinXNU is a native, rootless Apple Silicon macOS compatibility and execution environment for Windows x64. It runs macOS applications directly on Windows without a virtual machine by translating XNU syscalls, Mach IPC, and ARM64e binaries onto Win32/NT primitives, DirectComposition/Vulkan presentation, and a single-file sparse read/write APFS container.

---

## Architecture Overview

```mermaid
flowchart TD
    UI["Windows Desktop (Explorer, Taskbar, Start Menu)"]
    APP["winxnu-app.exe (Manager & Settings GUI)"]
    CLI["winxnu.exe (CLI & First-Run Setup Wizard)"]
    BROKER["winxnu-broker.exe (Session, IPC & Lifecycle Broker)"]
    WM["winxnu-wm.exe (Rootless macOS Window Manager + MenuBar)"]
    PROC["winxnu-proc.exe (Guest Process Host: XNU + ARM64e JIT)"]
    GPU["winxnu-gpu-host.exe (Metal -> Vulkan / DComp Presenter)"]
    AUDIO["winxnu-audio-host.exe (CoreAudio -> WASAPI Host)"]
    APFS["winxnu-root.apfs (Single-File Sparse RW APFS Container)"]
    VFS["Unified VFS (Profile Overlay + Configurable /Windows Drives)"]

    UI --> CLI
    UI --> APP
    UI --> WM
    CLI --> BROKER
    APP --> BROKER
    BROKER --> PROC
    BROKER --> WM
    BROKER --> GPU
    BROKER --> AUDIO
    PROC --> APFS
    PROC --> VFS
    PROC --> GPU
    PROC --> AUDIO
```

---

## Key Features

- **Direct XNU Kernel Translation**: In-process Mach IPC, MIG dispatch, BSD syscalls, `kevent`, signals, `IOKit`, `IOSurface`, and Mach-O loader running directly on Windows x64 threads.
- **Tier 0/1/2 ARM64 -> x64 JIT + Rosetta AOT Cache**: Fast interpreter bootstrap (Tier 0), baseline block JIT (Tier 1), optimizing hot-path JIT (Tier 2), and persistent ahead-of-time translation cache.
- **Native Rootless macOS Window Manager**: CoreAnimation/VSync frame pacing, floating focus-gated macOS menu bar, native Win32/DComp window surfaces, and per-app Windows taskbar icons decoded from `.icns`.
- **Single-File Auto-Expanding Sparse RW APFS Image**: Dual-superblock crash-safe container (`winxnu-root.apfs`) with System, Cryptex, Data, Preboot, Update, and Recovery volumes, CoW `clonefile`, xattrs, and atomic named snapshots.
- **Unified Windows Profile Overlay & Configurable `/Windows` Drives Mount**: Seamless home-folder integration plus per-drive visibility (`visible`/`hidden`), access mode (`ro`/`rw`), and `/Volumes/<Letter>` exposure.
- **Kernel-Native DMG Mounting & `.dmg` Explorer Handler**: Random-access UDIF (`.dmg`), `.sparseimage`, HFS+, APFS, and ISO 9660 readers with optional HKCU Explorer context-menu integration (`Mount`, `Unmount`, `Install App(s)`).
- **M6 Mac mini Identity**: Consistent guest hardware identity (`Mac18,5`, `A3534`, `Apple M6`, desktop form factor, `syscfg-v2-data` registry header).
- **In-Guest Software Update & Simulated Reboot**: Atomic pre-update APFS snapshot, System/Cryptex update preserving `Data` and `/Applications`, automatic rollback on error, and simulated reboot state machine without rebooting Windows.
- **WinXNU Manager App**: Dedicated native Windows control panel (`winxnu-app.exe`) for drive exposure, session status, updates, and Start Menu shortcut management.
- **Host Networking Bridge**: Windows Ethernet/Wi-Fi/VPN adapter enumeration (`GetAdaptersAddresses`, optional `wlanapi.dll`), `GetAddrInfoW` DNS resolution, and Darwin BSD sockets (`en0`, `lo0`).
- **WASAPI Audio Bridge**: Native Windows Core Audio render & capture endpoints and 48 kHz stereo float32 shared-mode playback (`winxnu-audio-host.exe --probe` / `--test-tone`).
- **USB Host Device Passthrough**: SetupAPI enumeration, per-device `VID:PID` rules (`state/usb.conf`), HID safety toggle, IOKit `IOUSBHostDevice` registration, `winxnu usb list|set` CLI, and the Manager App's **Devices & USB** tab.

---

## Requirements

- **OS**: Windows 10 (1809+) or Windows 11, x64.
- **Hardware**: x64 CPU with SSE4.2/AVX2 recommended; DirectComposition-capable GPU (Vulkan 1.2+ optional for hardware acceleration).
- **Installer Media**: User-supplied Apple Silicon macOS installer source (`.pkg`, `.dmg`, `.iso`, `.ipsw`, or mounted `Install macOS *.app`).
- **Build Toolchain** (for building from source): Visual Studio 2022 (MSVC v143, C++20), CMake 3.24+, Ninja, and optionally WiX Toolset v4/v5 for `.msi` packaging.

---

## Installing via MSI

Download and run `WinXNU-<version>-x64.msi`. The installer places all 7 WinXNU binaries, icons, and documentation into `Program Files\WinXNU`, adds that folder to `PATH`, and creates the `Programs\WinXnu\WinXNU Settings` Start Menu shortcut.

---

## Building from Source

```powershell
cmake --preset win-x64-release
cmake --build --preset win-x64-release
ctest --preset win-x64-release --output-on-failure
```

To build the `.msi` installer package (requires WiX Toolset v4/v5 with `WixToolset.UI.wixext`):

```powershell
pwsh packaging/build_msi.ps1 -BuildDir build/win-x64-release -Version 0.1.0-beta.1 -OutDir dist
```

---

## CLI Reference (`winxnu`)

| Command | Description |
| :--- | :--- |
| `winxnu` | Launch `winxnu-app.exe` (or First-Run Setup Wizard if not found) |
| `winxnu app` | Launch the WinXNU Settings & Control App |
| `winxnu install --disc <path> --apfs <dir> [opts]` | Install macOS root into sparse `<dir>\winxnu-root.apfs` |
| `winxnu drives list [--config <path>]` | List logical Windows drives, visibility, access mode, and mounts |
| `winxnu drives set --config <path> [opts]` | Update drive exposure policy (`--mount`, `--visible`, `--hide`, `--ro`, `--rw`, `--default-visible`, `--default-ro`, `--expose-in-volumes`) |
| `winxnu update --disc <path> --apfs <file>` | Apply atomic macOS Software Update with snapshot rollback |
| `winxnu reboot` | Run the simulated guest reboot state machine |
| `winxnu mount <dmg>` | Validate and mount a `.dmg` image |
| `winxnu unmount <path>` | Unmount a mounted image path |
| `winxnu run <app_or_bin>` | Launch a guest app or binary |
| `winxnu sync-shortcuts` | Sync Start Menu shortcuts under `Programs\WinXnu\` |
| `winxnu ps` | List active guest processes |
| `winxnu stop` | Stop the running guest session |
| `winxnu doctor` | Inspect host environment and installation status |

Install flags: `--register-dmg`, `--no-start-menu`, `--windows-mount <path>`, `--drives-visible <list>`, `--drives-hide <list>`, `--drives-ro <list>`, `--drives-rw <list>`.

---

## Configuration (`drives.conf` & `settings.conf`)

Stored under `<apfs_dir>\state\`:

- **`drives.conf`**: Key/value policy controlling which Windows drives are mounted under the configured prefix (default `/mnt`), whether they are read-only or read-write, and whether visible drives also appear under `/Volumes/<Letter>`.
- **`settings.conf`**: Session defaults including GPU backend (`SoftwareDComp` or `Vulkan`), native window framing, library isolation, and `.dmg` mount-and-open behavior.
- **`registry.bin` & `identity.kv`**: Binary `syscfg-v2-data` hardware registry and human-readable `Mac18,5` identity metadata.

---

## Testing & Fuzzing

Run all unit and integration tests via CTest after building:

```powershell
ctest --preset win-x64-release --output-on-failure
```

Individual test executables support `--filter=<substring>` to focus on specific suites (for example, installer, Start Menu, APFS, XAR/pbzx/cpio, UDIF DMG, JIT, and Mach-O loader tests).

---

## Repository Layout

- `src/common/` — Status/Result types, configuration, and `drives.conf` serialization.
- `src/pal/` — Windows PAL (SHM arena, VM space, unified VFS, event loop, broker client).
- `src/fs_images/` — Sparse RW APFS container, XAR, pbzx/cpio, UDIF DMG, and ISO 9660 readers.
- `src/jit/` — Tier 0/1/2 ARM64e -> x64 JIT and AOT cache.
- `src/kernel/` — XNU syscall, Mach IPC, MIG, BSD, VFS router, IOKit, IOSurface, and loader subsystems.
- `src/wm/` — Rootless macOS window manager, CoreAnimation/VSync, and floating menu bar.
- `src/shell_ext/` — `.icns` decoder, Start Menu `.lnk` manager, and HKCU `.dmg` handler.
- `src/installer/` — Disc detector, `registry.bin` / `identity.kv` prep, `dyld` cache validator, sparse APFS root config, updater, and Win32 First-Run Setup Wizard.
- `src/cli/` & `src/proc_main/` — `winxnu.exe` CLI and `winxnu-proc.exe` guest process host.
- `packaging/` — WiX v4/v5 `.msi` definition, license RTF, and build script.
- `tests/` — Unit and integration test suites using `tests/test_harness.h`.

---

## Credits

WinXNU draws architectural inspiration from:

- [`tiann/idroid`](https://github.com/tiann/idroid)
- [`reims-vgpu`](https://github.com/reims-vgpu)
- [`metal2vulkan`](https://github.com/metal2vulkan)

---

## License

WinXNU is licensed under the **GNU General Public License v3.0 or later (`GPL-3.0-or-later`)**. See [LICENSE](LICENSE) for full terms.
