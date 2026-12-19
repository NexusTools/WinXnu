# WinXNU Agent Rules (`AGENTS.md`)

This document defines machine-independent engineering rules for working in the
WinXNU repository.

## Build & Toolchain Standards
- Language: C++20 (`CMAKE_CXX_STANDARD 20`, `CMAKE_CXX_EXTENSIONS OFF`) with
  `ASM_MASM` enabled on Windows x64.
- Build system: CMake 3.22+ with the Ninja generator and presets defined in
  `CMakePresets.json` (`msvc-x64-debug`, `msvc-x64-release`).
- MSVC compiler flags: `/W4 /WX /permissive- /utf-8 /Zc:__cplusplus /EHsc`.
- Standard Win32 definitions: `WIN32_LEAN_AND_MEAN`, `NOMINMAX`,
  `_CRT_SECURE_NO_WARNINGS`, `WINVER=0x0A00`, `_WIN32_WINNT=0x0A00`.
- Keep all tracked files completely portable: never hardcode machine-specific
  paths, user directories, or local toolchain locations.

## Code Quality & Architecture Rules
- Zero warnings under `/W4 /WX` with `/permissive-`.
- Zero stubs, placeholder `TODO` implementations, or silent error swallowing.
- Prefer explicit error propagation via `winxnu::Status` and
  `winxnu::Result<T>` on hot paths rather than throwing exceptions.
- Use structured channel logging (`WINXNU_LOG`) instead of ad-hoc stdout/stderr
  printing. Check the atomic channel mask before formatting.
- Wire protocol structs in `src/common/protocol.h` must remain versioned POD
  types with `static_assert` size and alignment checks.

## Testing Rules
- All unit tests and PAL probes use the standalone header-only harness in
  `tests/test_harness.h` (`WINXNU_TEST`, `CHECK`, `REQUIRE`, `CHECK_EQ`,
  `REQUIRE_EQ`).
- Support `--filter=<substr>` for targeted test execution.
- Return exit code `1` on any failure and `0` only when every executed test
  passes.
- Keep tests deterministic, self-contained, and registered with CTest in
  `CMakeLists.txt`.
