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

enum class CameraMode
{
    Auto,
    Physical,
    Synthetic,
    Disabled,
};

struct PhysicalCameraInfo
{
    std::string friendlyName;
    std::string symbolicLink;
};

struct CameraStatusSnapshot
{
    std::string mode;
    std::vector<PhysicalCameraInfo> physicalCameras;
    bool activeStreaming{false};
    std::string activeSource;  // "physical" | "synthetic" | "none"
    std::string activeDeviceName;
    uint32_t activeWidth{0};
    uint32_t activeHeight{0};
    uint64_t physicalFrames{0};
    uint64_t syntheticFrames{0};
    std::string lastError;
};

/**
 * Multi-instance Named Pipe server on \\.\pipe\<hostGuid>\vsock-22359 streaming on-demand
 * Windows Media Foundation webcam NV12 frames (or deterministic animated NV12 synthetic fallback)
 * to the guest AIDL virtual Camera2 HAL. Physical camera is opened ONLY during active sessions.
 */
class CameraServer
{
public:
    CameraServer(std::wstring pipeName, CameraMode initialMode = CameraMode::Auto);
    ~CameraServer();

    CameraServer(const CameraServer&) = delete;
    CameraServer& operator=(const CameraServer&) = delete;

    void Start();
    void Stop();

    bool SetMode(const std::string& modeStr);
    std::string ModeString() const;
    CameraStatusSnapshot Snapshot() const;
    void ResetStats();

    static std::vector<PhysicalCameraInfo> EnumeratePhysicalCameras();

private:
    void AcceptLoop();
    void HandleClient(HANDLE pipe);

    std::wstring m_pipeName;
    std::atomic<bool> m_stop{false};
    std::atomic<int> m_activeClients{0};
    HANDLE m_stopEvent{nullptr};
    std::thread m_acceptThread;

    mutable std::mutex m_mutex;
    std::atomic<uint64_t> m_nextSessionId{1};
    uint64_t m_activeSessionId{0};
    CameraMode m_mode{CameraMode::Auto};
    std::vector<PhysicalCameraInfo> m_cachedCameras;
    bool m_activeStreaming{false};
    std::string m_activeSource{"none"};
    std::string m_activeDeviceName;
    uint32_t m_activeWidth{0};
    uint32_t m_activeHeight{0};
    uint64_t m_physicalFrames{0};
    uint64_t m_syntheticFrames{0};
    std::string m_lastError;
};

}  // namespace wsa::media
