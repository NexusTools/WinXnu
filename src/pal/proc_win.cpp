#include "pal/proc_win.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <vector>

namespace winxnu::pal {
namespace {

std::wstring utf8_to_wide(std::string_view s) {
    if (s.empty()) {
        return {};
    }
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) {
        return {};
    }
    std::wstring out(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

std::wstring quote_arg(const std::wstring& arg) {
    if (arg.empty()) {
        return L"\"\"";
    }
    if (arg.find_first_of(L" \t\"") == std::wstring::npos) {
        return arg;
    }
    std::wstring out = L"\"";
    std::size_t backslashes = 0;
    for (wchar_t ch : arg) {
        if (ch == L'\\') {
            ++backslashes;
        } else if (ch == L'"') {
            out.append(backslashes * 2 + 1, L'\\');
            out.push_back(L'"');
            backslashes = 0;
        } else {
            out.append(backslashes, L'\\');
            backslashes = 0;
            out.push_back(ch);
        }
    }
    out.append(backslashes * 2, L'\\');
    out.push_back(L'"');
    return out;
}

} // namespace

void SpawnedProcess::close() noexcept {
    if (thread_handle != nullptr) {
        CloseHandle(static_cast<HANDLE>(thread_handle));
        thread_handle = nullptr;
    }
    if (process_handle != nullptr) {
        CloseHandle(static_cast<HANDLE>(process_handle));
        process_handle = nullptr;
    }
    pid = 0;
    tid = 0;
}

Result<SpawnedProcess> spawn_process(const SpawnProcessOptions& opts) {
    if (opts.executable_path.empty()) {
        return Status::Error(ErrorCode::InvalidArgument, "executable_path must not be empty");
    }

    const std::wstring wexe = utf8_to_wide(opts.executable_path);
    std::wstring cmdline = quote_arg(wexe);
    for (const auto& arg : opts.args) {
        cmdline.push_back(L' ');
        cmdline.append(quote_arg(utf8_to_wide(arg)));
    }

    std::wstring wcwd;
    const wchar_t* cwd_ptr = nullptr;
    if (!opts.working_dir.empty()) {
        wcwd = utf8_to_wide(opts.working_dir);
        cwd_ptr = wcwd.c_str();
    }

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};

    DWORD flags = CREATE_UNICODE_ENVIRONMENT;
    if (opts.suspended) {
        flags |= CREATE_SUSPENDED;
    }

    if (!CreateProcessW(
            wexe.c_str(),
            cmdline.data(),
            nullptr,
            nullptr,
            opts.inherit_handles ? TRUE : FALSE,
            flags,
            nullptr,
            cwd_ptr,
            &si,
            &pi)) {
        return Status::Error(ErrorCode::OsError, "CreateProcessW failed", GetLastError());
    }

    SpawnedProcess result{};
    result.process_handle = pi.hProcess;
    result.thread_handle = pi.hThread;
    result.pid = static_cast<std::uint32_t>(pi.dwProcessId);
    result.tid = static_cast<std::uint32_t>(pi.dwThreadId);
    return result;
}

Result<void*> duplicate_handle_to(void* target_process,
                                  void* source_handle,
                                  std::uint32_t desired_access,
                                  bool same_access,
                                  bool inherit) {
    if (target_process == nullptr || source_handle == nullptr) {
        return Status::Error(ErrorCode::InvalidArgument, "Invalid handle argument");
    }
    HANDLE dup = nullptr;
    const DWORD options = same_access ? DUPLICATE_SAME_ACCESS : 0;
    if (!DuplicateHandle(
            GetCurrentProcess(),
            static_cast<HANDLE>(source_handle),
            static_cast<HANDLE>(target_process),
            &dup,
            static_cast<DWORD>(desired_access),
            inherit ? TRUE : FALSE,
            options)) {
        return Status::Error(ErrorCode::OsError, "DuplicateHandle (to) failed", GetLastError());
    }
    return static_cast<void*>(dup);
}

Result<void*> duplicate_handle_from(void* source_process,
                                    void* source_handle,
                                    std::uint32_t desired_access,
                                    bool same_access,
                                    bool inherit) {
    if (source_process == nullptr || source_handle == nullptr) {
        return Status::Error(ErrorCode::InvalidArgument, "Invalid handle argument");
    }
    HANDLE dup = nullptr;
    const DWORD options = same_access ? DUPLICATE_SAME_ACCESS : 0;
    if (!DuplicateHandle(
            static_cast<HANDLE>(source_process),
            static_cast<HANDLE>(source_handle),
            GetCurrentProcess(),
            &dup,
            static_cast<DWORD>(desired_access),
            inherit ? TRUE : FALSE,
            options)) {
        return Status::Error(ErrorCode::OsError, "DuplicateHandle (from) failed", GetLastError());
    }
    return static_cast<void*>(dup);
}

Status fork_snapshot_vmas(void* child_process, const std::vector<VmaEntry>& parent_vmas) {
    if (child_process == nullptr) {
        return Status::Error(ErrorCode::InvalidArgument, "child_process must not be null");
    }
    HANDLE child = static_cast<HANDLE>(child_process);

    std::vector<std::uint8_t> copy_buf;
    for (const auto& vma : parent_vmas) {
        if (vma.size == 0) {
            continue;
        }
        if (vma.kind == VmaKind::Anonymous) {
            void* remote = VirtualAllocEx(
                child,
                reinterpret_cast<void*>(vma.base),
                vma.size,
                MEM_RESERVE | MEM_COMMIT,
                PAGE_READWRITE);
            if (remote == nullptr) {
                return Status::Error(ErrorCode::OsError, "VirtualAllocEx in child failed", GetLastError());
            }

            // Copy contents in chunks.
            constexpr std::size_t kChunk = 64ULL * 1024ULL;
            if (copy_buf.size() < kChunk) {
                copy_buf.resize(kChunk);
            }
            std::size_t offset = 0;
            while (offset < vma.size) {
                const std::size_t to_copy = (vma.size - offset < kChunk) ? (vma.size - offset) : kChunk;
                SIZE_T bytes_read = 0;
                if (!ReadProcessMemory(
                        GetCurrentProcess(),
                        reinterpret_cast<const void*>(vma.base + offset),
                        copy_buf.data(),
                        to_copy,
                        &bytes_read)) {
                    return Status::Error(ErrorCode::OsError, "ReadProcessMemory parent VMA failed", GetLastError());
                }
                SIZE_T bytes_written = 0;
                if (!WriteProcessMemory(
                        child,
                        reinterpret_cast<void*>(vma.base + offset),
                        copy_buf.data(),
                        bytes_read,
                        &bytes_written)) {
                    return Status::Error(ErrorCode::OsError, "WriteProcessMemory child VMA failed", GetLastError());
                }
                offset += to_copy;
            }

            DWORD old_prot = 0;
            if (!VirtualProtectEx(
                    child,
                    remote,
                    vma.size,
                    static_cast<DWORD>(vm_prot_to_win32(vma.prot)),
                    &old_prot)) {
                return Status::Error(ErrorCode::OsError, "VirtualProtectEx child VMA failed", GetLastError());
            }
        } else if (vma.kind == VmaKind::Section && vma.section_handle != nullptr) {
            void* view = MapViewOfFile3(
                static_cast<HANDLE>(vma.section_handle),
                child,
                reinterpret_cast<void*>(vma.base),
                vma.section_offset,
                vma.size,
                0,
                static_cast<ULONG>(vm_prot_to_win32(vma.prot)),
                nullptr,
                0);
            if (view == nullptr) {
                return Status::Error(ErrorCode::OsError, "MapViewOfFile3 section into child failed", GetLastError());
            }
        }
    }

    return Status::Ok();
}

} // namespace winxnu::pal
