#pragma once

#include <atomic>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "../core/DaemonRpc.h"
#include "../core/ZeroCopyCore.h"

class SettingsWindow : public std::enable_shared_from_this<SettingsWindow>
{
public:
    struct Dependencies
    {
        winrt::Microsoft::UI::Dispatching::DispatcherQueue dispatcher{nullptr};
        std::wstring daemonPipePath;
        ZeroCopyHub* zeroCopyHub = nullptr;
        std::function<void(const std::string&)> onWindowModeChanged;
        std::function<void()> onClosed;
    };

    explicit SettingsWindow(Dependencies deps);
    ~SettingsWindow();

    // Must be called on the WinUI 3 UI thread.
    void ShowOrActivate(const std::string& initialTab = "addons");
    void SelectTab(const std::string& tab);
    void Close();
    bool IsOpen() const noexcept { return m_open.load(std::memory_order_acquire); }

    // Safe to call from RPC worker thread: switches tab, loads fresh live data, renders via
    // RenderTargetBitmap (lock-screen/display-off safe), and saves PNG.
    winrt::Windows::Data::Json::JsonObject CaptureTabScreenshot(
        const std::string& tab, const std::filesystem::path& outPath);

private:
    Dependencies m_deps;
    std::atomic<bool> m_open{false};
    std::atomic<bool> m_addonOpInFlight{false};
    std::atomic<bool> m_suppressControlEvents{false};
    std::atomic<uint64_t> m_loadGeneration{0};

    winrt::Microsoft::UI::Xaml::Window m_window{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Grid m_rootGrid{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::NavigationView m_nav{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::NavigationViewItem m_navAddons{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::NavigationViewItem m_navApps{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::NavigationViewItem m_navPerf{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::NavigationViewItem m_navSystem{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::StackPanel m_pageHost{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock m_statusBanner{nullptr};

    // Cached local source input on Addons tab so user typing persists across refreshes
    std::mutex m_stateMutex;
    std::string m_currentTab{"addons"};
    std::wstring m_addonSourceText;
    std::wstring m_addonProxyText;
    std::filesystem::path m_lastAddonsDir;

    std::mutex m_addonProcMutex;
    HANDLE m_activeAddonProc{nullptr};
    std::atomic<bool> m_addonCancelRequested{false};

    void CancelActiveAddonOp();

    void BuildWindowUi();
    void SetBannerText(const std::wstring& msg, bool isError = false);
    void LoadTabAsync(
        const std::string& tab, std::shared_ptr<std::promise<void>> completionSignal = nullptr);

    void RenderAddonsTab(const winrt::Windows::Data::Json::JsonObject& addonResp);
    void RenderAppsTab(
        const winrt::Windows::Data::Json::JsonObject& appsResp,
        const winrt::Windows::Data::Json::JsonObject& gmsResp);
    void RenderPerformanceTab(
        const winrt::Windows::Data::Json::JsonObject& settingsResp,
        const winrt::Windows::Data::Json::JsonObject& memResp,
        const winrt::Windows::Data::Json::JsonObject& gmsResp);
    void RenderSystemTab(
        const winrt::Windows::Data::Json::JsonObject& statusResp,
        const winrt::Windows::Data::Json::JsonObject& settingsResp,
        const winrt::Windows::Data::Json::JsonObject& netResp,
        const winrt::Windows::Data::Json::JsonObject& audioResp,
        const winrt::Windows::Data::Json::JsonObject& sharedResp);

    void LaunchAddonActionWithConsent(
        const std::string& addonId,
        const std::string& op,
        const std::wstring& localSource,
        winrt::Microsoft::UI::Xaml::Controls::ProgressBar progressBar,
        winrt::Microsoft::UI::Xaml::Controls::TextBlock progressLabel);
    void RunAddonCtlWorker(
        const std::string& addonId,
        const std::string& op,
        const std::wstring& localSource,
        winrt::Microsoft::UI::Xaml::Controls::ProgressBar progressBar,
        winrt::Microsoft::UI::Xaml::Controls::TextBlock progressLabel);

    winrt::Windows::Data::Json::JsonObject CallDaemon(
        const winrt::Windows::Data::Json::JsonObject& req,
        std::chrono::seconds timeout = std::chrono::seconds(20)) const;
    std::filesystem::path ResolveCtlExePath() const;
};
