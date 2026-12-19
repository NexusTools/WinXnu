#pragma once

#include "fs_images/block_device.h"

#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace winxnu::fs {

enum class PartitionScheme : uint8_t {
    Raw = 0,
    Gpt,
    Apm,
};

struct PartitionInfo {
    uint32_t index = 0;
    std::string name;
    std::string type_name;              // e.g. "Apple_APFS", "Apple_HFS", or GPT type GUID string
    std::array<uint8_t, 16> type_guid{}; // populated for GPT
    uint64_t start_offset = 0;          // byte offset
    uint64_t length = 0;                // byte length
};

struct PartitionTable {
    PartitionScheme scheme = PartitionScheme::Raw;
    uint32_t block_size = 512;
    std::vector<PartitionInfo> partitions;

    // Return a SliceBlockDevice for the given partition.
    std::shared_ptr<BlockDevice> open_partition(const std::shared_ptr<BlockDevice>& disk, size_t idx) const;
};

// Parse GPT (EFI PART), Apple Partition Map (ER/PM), or fall back to raw partitionless view.
PartitionTable parse_partition_map(const std::shared_ptr<BlockDevice>& disk, std::string* out_err = nullptr);

} // namespace winxnu::fs
