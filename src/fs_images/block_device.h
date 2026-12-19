#pragma once

#include <cstddef>
#include <cstdint>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace winxnu::fs {

class BlockDevice {
public:
    virtual ~BlockDevice() = default;

    // Total logical byte size of the device.
    virtual uint64_t size() const noexcept = 0;

    // Preferred block/sector size (typically 512 or 4096).
    virtual uint32_t block_size() const noexcept { return 512; }

    // Positional read. Reads up to `count` bytes starting at `offset` into `out`.
    // Returns number of bytes actually read, or 0 on EOF/error.
    // If `out_err` is non-null, it is populated on error.
    virtual size_t read(uint64_t offset, void* out, size_t count, std::string* out_err = nullptr) = 0;

    // Helper: read exact `count` bytes, returning false if short read or error.
    bool read_exact(uint64_t offset, void* out, size_t count, std::string* out_err = nullptr);

    // Helper: read exact `count` bytes into a vector.
    bool read_bytes(uint64_t offset, size_t count, std::vector<uint8_t>& out, std::string* out_err = nullptr);
};

// Positional Win32 OVERLAPPED file reader (thread-safe).
class FileBlockDevice final : public BlockDevice {
public:
    FileBlockDevice() = default;
    ~FileBlockDevice() override;

    FileBlockDevice(const FileBlockDevice&) = delete;
    FileBlockDevice& operator=(const FileBlockDevice&) = delete;

    static std::shared_ptr<FileBlockDevice> open(const std::string& path,
                                                 uint32_t block_size = 512,
                                                 std::string* out_err = nullptr);
    static std::shared_ptr<FileBlockDevice> open(const std::wstring& path,
                                                 uint32_t block_size = 512,
                                                 std::string* out_err = nullptr);

    uint64_t size() const noexcept override { return size_; }
    uint32_t block_size() const noexcept override { return block_size_; }
    size_t read(uint64_t offset, void* out, size_t count, std::string* out_err = nullptr) override;

private:
    void* handle_ = nullptr; // HANDLE
    uint64_t size_ = 0;
    uint32_t block_size_ = 512;
};

// Read-only in-memory block device.
class MemoryBlockDevice final : public BlockDevice {
public:
    explicit MemoryBlockDevice(std::vector<uint8_t> data, uint32_t block_size = 512);
    MemoryBlockDevice(const uint8_t* data, size_t size, uint32_t block_size = 512);

    uint64_t size() const noexcept override { return data_.size(); }
    uint32_t block_size() const noexcept override { return block_size_; }
    size_t read(uint64_t offset, void* out, size_t count, std::string* out_err = nullptr) override;

    const std::vector<uint8_t>& buffer() const noexcept { return data_; }

private:
    std::vector<uint8_t> data_;
    uint32_t block_size_ = 512;
};

// Sub-range view over another BlockDevice.
class SliceBlockDevice final : public BlockDevice {
public:
    SliceBlockDevice(std::shared_ptr<BlockDevice> base,
                     uint64_t offset,
                     uint64_t length,
                     uint32_t block_size = 0);

    uint64_t size() const noexcept override { return length_; }
    uint32_t block_size() const noexcept override { return block_size_; }
    size_t read(uint64_t offset, void* out, size_t count, std::string* out_err = nullptr) override;

private:
    std::shared_ptr<BlockDevice> base_;
    uint64_t offset_ = 0;
    uint64_t length_ = 0;
    uint32_t block_size_ = 512;
};

// Thread-safe fixed-block-size LRU cache.
class LruBlockCache {
public:
    LruBlockCache(size_t max_entries, uint64_t block_size);

    // Look up a block. If present, copies block data into `out` and marks MRU.
    bool get(uint64_t block_index, std::vector<uint8_t>& out);

    // Insert or update a block in the cache.
    void put(uint64_t block_index, const std::vector<uint8_t>& data);
    void put(uint64_t block_index, std::vector<uint8_t>&& data);

    void clear();

    size_t size() const;
    size_t capacity() const noexcept { return max_entries_; }
    uint64_t block_size() const noexcept { return block_size_; }
    uint64_t hits() const noexcept;
    uint64_t misses() const noexcept;

private:
    using ListType = std::list<std::pair<uint64_t, std::vector<uint8_t>>>;
    size_t max_entries_;
    uint64_t block_size_;
    mutable std::mutex mutex_;
    ListType entries_;
    std::unordered_map<uint64_t, ListType::iterator> index_;
    mutable uint64_t hits_ = 0;
    mutable uint64_t misses_ = 0;
};

} // namespace winxnu::fs
