#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "AndroidWindow.h"
#include "CliOptions.h"
#include "SettingsWindow.h"
#include "../core/BridgeProtocol.h"
#include "../core/DaemonRpc.h"
#include "../core/DisplayControl.h"
#include "../core/GeometryTxEngine.h"
#include "../core/PackagePaths.h"
#include "../core/WhpPreflight.h"
#include "../core/ZeroCopyCore.h"

struct QueuedControlAction
{
    std::function<void()> action;
    uint32_t coalesceWindowId{};
    bool coalescableMove{};
};

struct WindowHostApp
    : winrt::Microsoft::UI::Xaml::ApplicationT<
          WindowHostApp,
          winrt::Microsoft::UI::Xaml::Markup::IXamlMetadataProvider>
{
    WindowHostApp(CliOptions options, std::atomic<int>* exitCodeOut);

    // IXamlMetadataProvider (required for programmatic WinUI 3 TextBox without App.xaml)
    winrt::Microsoft::UI::Xaml::Markup::IXamlType GetXamlType(
        winrt::Windows::UI::Xaml::Interop::TypeName const& type);
    winrt::Microsoft::UI::Xaml::Markup::IXamlType GetXamlType(winrt::hstring const& fullName);
    winrt::com_array<winrt::Microsoft::UI::Xaml::Markup::XmlnsDefinition> GetXmlnsDefinitions();

    void OnLaunched(winrt::Microsoft::UI::Xaml::LaunchActivatedEventArgs const&);
    void NotifyWindowLoaded();

    // Public lifecycle & control API (used by AndroidWindow and AcceptanceSuite)
    void OpenRemoteWindow(AndroidWindow& win, uint32_t nextWindowId);
    bool CloseRemoteWindow(AndroidWindow& win, bool closeUi = true);
    bool ApplyGeometry(AndroidWindow& win, uint32_t width, uint32_t height, uint32_t densityDpi);
    void FocusWindow(AndroidWindow* win);
    void QueueControl(
        std::function<void()> action, uint32_t coalesceWindowId = 0, bool coalescableMove = false);
    void QueueGeometry(AndroidWindow& win);
    void HandleActivation(AndroidWindow& win, bool activated);
    void HandleWindowClosed(AndroidWindow& win);
    void SendInput(
        AndroidWindow& win,
        const winrt::Windows::Data::Json::JsonObject& payload,
        bool coalescableMove = false);
    void SendFastInput(AndroidWindow& win, const FastInputPacket& packet, bool coalescableMove = false);
    void SendFastTouchMove(
        AndroidWindow& win, const FastTouchMovePacket& packet, bool coalescableMove = false);
    void RunOnUi(std::function<void()> action);
    void ReportError(AndroidWindow* win, const std::string& message);
    void Finalize(int exitCode);

    // Accessors
    const CliOptions& Options() const noexcept { return m_options; }
    ZeroCopyHub& Hub() noexcept { return *m_hub; }
    DisplayControlClient& DisplayCtrl() noexcept { return *m_displayCtrl; }
    ControlClient& Control() noexcept { return *m_control; }
    std::vector<std::shared_ptr<AndroidWindow>>& Windows() noexcept { return m_windows; }
    const std::string& SessionId() const noexcept { return m_sessionId; }
    uint32_t NegotiatedMinor() const noexcept
    {
        if (m_options.IsDaemonAttached())
        {
            return m_daemonMinor.load(std::memory_order_acquire);
        }
        return m_control ? m_control->NegotiatedMinor() : 0u;
    }
    bool IsControlReady() const noexcept { return m_controlReady.load(std::memory_order_acquire); }
    bool IsClosing() const noexcept { return m_closing.load(std::memory_order_acquire); }
    bool IsAcceptanceRunning() const noexcept
    {
        return m_acceptanceRunning.load(std::memory_order_acquire);
    }
    uint64_t GeometryFailures() const noexcept
    {
        return m_geometryFailures.load(std::memory_order_relaxed);
    }
    uint64_t InputFailures() const noexcept
    {
        return m_inputFailures.load(std::memory_order_relaxed);
    }
    uint64_t FastInputsSent() const noexcept
    {
        return m_fastInputsSent.load(std::memory_order_relaxed);
    }
    void SetFocusedWindowDirect(uint32_t windowId);

private:
    winrt::Microsoft::UI::Xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider m_metadataProvider;
    CliOptions m_options;
    std::atomic<int>* m_exitCodeOut{};
    std::vector<std::shared_ptr<AndroidWindow>> m_windows;
    winrt::Microsoft::UI::Dispatching::DispatcherQueue m_uiDispatcher{nullptr};

    std::unique_ptr<ZeroCopyHub> m_hub;
    std::unique_ptr<DisplayControlClient> m_displayCtrl;
    std::unique_ptr<ControlClient> m_control;
    std::unique_ptr<GeometryTxEngine> m_geometryTx;
    std::unique_ptr<DaemonRpcClient> m_daemonClient;
    std::unique_ptr<DaemonRpcServer> m_uiRpcServer;
    std::atomic<uint32_t> m_daemonMinor{11};
    std::atomic<bool> m_launcherOpen{false};
    std::atomic<bool> m_modeSwitchInFlight{false};
    winrt::Microsoft::UI::Xaml::Window m_launcherWindow{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Button m_launcherModeBtn{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock m_launcherStatusText{nullptr};
    std::shared_ptr<SettingsWindow> m_settingsWindow;
    mutable std::mutex m_launcherModeMutex;
    std::string m_cachedWindowMode{"tablet"};
    mutable std::mutex m_windowsMutex;
    std::string m_sessionId;

    std::thread m_sessionThread;
    std::thread m_controlThread;
    std::atomic<bool> m_sessionStarted{false};
    std::atomic<bool> m_closing{false};
    std::atomic<bool> m_controlReady{false};
    std::atomic<bool> m_acceptanceRunning{false};
    std::atomic<uint64_t> m_focusToken{0};
    std::atomic<uint32_t> m_focusedWindow{0};
    std::atomic<uint64_t> m_geometryFailures{0};
    std::atomic<uint64_t> m_inputFailures{0};
    std::atomic<uint64_t> m_fastInputsSent{0};

    std::mutex m_asyncControlMutex;
    std::condition_variable m_asyncControlCondition;
    std::deque<QueuedControlAction> m_asyncControls;

    void StartControlWorker();
    void StartSession();
    void StartStatisticsTimer();
    bool AllWindowsClosed() const;
    void StartDaemonMode();
    winrt::Windows::Data::Json::JsonObject HandleDaemonUiRpc(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleDaemonOpenWindow(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleDaemonCloseWindow(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleDaemonScreenshotWindow(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleDaemonResizeWindow(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleDaemonApplyWindowMode(
        const winrt::Windows::Data::Json::JsonObject& req);
    winrt::Windows::Data::Json::JsonObject HandleDaemonFocusWindow(
        const winrt::Windows::Data::Json::JsonObject& req);
    void OpenLauncherWindow();
    void OpenSettingsWindow(const std::string& tab = "addons");
    void StartPackagedEntryMode();
    void OpenWhpSetupGuideWindow(const wsa::whp::PreflightResult& preflight);
    void UpdateLauncherModeUi(std::string mode, std::wstring statusNote = L"");
    void SyncLauncherModeFromDaemonAsync();
    void CheckExitIfDaemonIdle();
};

int RunWindowHostApp(const CliOptions& options);
