#pragma once

#include <cstdint>

namespace wsa::media
{

// Guest->Host AF_VSOCK ports exposed by crosvm as \\.\pipe\<hostGuid>\vsock-<port>
constexpr uint32_t kVideoDecodeVsockPort = 22358;  // 0x5756
constexpr uint32_t kCameraVsockPort = 22359;       // 0x5757

constexpr uint32_t kVideoMagic = 0x56415357u;  // 'WSAV'
constexpr uint32_t kCameraMagic = 0x43415357u; // 'WSAC'

constexpr uint32_t kMaxVideoInputBytes = 16u * 1024u * 1024u;
constexpr uint32_t kMaxFrameBytes = 32u * 1024u * 1024u;

enum VideoCodecId : uint32_t
{
    kCodecH264 = 1,
    kCodecHevc = 2,
    kCodecVp9 = 3,
    kCodecAv1 = 4,
};

enum VideoCmd : uint16_t
{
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

enum VideoFlags : uint16_t
{
    kVideoFlagCsd = 1u << 0,
    kVideoFlagEos = 1u << 1,
    kVideoFlagHwAccel = 1u << 2,
    kVideoFlagKeyframe = 1u << 3,
};

#pragma pack(push, 1)
struct WsaVideoMsgHeader
{
    uint32_t magic{kVideoMagic};
    uint16_t cmd{0};
    uint16_t flags{0};
    uint32_t width{0};
    uint32_t height{0};
    uint64_t timestampUs{0};
    uint32_t payloadLen{0};
    uint32_t aux{0};
};
#pragma pack(pop)
static_assert(sizeof(WsaVideoMsgHeader) == 32, "WsaVideoMsgHeader must be 32 bytes");

enum CameraCmd : uint16_t
{
    kCamCmdInfo = 1,
    kCamCmdStart = 2,
    kCamCmdGrab = 3,
    kCamCmdStop = 4,

    kCamRespInfo = 0x8001,
    kCamRespStarted = 0x8002,
    kCamRespFrame = 0x8003,
    kCamRespStopped = 0x8004,
    kCamRespError = 0xFFFF,
};

enum CameraFlags : uint16_t
{
    kCamFlagPhysical = 1u << 0,
    kCamFlagSynthetic = 1u << 1,
    kCamFlagDisabled = 1u << 2,
};

#pragma pack(push, 1)
struct WsaCameraMsgHeader
{
    uint32_t magic{kCameraMagic};
    uint16_t cmd{0};
    uint16_t flags{0};
    uint32_t width{0};
    uint32_t height{0};
    uint64_t timestampNs{0};
    uint32_t payloadLen{0};
    uint32_t frameSeq{0};
};
#pragma pack(pop)
static_assert(sizeof(WsaCameraMsgHeader) == 32, "WsaCameraMsgHeader must be 32 bytes");

}  // namespace wsa::media
