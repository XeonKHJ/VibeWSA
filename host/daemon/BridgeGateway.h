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
#include <vector>

#include "../core/BridgeProtocol.h"
#include "../core/DisplayControl.h"
#include "../core/GeometryTxEngine.h"
#include "MemoryGovernor.h"
#include "VmSupervisor.h"

class NetworkMonitor;
class ClipboardSync;
class SharedFolderSync;
class DesktopIntegration;
class GamepadMonitor;
struct GamepadAxesState;
struct GamepadReleasePlan;

struct DaemonWindowRecord
{
    uint32_t windowId{};
    uint32_t scanoutId{};
    uint64_t displayId{};
    uint32_t width{720};
    uint32_t height{1080};
    uint32_t geometryVersion{1};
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
    void SetClipboardSync(ClipboardSync* clipSync) noexcept { m_clipboardSync = clipSync; }
    void SetSharedFolderSync(SharedFolderSync* sharedSync) noexcept { m_sharedSync = sharedSync; }
    void SetDesktopIntegration(DesktopIntegration* desktop) noexcept { m_desktop = desktop; }
    void SetGamepadMonitor(GamepadMonitor* gamepad) noexcept { m_gamepad = gamepad; }

    /** Protocol v1.12 focus-scoped gamepad dispatch helpers for GamepadMonitor. */
    void DispatchGamepadButton(uint32_t windowId, uint8_t controllerId, int32_t keyCode, bool down);
    void DispatchGamepadAxes(uint32_t windowId, const GamepadAxesState& axes, bool fast = true);

    /** Configures persistent settings.json location for WSA Settings Center (H4). */
    void SetSettingsPath(std::filesystem::path settingsPath);

    /** Configures default Tablet / Phone window mode preset & persistent preference file. */
    void SetWindowModeConfig(
        std::string initialMode,
        std::filesystem::path stateFile,
        bool explicitOverride = false);
    std::string GetWindowMode() const;
    winrt::Windows::Data::Json::JsonObject SetWindowMode(
        std::string_view mode, bool applyOpen, bool syncSettingsJson = true);

    /** Sends Protocol v1.8 SetNetworkConfig to WsaBridge under m_bridgeMutex. */
    winrt::Windows::Data::Json::JsonObject SetGuestNetworkConfig(
        const winrt::Windows::Data::Json::JsonObject& payload);

    /** Protocol v1.9 guest clipboard & scoped shared-folder helpers (serialized under m_bridgeMutex). */
    winrt::Windows::Data::Json::JsonObject GetGuestClipboard(uint64_t knownSeq);
    winrt::Windows::Data::Json::JsonObject SetGuestClipboard(std::wstring_view text);
    winrt::Windows::Data::Json::JsonObject ListGuestShared(std::string_view afterPath = "");
    winrt::Windows::Data::Json::JsonObject PutGuestSharedDir(
        std::string_view relPath, uint64_t mtimeMs);
    winrt::Windows::Data::Json::JsonObject PutGuestSharedFile(
        std::string_view relPath,
        const std::filesystem::path& hostPath,
        uint64_t mtimeMs);
    void GetGuestSharedFile(
        std::string_view relPath,
        const std::filesystem::path& destTempPath,
        uint64_t* totalSizeOut,
        uint64_t* guestMtimeMsOut);
    winrt::Windows::Data::Json::JsonObject DeleteGuestShared(std::string_view relPath);

    /** Protocol v1.10 guest app list, icon extraction, and notification bridge helpers. */
    winrt::Windows::Data::Json::JsonObject ListGuestAppsRaw();
    std::vector<uint8_t> GetGuestAppIcon(
        std::string_view packageName, std::string_view activity, uint32_t size);
    winrt::Windows::Data::Json::JsonObject GetGuestNotifications(uint64_t afterSeq);
    winrt::Windows::Data::Json::JsonObject SendGuestNotificationAction(
        std::string_view action, std::string_view key, uint64_t displayId);

private:
    VmSupervisor& m_vm;
    MemoryGovernor& m_memGov;
    NetworkMonitor* m_netMon = nullptr;
    ClipboardSync* m_clipboardSync = nullptr;
    SharedFolderSync* m_sharedSync = nullptr;
    DesktopIntegration* m_desktop = nullptr;
    GamepadMonitor* m_gamepad = nullptr;
    std::wstring m_daemonPipePath;
    std::filesystem::path m_windowHostExe;
    std::function<void()> m_onShutdown;

    mutable std::mutex m_bridgeMutex;
    std::unique_ptr<DisplayControlClient> m_displayCtrl;
    std::unique_ptr<ControlClient> m_control;
    std::unique_ptr<GeometryTxEngine> m_geometryTx;
    std::unordered_map<uint32_t, std::chrono::steady_clock::time_point> m_scanoutAddedAt;
    std::chrono::steady_clock::time_point m_lastScanoutRemovedAt{};
    std::atomic<bool> m_ready{false};

    mutable std::mutex m_windowsMutex;
    std::unordered_map<uint32_t, DaemonWindowRecord> m_windows;
    std::atomic<uint32_t> m_nextWindowId{1};

    mutable std::mutex m_windowModeMutex;
    std::string m_windowMode{"tablet"};
    std::filesystem::path m_windowModeStateFile;

    mutable std::mutex m_settingsMutex;
    std::filesystem::path m_settingsPath;

    std::mutex m_uiProcMutex;
    HANDLE m_uiProc = nullptr;
    DWORD m_uiPid = 0;

    void EnsureWindowHostRunning(bool openLauncher, bool openSettings = false, const std::string& settingsTab = "");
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
    winrt::Windows::Data::Json::JsonObject HandleUninstall(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleLaunch(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleOpenLauncher();
    winrt::Windows::Data::Json::JsonObject HandleCloseWindow(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleScreenshotWindow(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleResizeWindow(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleWindowMode(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleCtlInput(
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

    // Bidirectional clipboard & scoped shared-folder RPCs (G1 / Protocol v1.9)
    winrt::Windows::Data::Json::JsonObject HandleClipboardStatus();
    winrt::Windows::Data::Json::JsonObject HandleClipboardGet();
    winrt::Windows::Data::Json::JsonObject HandleClipboardSet(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleClipboardSync();
    winrt::Windows::Data::Json::JsonObject HandleSharedStatus();
    winrt::Windows::Data::Json::JsonObject HandleSharedSync();

    // Native WASAPI virtio-snd telemetry & hot-switch RPCs (G2)
    winrt::Windows::Data::Json::JsonObject HandleAudioStatus();
    winrt::Windows::Data::Json::JsonObject HandleAudioRebind();
    winrt::Windows::Data::Json::JsonObject HandleAudioSetMode(
        const winrt::Windows::Data::Json::JsonObject& req);

    // Windows Desktop Deep Integration & Toast Notification Bridge RPCs (G3 / Protocol v1.10)
    winrt::Windows::Data::Json::JsonObject HandleDesktopStatus();
    winrt::Windows::Data::Json::JsonObject HandleDesktopSync(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleDesktopRegister();
    winrt::Windows::Data::Json::JsonObject HandleDesktopUnregister();
    winrt::Windows::Data::Json::JsonObject HandleNotificationsStatus();
    winrt::Windows::Data::Json::JsonObject HandleNotificationsSync();
    winrt::Windows::Data::Json::JsonObject HandleNotificationsActivate(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleNotificationsDismiss(
        const winrt::Windows::Data::Json::JsonObject& req);

    // Optional GMS Lifecycle & Two-Stage Memory Governance RPCs (H3 / Protocol v1.11)
    winrt::Windows::Data::Json::JsonObject HandleGmsStatus(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleGmsControl(
        const winrt::Windows::Data::Json::JsonObject& req);

    // Native WinUI 3 WSA Settings Center & Diagnostics Export RPCs (H4)
    winrt::Windows::Data::Json::JsonObject HandleOpenSettings(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleSettingsScreenshot(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleCloseSettings();
    winrt::Windows::Data::Json::JsonObject HandleSettingsGet();
    winrt::Windows::Data::Json::JsonObject HandleSettingsSet(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleAddonList();
    winrt::Windows::Data::Json::JsonObject HandleAddonProgress();
    winrt::Windows::Data::Json::JsonObject HandleExportDiagnostics(
        const winrt::Windows::Data::Json::JsonObject& req);

    // Hardware Video Decode, Windows Camera & Gamepad Passthrough RPCs (H5 / Protocol v1.12)
    void FlushGamepadReleasesLocked(const std::vector<GamepadReleasePlan>& plans);
    winrt::Windows::Data::Json::JsonObject HandleMediaStatus();
    winrt::Windows::Data::Json::JsonObject HandleMediaResetStats();
    winrt::Windows::Data::Json::JsonObject HandleCameraStatus();
    winrt::Windows::Data::Json::JsonObject HandleCameraSetMode(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleGamepadStatus();
    winrt::Windows::Data::Json::JsonObject HandleGamepadButton(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleGamepadAxes(
        const winrt::Windows::Data::Json::JsonObject& req);
};
