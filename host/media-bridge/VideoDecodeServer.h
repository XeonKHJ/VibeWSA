#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace wsa::media
{

struct VideoDecoderCaps
{
    std::string adapterName;
    bool h264Hw{false};
    bool hevcHw{false};
    bool vp9Hw{false};
    bool av1Hw{false};
    std::string h264Mft;
    std::string hevcMft;
    std::string vp9Mft;
    std::string av1Mft;
};

struct VideoDecodeStats
{
    uint64_t totalSessions{0};
    uint64_t activeSessions{0};
    uint64_t totalFramesDecoded{0};
    uint64_t hwSurfaceFrames{0};
    uint64_t swFallbackFrames{0};
    uint64_t totalHostDecodeUs{0};
    uint64_t h264Frames{0};
    uint64_t hevcFrames{0};
    uint64_t vp9Frames{0};
    uint64_t av1Frames{0};
    uint32_t lastWidth{0};
    uint32_t lastHeight{0};
    std::string lastCodec;
    std::string lastMftName;
};

/**
 * Multi-instance Named Pipe server on \\.\pipe\<hostGuid>\vsock-22358 serving D3D11VA/DXVA
 * hardware video decoding (H.264 / HEVC / VP9 / AV1) to the guest Codec2 HAL.
 */
class VideoDecodeServer
{
public:
    explicit VideoDecodeServer(std::wstring pipeName);
    ~VideoDecodeServer();

    VideoDecodeServer(const VideoDecodeServer&) = delete;
    VideoDecodeServer& operator=(const VideoDecodeServer&) = delete;

    void Start();
    void Stop();

    VideoDecoderCaps Caps() const;
    VideoDecodeStats Stats() const;
    void ResetStats();

private:
    void ProbeCapabilities();
    void AcceptLoop();
    void HandleClient(HANDLE pipe);

    std::wstring m_pipeName;
    std::atomic<bool> m_stop{false};
    HANDLE m_stopEvent{nullptr};
    std::thread m_acceptThread;

    mutable std::mutex m_capsMutex;
    VideoDecoderCaps m_caps;

    mutable std::mutex m_statsMutex;
    VideoDecodeStats m_stats;
};

}  // namespace wsa::media
