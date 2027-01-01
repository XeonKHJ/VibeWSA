#pragma once

#include <cstdint>

namespace wsa::camera {

constexpr uint32_t kCameraVsockPort = 22359;  // 0x5757
constexpr uint32_t kCameraMagic = 0x43415357u; // 'WSAC'
constexpr uint32_t kMaxCamFrameBytes = 16u * 1024u * 1024u;

enum CameraCmd : uint16_t {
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

enum CameraFlags : uint16_t {
    kCamFlagPhysical = 1u << 0,
    kCamFlagSynthetic = 1u << 1,
    kCamFlagDisabled = 1u << 2,
};

struct __attribute__((packed)) WsaCameraMsgHeader {
    uint32_t magic;
    uint16_t cmd;
    uint16_t flags;
    uint32_t width;
    uint32_t height;
    uint64_t timestampNs;
    uint32_t payloadLen;
    uint32_t frameSeq;
};
static_assert(sizeof(WsaCameraMsgHeader) == 32, "WsaCameraMsgHeader must be 32 bytes");

}  // namespace wsa::camera
