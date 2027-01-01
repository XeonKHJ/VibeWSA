#pragma once

#include <cstdint>

namespace wsa::media {

constexpr uint32_t kVideoDecodeVsockPort = 22358;  // 0x5756
constexpr uint32_t kVideoMagic = 0x56415357u;      // 'WSAV'
constexpr uint32_t kMaxFrameBytes = 32u * 1024u * 1024u;

enum VideoCodecId : uint32_t {
    kCodecH264 = 1,
    kCodecHevc = 2,
    kCodecVp9 = 3,
    kCodecAv1 = 4,
};

enum VideoCmd : uint16_t {
    kVideoCmdOpen = 1,
    kVideoCmdDecode = 2,
    kVideoCmdFlush = 3,
    kVideoCmdDrain = 4,
    kVideoCmdClose = 5,

    kVideoRespOpenOk = 0x8001,
    kVideoRespFrame = 0x8002,
    kVideoRespDone = 0x8003,
    kVideoRespError = 0xFFFF,
};

enum VideoFlags : uint16_t {
    kVideoFlagCsd = 1u << 0,
    kVideoFlagEos = 1u << 1,
    kVideoFlagHwAccel = 1u << 2,
    kVideoFlagKeyframe = 1u << 3,
};

struct __attribute__((packed)) WsaVideoMsgHeader {
    uint32_t magic;
    uint16_t cmd;
    uint16_t flags;
    uint32_t width;
    uint32_t height;
    uint64_t timestampUs;
    uint32_t payloadLen;
    uint32_t aux;
};
static_assert(sizeof(WsaVideoMsgHeader) == 32, "WsaVideoMsgHeader must be 32 bytes");

}  // namespace wsa::media
