#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

struct VmConfig
{
    std::filesystem::path runtimeDir;
    std::filesystem::path imageDir;
    std::filesystem::path diskDir;
    std::filesystem::path addonsDir;
    std::filesystem::path logDir;
    std::filesystem::path mediaBridgeExe;
    std::string cameraMode = "auto";
    uint32_t cpus = 4;
    uint32_t memMb = 4096;
    bool enableAudio = true;
    bool enableAudioCapture = true;
    bool enableConsolePipe = false;
};

struct RamSnapshot
{
    uint32_t processCount{};
    double workingSetMb{};
    double privateCommitMb{};
};

/**
 * Supervises a single persistent WHP crosvm.exe process tree under Medium Integrity.
 * Uses a Windows Job Object (KILL_ON_JOB_CLOSE) so no orphan VM processes leak on crash,
 * and exposes the four per-VM Named Pipes (vm-control, vsock-22355, wsa-display-ctrl, wsa-zerocopy).
 */
class VmSupervisor
{
public:
    explicit VmSupervisor(VmConfig config);
    ~VmSupervisor();

    void Start();
    int Stop(std::chrono::seconds timeout = std::chrono::seconds(45));
    bool IsRunning() const noexcept;

    uint32_t CrosvmPid() const noexcept { return m_crosvmPid.load(std::memory_order_acquire); }
    uint32_t MediaBridgePid() const noexcept { return m_mediaBridgePid.load(std::memory_order_acquire); }
    const std::string& HostGuid() const noexcept { return m_hostGuid; }
    std::wstring VmControlPipe() const;
    std::wstring ControlPipe() const;
    std::wstring DisplayCtrlPipe() const;
    std::wstring ZeroCopyPipe() const;
    std::wstring NetCtrlPipe() const;
    std::wstring SlirpCtrlPipe() const;
    std::wstring SndCtrlPipe() const;
    std::wstring ProxyVsockPipe() const;
    std::wstring MediaCtrlPipe() const;
    bool QueryMediaBridgeControl(
        const std::string& jsonReq,
        std::string& jsonRespOut,
        uint32_t timeoutMs = 4000) const;
    std::wstring ConsolePipe() const { return m_consolePipe; }
    const VmConfig& Config() const noexcept { return m_config; }
    std::filesystem::path ActiveOsImgPath() const;
    std::filesystem::path ActiveUserdataImgPath() const;
    std::filesystem::path ActiveAddonImgPath() const;
    std::vector<std::string> ActiveAddonIds() const;
    std::string DeviceSerial() const;
    bool IsOsMountedReadOnly() const noexcept { return m_osReadOnly.load(std::memory_order_acquire); }
    std::string UserdataInitSource() const;
    uint64_t UserdataInitElapsedMs() const noexcept { return m_userdataInitElapsedMs.load(std::memory_order_acquire); }
    uint64_t UserdataInitSparseWrittenBytes() const noexcept { return m_userdataInitSparseWrittenBytes.load(std::memory_order_acquire); }

    std::vector<DWORD> ListCrosvmTreePids() const;
    RamSnapshot QueryCrosvmRam() const;
    uint32_t TrimCrosvmWorkingSets() const;

    /** Runs `crosvm.exe <args>` synchronously and captures stdout+stderr. */
    int RunCrosvmSubcommand(
        const std::wstring& args,
        std::string& stdoutOut,
        std::chrono::seconds timeout = std::chrono::seconds(30)) const;

private:
    VmConfig m_config;
    std::string m_hostGuid;
    std::wstring m_consolePipe;
    mutable std::mutex m_mutex;
    HANDLE m_job = nullptr;
    HANDLE m_proc = nullptr;
    HANDLE m_mediaProc = nullptr;
    std::filesystem::path m_activeOsImg;
    std::filesystem::path m_activeUserdataImg;
    std::filesystem::path m_activeAddonImg;
    std::vector<std::string> m_activeAddonIds;
    std::string m_deviceSerial;
    std::string m_userdataInitSource{"existing"};
    std::atomic<uint64_t> m_userdataInitElapsedMs{0};
    std::atomic<uint64_t> m_userdataInitSparseWrittenBytes{0};
    std::atomic<bool> m_osReadOnly{false};
    bool m_isReleaseUserBuild = false;
    std::atomic<uint32_t> m_crosvmPid{0};
    std::atomic<uint32_t> m_mediaBridgePid{0};
    std::atomic<bool> m_running{false};

    static std::string GenerateGuidString();
    static std::string LoadOrCreateDeviceSerial(const std::filesystem::path& diskDir);
    static std::vector<std::wstring> ReadKernelCmdlineTokens(const std::filesystem::path& path);
};
