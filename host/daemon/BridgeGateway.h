#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>

#include "../core/BridgeProtocol.h"
#include "../core/DisplayControl.h"
#include "../core/GeometryTxEngine.h"
#include "MemoryGovernor.h"
#include "VmSupervisor.h"

class NetworkMonitor;

struct DaemonWindowRecord
{
    uint32_t windowId{};
    uint32_t scanoutId{};
    uint64_t displayId{};
    std::string packageName;
    std::string activity;
};

/**
 * Holds the SOLE persistent WsaBridge session + DisplayControlClient + GeometryTxEngine for the
 * lifetime of the VM, routes window/app commands to wsa-window-host (spawning it on demand),
 * and coordinates with MemoryGovernor on window open/close transitions.
 */
class BridgeGateway
{
public:
    BridgeGateway(
        VmSupervisor& vm,
        MemoryGovernor& memGov,
        std::wstring daemonPipePath,
        std::filesystem::path windowHostExe);
    ~BridgeGateway();

    void Connect(std::chrono::seconds timeout = std::chrono::seconds(180));
    void Disconnect();

    bool IsReady() const noexcept { return m_ready.load(std::memory_order_acquire); }
    uint32_t NegotiatedMinor() const noexcept;
    std::string SessionId() const;
    size_t ActiveWindowCount() const;
    std::wstring UiPipePath() const;

    /** Main RPC dispatch entrypoint for DaemonRpcServer. */
    winrt::Windows::Data::Json::JsonObject HandleRpc(
        const winrt::Windows::Data::Json::JsonObject& req);

    void SetShutdownCallback(std::function<void()> cb) { m_onShutdown = std::move(cb); }
    void SetNetworkMonitor(NetworkMonitor* netMon) noexcept { m_netMon = netMon; }

    /** Sends Protocol v1.8 SetNetworkConfig to WsaBridge under m_bridgeMutex. */
    winrt::Windows::Data::Json::JsonObject SetGuestNetworkConfig(
        const winrt::Windows::Data::Json::JsonObject& payload);

private:
    VmSupervisor& m_vm;
    MemoryGovernor& m_memGov;
    NetworkMonitor* m_netMon = nullptr;
    std::wstring m_daemonPipePath;
    std::filesystem::path m_windowHostExe;
    std::function<void()> m_onShutdown;

    mutable std::mutex m_bridgeMutex;
    std::unique_ptr<DisplayControlClient> m_displayCtrl;
    std::unique_ptr<ControlClient> m_control;
    std::unique_ptr<GeometryTxEngine> m_geometryTx;
    std::atomic<bool> m_ready{false};

    mutable std::mutex m_windowsMutex;
    std::unordered_map<uint32_t, DaemonWindowRecord> m_windows;
    std::atomic<uint32_t> m_nextWindowId{1};

    std::mutex m_uiProcMutex;
    HANDLE m_uiProc = nullptr;
    DWORD m_uiPid = 0;

    void EnsureWindowHostRunning(bool openLauncher);
    bool IsWindowHostAliveLocked() const;
    void StopWindowHost();

    winrt::Windows::Data::Json::JsonObject HandleStatus();
    winrt::Windows::Data::Json::JsonObject HandleMem();
    winrt::Windows::Data::Json::JsonObject HandleReclaim(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleDeflate();
    winrt::Windows::Data::Json::JsonObject HandleListApps();
    winrt::Windows::Data::Json::JsonObject HandleInstall(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleLaunch(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleOpenLauncher();
    winrt::Windows::Data::Json::JsonObject HandleCloseWindow(
        const winrt::Windows::Data::Json::JsonObject& req);

    // Window-host proxy RPCs (so wsa-window-host reuses wsa-daemon's sole WsaBridge connection)
    winrt::Windows::Data::Json::JsonObject HandleWinPrepareScanout(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleWinOpenApp(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleWinResize(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleWinFocus(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleWinClose(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleWinInput(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleWinFastInput(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleWinFastTouchMove(
        const winrt::Windows::Data::Json::JsonObject& req);

    // Dynamic host networking RPCs (F5)
    winrt::Windows::Data::Json::JsonObject HandleNetStatus();
    winrt::Windows::Data::Json::JsonObject HandleNetSetLink(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleNetPulseLink(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleNetSetDns(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleNetSetProxy(
        const winrt::Windows::Data::Json::JsonObject& req);
};
