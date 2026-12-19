#pragma once

#include <cstdint>
#include <type_traits>

namespace winxnu {

inline constexpr std::uint32_t kProtocolMagic   = 0x554E5857u; // "WXNU" little-endian
inline constexpr std::uint16_t kProtocolVersion = 1u;

struct BrokerMsgHeader {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint16_t kind;
    std::uint32_t payload_size;
    std::uint32_t sequence_id;
};
static_assert(std::is_standard_layout_v<BrokerMsgHeader>);
static_assert(std::is_trivially_copyable_v<BrokerMsgHeader>);
static_assert(sizeof(BrokerMsgHeader) == 16);
static_assert(alignof(BrokerMsgHeader) == 4);

struct WmMsgHeader {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint16_t opcode;
    std::uint32_t payload_size;
    std::uint32_t surface_id;
    std::uint64_t window_id;
};
static_assert(std::is_standard_layout_v<WmMsgHeader>);
static_assert(std::is_trivially_copyable_v<WmMsgHeader>);
static_assert(sizeof(WmMsgHeader) == 24);
static_assert(alignof(WmMsgHeader) == 8);

struct DmgMountReq {
    BrokerMsgHeader header;
    std::uint32_t flags;
    std::uint32_t path_len;
};
static_assert(std::is_standard_layout_v<DmgMountReq>);
static_assert(std::is_trivially_copyable_v<DmgMountReq>);
static_assert(sizeof(DmgMountReq) == 24);
static_assert(alignof(DmgMountReq) == 4);

struct DmgMountResp {
    BrokerMsgHeader header;
    std::int32_t status_code;
    std::uint32_t mount_id;
    std::uint32_t volume_path_len;
    std::uint32_t reserved;
};
static_assert(std::is_standard_layout_v<DmgMountResp>);
static_assert(std::is_trivially_copyable_v<DmgMountResp>);
static_assert(sizeof(DmgMountResp) == 32);
static_assert(alignof(DmgMountResp) == 4);

struct GpuMsgHeader {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint16_t opcode;
    std::uint32_t payload_size;
    std::uint32_t context_id;
    std::uint64_t fence_value;
};
static_assert(std::is_standard_layout_v<GpuMsgHeader>);
static_assert(std::is_trivially_copyable_v<GpuMsgHeader>);
static_assert(sizeof(GpuMsgHeader) == 24);
static_assert(alignof(GpuMsgHeader) == 8);

struct AudioMsgHeader {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint16_t opcode;
    std::uint32_t payload_size;
    std::uint32_t stream_id;
    std::uint32_t sample_rate;
    std::uint32_t frame_count;
};
static_assert(std::is_standard_layout_v<AudioMsgHeader>);
static_assert(std::is_trivially_copyable_v<AudioMsgHeader>);
static_assert(sizeof(AudioMsgHeader) == 24);
static_assert(alignof(AudioMsgHeader) == 4);

} // namespace winxnu
