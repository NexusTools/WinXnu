#include "fs_images/block_device.h"

#include <algorithm>
#include <cstring>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace winxnu::fs {

namespace {

std::string format_win32_error(DWORD err) {
    char buf[256] = {};
    DWORD n = FormatMessageA(
        FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr,
        err,
        MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT),
        buf,
        static_cast<DWORD>(sizeof(buf) - 1),
        nullptr);
    if (n == 0) {
        return "Win32 error " + std::to_string(err);
    }
    while (n > 0 && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' ')) {
        buf[--n] = '\0';
    }
    return std::string(buf, n);
}

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

} // namespace

bool BlockDevice::read_exact(uint64_t offset, void* out, size_t count, std::string* out_err) {
    if (count == 0) {
        return true;
    }
    uint8_t* dst = static_cast<uint8_t*>(out);
    size_t done = 0;
    while (done < count) {
        size_t n = read(offset + done, dst + done, count - done, out_err);
        if (n == 0) {
            if (out_err && out_err->empty()) {
                *out_err = "Unexpected EOF at offset " + std::to_string(offset + done);
            }
            return false;
        }
        done += n;
    }
    return true;
}

bool BlockDevice::read_bytes(uint64_t offset, size_t count, std::vector<uint8_t>& out, std::string* out_err) {
    out.resize(count);
    if (count == 0) {
        return true;
    }
    return read_exact(offset, out.data(), count, out_err);
}

// ---------------------------------------------------------------------------
// FileBlockDevice
// ---------------------------------------------------------------------------

FileBlockDevice::~FileBlockDevice() {
    if (handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE) {
        CloseHandle(static_cast<HANDLE>(handle_));
        handle_ = nullptr;
    }
}

std::shared_ptr<FileBlockDevice> FileBlockDevice::open(const std::string& path,
                                                       uint32_t block_size,
                                                       std::string* out_err) {
    std::wstring wpath = utf8_to_wide(path);
    if (wpath.empty() && !path.empty()) {
        if (out_err) {
            *out_err = "Failed to convert path to UTF-16";
        }
        return nullptr;
    }
    return open(wpath, block_size, out_err);
}

std::shared_ptr<FileBlockDevice> FileBlockDevice::open(const std::wstring& path,
                                                       uint32_t block_size,
                                                       std::string* out_err) {
    HANDLE h = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OVERLAPPED,
        nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        if (out_err) {
            *out_err = format_win32_error(GetLastError());
        }
        return nullptr;
    }

    LARGE_INTEGER li{};
    if (!GetFileSizeEx(h, &li)) {
        DWORD err = GetLastError();
        CloseHandle(h);
        if (out_err) {
            *out_err = format_win32_error(err);
        }
        return nullptr;
    }

    auto dev = std::make_shared<FileBlockDevice>();
    dev->handle_ = h;
    dev->size_ = static_cast<uint64_t>(li.QuadPart);
    dev->block_size_ = block_size == 0 ? 512u : block_size;
    return dev;
}

size_t FileBlockDevice::read(uint64_t offset, void* out, size_t count, std::string* out_err) {
    if (handle_ == nullptr || count == 0 || offset >= size_) {
        return 0;
    }

    const uint64_t avail = size_ - offset;
    const size_t to_read = static_cast<size_t>(std::min<uint64_t>(count, avail));

    HANDLE h = static_cast<HANDLE>(handle_);
    uint8_t* dst = static_cast<uint8_t*>(out);
    size_t total = 0;

    while (total < to_read) {
        const uint64_t cur_off = offset + total;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(to_read - total, 16u * 1024u * 1024u));

        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(cur_off & 0xFFFFFFFFu);
        ov.OffsetHigh = static_cast<DWORD>(cur_off >> 32);
        HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        if (!ev) {
            if (out_err) {
                *out_err = format_win32_error(GetLastError());
            }
            return total;
        }
        ov.hEvent = ev;

        DWORD bytes_read = 0;
        BOOL ok = ReadFile(h, dst + total, chunk, &bytes_read, &ov);
        if (!ok) {
            DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                ok = GetOverlappedResult(h, &ov, &bytes_read, TRUE);
                if (!ok) {
                    err = GetLastError();
                }
            }
            if (!ok) {
                CloseHandle(ev);
                if (err == ERROR_HANDLE_EOF) {
                    return total;
                }
                if (out_err) {
                    *out_err = format_win32_error(err);
                }
                return total;
            }
        }
        CloseHandle(ev);

        if (bytes_read == 0) {
            break;
        }
        total += bytes_read;
    }

    return total;
}

// ---------------------------------------------------------------------------
// MemoryBlockDevice
// ---------------------------------------------------------------------------

MemoryBlockDevice::MemoryBlockDevice(std::vector<uint8_t> data, uint32_t block_size)
    : data_(std::move(data)), block_size_(block_size == 0 ? 512u : block_size) {}

MemoryBlockDevice::MemoryBlockDevice(const uint8_t* data, size_t size, uint32_t block_size)
    : data_(data, data + size), block_size_(block_size == 0 ? 512u : block_size) {}

size_t MemoryBlockDevice::read(uint64_t offset, void* out, size_t count, std::string* /*out_err*/) {
    if (count == 0 || offset >= data_.size()) {
        return 0;
    }
    const size_t avail = static_cast<size_t>(data_.size() - offset);
    const size_t to_read = std::min(count, avail);
    std::memcpy(out, data_.data() + offset, to_read);
    return to_read;
}

// ---------------------------------------------------------------------------
// SliceBlockDevice
// ---------------------------------------------------------------------------

SliceBlockDevice::SliceBlockDevice(std::shared_ptr<BlockDevice> base,
                                   uint64_t offset,
                                   uint64_t length,
                                   uint32_t block_size)
    : base_(std::move(base)),
      offset_(offset),
      length_(length),
      block_size_(block_size != 0 ? block_size : (base_ ? base_->block_size() : 512u)) {
    if (base_ && offset_ <= base_->size()) {
        length_ = std::min(length_, base_->size() - offset_);
    } else {
        length_ = 0;
    }
}

size_t SliceBlockDevice::read(uint64_t offset, void* out, size_t count, std::string* out_err) {
    if (!base_ || count == 0 || offset >= length_) {
        return 0;
    }
    const size_t to_read = static_cast<size_t>(std::min<uint64_t>(count, length_ - offset));
    return base_->read(offset_ + offset, out, to_read, out_err);
}

// ---------------------------------------------------------------------------
// LruBlockCache
// ---------------------------------------------------------------------------

LruBlockCache::LruBlockCache(size_t max_entries, uint64_t block_size)
    : max_entries_(max_entries), block_size_(block_size) {}

bool LruBlockCache::get(uint64_t block_index, std::vector<uint8_t>& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = index_.find(block_index);
    if (it == index_.end()) {
        ++misses_;
        return false;
    }
    ++hits_;
    entries_.splice(entries_.begin(), entries_, it->second);
    out = it->second->second;
    return true;
}

void LruBlockCache::put(uint64_t block_index, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> copy = data;
    put(block_index, std::move(copy));
}

void LruBlockCache::put(uint64_t block_index, std::vector<uint8_t>&& data) {
    if (max_entries_ == 0) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = index_.find(block_index);
    if (it != index_.end()) {
        it->second->second = std::move(data);
        entries_.splice(entries_.begin(), entries_, it->second);
        return;
    }
    if (entries_.size() >= max_entries_) {
        auto last = entries_.back();
        index_.erase(last.first);
        entries_.pop_back();
    }
    entries_.emplace_front(block_index, std::move(data));
    index_[block_index] = entries_.begin();
}

void LruBlockCache::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
    index_.clear();
}

size_t LruBlockCache::size() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

uint64_t LruBlockCache::hits() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return hits_;
}

uint64_t LruBlockCache::misses() const noexcept {
    std::lock_guard<std::mutex> lock(mutex_);
    return misses_;
}

} // namespace winxnu::fs
