#include "pch.h"
#include "WindowHostApp.h"
#include "../tests/AcceptanceSuite.h"

#include <shellapi.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>

using namespace winrt;
using namespace Microsoft::UI::Dispatching;
using namespace Microsoft::UI::Windowing;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media;
using namespace Microsoft::UI::Xaml::Media::Imaging;
using Windows::ApplicationModel::DataTransfer::DataPackageOperation;
using Windows::ApplicationModel::DataTransfer::StandardDataFormats;
using Windows::Data::Json::JsonObject;
using Windows::Data::Json::JsonValue;
using Windows::Foundation::IInspectable;
using Windows::Graphics::PointInt32;
using Windows::Graphics::SizeInt32;
using Windows::Storage::StorageFile;

namespace
{
JsonObject MakeUiOk()
{
    JsonObject obj;
    obj.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    return obj;
}

JsonObject MakeUiErr(const std::string& msg)
{
    JsonObject obj;
    obj.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
    obj.SetNamedValue(L"error", JsonValue::CreateStringValue(winrt::to_hstring(msg)));
    return obj;
}

void ResizeWindowClientDips(Window const& win, int dipsW, int dipsH) noexcept
{
    auto appWin = win.AppWindow();
    if (!appWin)
    {
        return;
    }
    HWND hwnd = nullptr;
    if (auto native = win.try_as<::IWindowNative>())
    {
        native->get_WindowHandle(&hwnd);
    }
    const UINT dpi = (hwnd && ::GetDpiForWindow(hwnd) > 0) ? ::GetDpiForWindow(hwnd) : 96u;
    const double scale = static_cast<double>(dpi) / 96.0;
    int pxW = std::max(320, static_cast<int>(std::lround(dipsW * scale)));
    int pxH = std::max(180, static_cast<int>(std::lround(dipsH * scale)));

    if (hwnd)
    {
        const HMONITOR mon = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon && ::GetMonitorInfoW(mon, &mi))
        {
            const int maxW = std::max(400, static_cast<int>((mi.rcWork.right - mi.rcWork.left) * 0.92));
            const int maxH = std::max(300, static_cast<int>((mi.rcWork.bottom - mi.rcWork.top) * 0.88));
            pxW = std::min(pxW, maxW);
            pxH = std::min(pxH, maxH);
        }
    }
    appWin.ResizeClient(SizeInt32{pxW, pxH});
}
}  // namespace

WindowHostApp::WindowHostApp(CliOptions options, std::atomic<int>* exitCodeOut)
    : m_options(std::move(options)), m_exitCodeOut(exitCodeOut)
{
}

Microsoft::UI::Xaml::Markup::IXamlType WindowHostApp::GetXamlType(
    Windows::UI::Xaml::Interop::TypeName const& type)
{
    return m_metadataProvider.GetXamlType(type);
}

Microsoft::UI::Xaml::Markup::IXamlType WindowHostApp::GetXamlType(hstring const& fullName)
{
    return m_metadataProvider.GetXamlType(fullName);
}

com_array<Microsoft::UI::Xaml::Markup::XmlnsDefinition> WindowHostApp::GetXmlnsDefinitions()
{
    return m_metadataProvider.GetXmlnsDefinitions();
}

void WindowHostApp::OnLaunched(LaunchActivatedEventArgs const&)
{
    Microsoft::UI::Xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider::Initialize();
    Resources().MergedDictionaries().Append(XamlControlsResources());
    UnhandledException([](IInspectable const&, Microsoft::UI::Xaml::UnhandledExceptionEventArgs const& e) {
        std::cerr << "xaml_unhandled_exception: " << to_string(e.Message())
                  << " hr=0x" << std::hex << static_cast<uint32_t>(e.Exception().value)
                  << std::dec << '\n';
    });

    if (m_options.packagedEntryMode)
    {
        m_uiDispatcher = DispatcherQueue::GetForCurrentThread();
        StartPackagedEntryMode();
        return;
    }

    m_hub = std::make_unique<ZeroCopyHub>(m_options.zeroCopyPipePath);
    m_hub->Start();
    StartControlWorker();

    if (m_options.IsDaemonAttached())
    {
        m_uiDispatcher = DispatcherQueue::GetForCurrentThread();
        StartDaemonMode();
        return;
    }

    m_displayCtrl = std::make_unique<DisplayControlClient>(m_options.displayCtrlPipePath);

    WindowConfig primaryCfg;
    primaryCfg.packageName = m_options.packageName;
    primaryCfg.activity = m_options.activity;
    primaryCfg.stringExtras = m_options.stringExtras;
    primaryCfg.screenshotPath = m_options.screenshotPath;
    primaryCfg.screenshotDelaySeconds = m_options.screenshotDelaySeconds;
    primaryCfg.width = m_options.width;
    primaryCfg.height = m_options.height;
    primaryCfg.densityDpi = m_options.densityDpi;
    primaryCfg.fps = m_options.fps;
    primaryCfg.autoDensity = m_options.autoDensity;
    primaryCfg.autoFps = m_options.autoFps;
    primaryCfg.title = m_options.IsMultiWindow()
        ? L"WSA Android window 1 - WHP Zero-Copy"
        : L"WSA Android window - WHP Zero-Copy";

    auto first = std::make_shared<AndroidWindow>(this, 1u, std::move(primaryCfg));
    m_windows.push_back(first);

    if (m_options.IsMultiWindow())
    {
        WindowConfig secondCfg;
        secondCfg.packageName = m_options.packageName;
        secondCfg.activity = m_options.secondActivity;
        secondCfg.stringExtras = m_options.stringExtras;
        secondCfg.screenshotPath = m_options.secondScreenshotPath;
        secondCfg.screenshotDelaySeconds = m_options.screenshotDelaySeconds;
        secondCfg.width = m_options.secondWidth;
        secondCfg.height = m_options.secondHeight;
        secondCfg.densityDpi = m_options.secondDensityDpi;
        secondCfg.fps = m_options.secondFps;
        secondCfg.autoDensity = m_options.autoDensity;
        secondCfg.autoFps = m_options.autoFps;
        secondCfg.title = L"WSA Android window 2 - WHP Zero-Copy";
        auto second = std::make_shared<AndroidWindow>(this, 2u, std::move(secondCfg));
        m_windows.push_back(second);

        const int screenWidth = std::max<int>(::GetSystemMetrics(SM_CXSCREEN), 1024);
        const int splitX = std::max<int>(20, screenWidth / 2);
        first->Initialize(PointInt32{20, 20});
        second->Initialize(PointInt32{splitX, 20});
    }
    else
    {
        first->Initialize(std::nullopt);
    }

    m_uiDispatcher = first->dispatcher;
    m_uiDispatcher.TryEnqueue([this] { NotifyWindowLoaded(); });
}

void WindowHostApp::StartDaemonMode()
{
    m_daemonClient = std::make_unique<DaemonRpcClient>(m_options.daemonPipePath);
    try
    {
        JsonObject req;
        req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"status"));
        const auto resp = m_daemonClient->Call(req, std::chrono::seconds(10));
        if (resp.GetNamedBoolean(L"ok", false))
        {
            m_daemonMinor.store(
                static_cast<uint32_t>(resp.GetNamedNumber(L"protocolMinor", 6)),
                std::memory_order_release);
            m_sessionId = ToUtf8(resp.GetNamedString(L"sessionId", L"").c_str());
        }
    }
    catch (const std::exception& e)
    {
        std::cerr << "daemon initial status query failed: " << e.what() << '\n';
    }

    m_controlReady.store(true, std::memory_order_release);
    StartStatisticsTimer();

    if (m_options.launcherMode)
    {
        OpenLauncherWindow();
    }
    if (m_options.settingsMode)
    {
        OpenSettingsWindow(m_options.settingsTab);
    }

    m_uiRpcServer = std::make_unique<DaemonRpcServer>(
        m_options.uiPipePath,
        [this](const JsonObject& req) { return HandleDaemonUiRpc(req); });
    m_uiRpcServer->Start();
    std::cout << "window_host_daemon_ready ui_pipe=" << Narrow(m_options.uiPipePath) << '\n';
}

JsonObject WindowHostApp::HandleDaemonUiRpc(const JsonObject& req)
{
    const std::string cmd = ToUtf8(req.GetNamedString(L"cmd", L"").c_str());
    if (cmd == "status")
    {
        auto resp = MakeUiOk();
        size_t openCount = 0;
        {
            std::lock_guard lk(m_windowsMutex);
            openCount = m_windows.size();
        }
        resp.SetNamedValue(L"windowCount", JsonValue::CreateNumberValue(static_cast<double>(openCount)));
        resp.SetNamedValue(L"luidMatched", JsonValue::CreateBooleanValue(m_hub->LuidMatched()));
        resp.SetNamedValue(L"vramMb", JsonValue::CreateNumberValue(m_hub->QueryLocalVramUsageMB()));
        resp.SetNamedValue(L"adapter", JsonValue::CreateStringValue(winrt::to_hstring(m_hub->AdapterDescription())));
        return resp;
    }
    if (cmd == "bench_begin")
    {
        const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 1));
        std::shared_ptr<AndroidWindow> target;
        {
            std::lock_guard lk(m_windowsMutex);
            for (const auto& w : m_windows)
            {
                if (w && w->windowId == winId)
                {
                    target = w;
                    break;
                }
            }
        }
        if (!target)
        {
            return MakeUiErr("window not found: " + std::to_string(winId));
        }
        target->counters.BeginBenchmark();
        auto resp = MakeUiOk();
        resp.SetNamedValue(L"vramMb", JsonValue::CreateNumberValue(m_hub->QueryLocalVramUsageMB()));
        resp.SetNamedValue(L"adapter", JsonValue::CreateStringValue(winrt::to_hstring(m_hub->AdapterDescription())));
        resp.SetNamedValue(L"luidMatched", JsonValue::CreateBooleanValue(m_hub->LuidMatched()));
        return resp;
    }
    if (cmd == "bench_collect")
    {
        const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 1));
        const double durationSec = req.GetNamedNumber(L"durationSec", 4.0);
        std::shared_ptr<AndroidWindow> target;
        {
            std::lock_guard lk(m_windowsMutex);
            for (const auto& w : m_windows)
            {
                if (w && w->windowId == winId)
                {
                    target = w;
                    break;
                }
            }
        }
        if (!target)
        {
            return MakeUiErr("window not found: " + std::to_string(winId));
        }
        target->counters.benchActive.store(false, std::memory_order_release);
        const double fps = target->counters.ComputeBenchFps(durationSec);
        const auto [p50Ms, p95Ms] = target->counters.ComputeLatencyP50P95();
        auto resp = MakeUiOk();
        resp.SetNamedValue(L"fps", JsonValue::CreateNumberValue(fps));
        resp.SetNamedValue(L"p50Ms", JsonValue::CreateNumberValue(p50Ms));
        resp.SetNamedValue(L"p95Ms", JsonValue::CreateNumberValue(p95Ms));
        resp.SetNamedValue(
            L"benchPresented",
            JsonValue::CreateNumberValue(
                static_cast<double>(target->counters.benchPresented.load(std::memory_order_acquire))));
        resp.SetNamedValue(
            L"benchDropped",
            JsonValue::CreateNumberValue(
                static_cast<double>(target->counters.benchDropped.load(std::memory_order_acquire))));
        resp.SetNamedValue(
            L"cpuCopyBytes",
            JsonValue::CreateNumberValue(
                static_cast<double>(target->counters.renderPathCpuCopyBytes.load(std::memory_order_acquire))));
        resp.SetNamedValue(L"vramMb", JsonValue::CreateNumberValue(m_hub->QueryLocalVramUsageMB()));
        resp.SetNamedValue(L"adapter", JsonValue::CreateStringValue(winrt::to_hstring(m_hub->AdapterDescription())));
        resp.SetNamedValue(L"luidMatched", JsonValue::CreateBooleanValue(m_hub->LuidMatched()));
        return resp;
    }
    if (cmd == "open_window")
    {
        return HandleDaemonOpenWindow(req);
    }
    if (cmd == "close_window")
    {
        return HandleDaemonCloseWindow(req);
    }
    if (cmd == "screenshot_window")
    {
        return HandleDaemonScreenshotWindow(req);
    }
    if (cmd == "resize_window")
    {
        return HandleDaemonResizeWindow(req);
    }
    if (cmd == "apply_window_mode")
    {
        return HandleDaemonApplyWindowMode(req);
    }
    if (cmd == "focus_window")
    {
        return HandleDaemonFocusWindow(req);
    }
    if (cmd == "open_launcher")
    {
        RunOnUi([this] { OpenLauncherWindow(); });
        return MakeUiOk();
    }
    if (cmd == "close_launcher")
    {
        RunOnUi([this] {
            if (m_launcherWindow)
            {
                m_launcherWindow.Close();
            }
        });
        return MakeUiOk();
    }
    if (cmd == "open_settings")
    {
        const std::string tab = ToUtf8(req.GetNamedString(L"tab", L"addons").c_str());
        RunOnUi([this, tab] { OpenSettingsWindow(tab); });
        return MakeUiOk();
    }
    if (cmd == "settings_screenshot")
    {
        const std::string tab = ToUtf8(req.GetNamedString(L"tab", L"addons").c_str());
        const std::wstring outPath = req.GetNamedString(L"outPath", L"").c_str();
        if (outPath.empty())
        {
            return MakeUiErr("settings_screenshot requires outPath");
        }
        RunOnUi([this, tab] { OpenSettingsWindow(tab); });
        if (!m_settingsWindow)
        {
            return MakeUiErr("SettingsWindow unavailable");
        }
        return m_settingsWindow->CaptureTabScreenshot(tab, std::filesystem::path(outPath));
    }
    if (cmd == "close_settings")
    {
        RunOnUi([this] {
            if (m_settingsWindow)
            {
                m_settingsWindow->Close();
            }
        });
        return MakeUiOk();
    }
    if (cmd == "quit")
    {
        std::thread([this] {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            Finalize(0);
        }).detach();
        return MakeUiOk();
    }
    return MakeUiErr("unknown ui rpc cmd: " + cmd);
}

JsonObject WindowHostApp::HandleDaemonOpenWindow(const JsonObject& req)
{
    const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 1));
    WindowConfig cfg;
    cfg.packageName = ToUtf8(req.GetNamedString(L"packageName", L"").c_str());
    cfg.activity = ToUtf8(req.GetNamedString(L"activity", L"").c_str());
    cfg.width = static_cast<uint32_t>(req.GetNamedNumber(L"width", 720));
    cfg.height = static_cast<uint32_t>(req.GetNamedNumber(L"height", 1080));
    cfg.autoDensity = req.GetNamedBoolean(L"autoDensity", false);
    cfg.autoFps = req.GetNamedBoolean(L"autoFps", false);
    cfg.useModePreset = req.GetNamedBoolean(L"useModePreset", false);
    cfg.windowMode = ToUtf8(req.GetNamedString(L"windowMode", L"tablet").c_str());
    cfg.densityDpi = static_cast<uint32_t>(req.GetNamedNumber(L"densityDpi", 320));
    cfg.fps = static_cast<uint32_t>(req.GetNamedNumber(L"fps", 60));
    if (req.HasKey(L"screenshotPath"))
    {
        cfg.screenshotPath = req.GetNamedString(L"screenshotPath", L"").c_str();
    }
    if (req.HasKey(L"stringExtras"))
    {
        const auto ex = req.GetNamedObject(L"stringExtras");
        for (const auto& kv : ex)
        {
            cfg.stringExtras[ToUtf8(kv.Key().c_str())] = ToUtf8(kv.Value().GetString().c_str());
        }
    }
    cfg.title = L"WSA - " + Widen(cfg.packageName);
    const bool waitForFrame = req.GetNamedBoolean(L"waitForFrame", false);

    auto win = std::make_shared<AndroidWindow>(this, winId, std::move(cfg));
    RunOnUi([&win] { win->Initialize(std::nullopt); });

    // 1. Ask daemon to allocate virtio-gpu hardware scanout
    JsonObject prepReq;
    prepReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"win_prepare_scanout"));
    prepReq.SetNamedValue(L"width", JsonValue::CreateNumberValue(win->config.width));
    prepReq.SetNamedValue(L"height", JsonValue::CreateNumberValue(win->config.height));
    prepReq.SetNamedValue(L"densityDpi", JsonValue::CreateNumberValue(win->config.densityDpi));
    prepReq.SetNamedValue(L"fps", JsonValue::CreateNumberValue(win->config.fps));
    const auto prepResp = m_daemonClient->Call(prepReq, std::chrono::seconds(30));
    if (!prepResp.GetNamedBoolean(L"ok", false))
    {
        RunOnUi([&win] { win->CloseFromUi(); });
        std::thread([this] {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            CheckExitIfDaemonIdle();
        }).detach();
        return prepResp;
    }
    const uint32_t scanoutId = static_cast<uint32_t>(prepResp.GetNamedNumber(L"scanoutId", 0));
    win->scanoutId.store(scanoutId, std::memory_order_release);

    // 2. Register zero-copy SwapChainPanel surface BEFORE guest OpenApp
    RunOnUi([this, &win, scanoutId] {
        win->surface = m_hub->RegisterWindow(
            scanoutId,
            win->panel,
            win->dispatcher,
            win->config.width,
            win->config.height,
            win->counters,
            win->config.screenshotPath,
            0);
        win->surfaceReady.store(true, std::memory_order_release);
    });

    // 3. Ask daemon to launch Android task on that hardware display
    JsonObject openReq;
    openReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"win_open_app"));
    openReq.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
    openReq.SetNamedValue(L"scanoutId", JsonValue::CreateNumberValue(scanoutId));
    openReq.SetNamedValue(L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(win->config.packageName)));
    if (!win->config.activity.empty())
    {
        openReq.SetNamedValue(L"activity", JsonValue::CreateStringValue(winrt::to_hstring(win->config.activity)));
    }
    openReq.SetNamedValue(L"width", JsonValue::CreateNumberValue(win->config.width));
    openReq.SetNamedValue(L"height", JsonValue::CreateNumberValue(win->config.height));
    openReq.SetNamedValue(L"densityDpi", JsonValue::CreateNumberValue(win->config.densityDpi));
    openReq.SetNamedValue(L"fps", JsonValue::CreateNumberValue(win->config.fps));
    if (!win->config.stringExtras.empty())
    {
        JsonObject ex;
        for (const auto& [k, v] : win->config.stringExtras)
        {
            ex.SetNamedValue(winrt::to_hstring(k), JsonValue::CreateStringValue(winrt::to_hstring(v)));
        }
        openReq.SetNamedValue(L"stringExtras", ex);
    }

    const auto opened = m_daemonClient->Call(openReq, std::chrono::seconds(45));
    if (!opened.GetNamedBoolean(L"ok", false))
    {
        m_hub->UnregisterWindow(scanoutId);
        RunOnUi([&win] { win->CloseFromUi(); });
        std::thread([this] {
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
            CheckExitIfDaemonIdle();
        }).detach();
        return opened;
    }

    win->displayId.store(static_cast<uint64_t>(opened.GetNamedNumber(L"displayId", 0)), std::memory_order_release);
    win->width.store(static_cast<uint32_t>(opened.GetNamedNumber(L"width", win->config.width)), std::memory_order_release);
    win->height.store(static_cast<uint32_t>(opened.GetNamedNumber(L"height", win->config.height)), std::memory_order_release);
    win->densityDpi.store(
        static_cast<uint32_t>(opened.GetNamedNumber(L"densityDpi", win->config.densityDpi)),
        std::memory_order_release);
    win->geometryVersion.store(
        static_cast<uint32_t>(opened.GetNamedNumber(L"geometryVersion", 1)),
        std::memory_order_release);
    win->remoteOpen.store(true, std::memory_order_release);

    {
        std::lock_guard lk(m_windowsMutex);
        m_windows.push_back(win);
    }

    JsonObject focReq;
    focReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"win_focus"));
    focReq.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
    focReq.SetNamedValue(L"focused", JsonValue::CreateBooleanValue(true));
    try { m_daemonClient->Call(focReq, std::chrono::seconds(10)); } catch (...) {}
    SetFocusedWindowDirect(winId);

    RunOnUi([&win] {
        win->geometryEventsArmed.store(true, std::memory_order_release);
        win->FocusImeBox();
    });

    if (win->surface && !win->config.screenshotPath.empty())
    {
        win->surface->ArmScreenshot(0);
    }
    bool firstFrameOk = true;
    if (waitForFrame && win->surface)
    {
        firstFrameOk = win->surface->WaitForFirstFrame(std::chrono::seconds(2));
        if (!firstFrameOk)
        {
            // Nudge Android WindowManager focus once if a 1-frame static UI posted its sole frame
            // while wsa-zerocopy pipe was still reconnecting across wsa-window-host restarts.
            try
            {
                JsonObject unfocusReq;
                unfocusReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"win_focus"));
                unfocusReq.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
                unfocusReq.SetNamedValue(L"focused", JsonValue::CreateBooleanValue(false));
                m_daemonClient->Call(unfocusReq, std::chrono::seconds(5));
                m_daemonClient->Call(focReq, std::chrono::seconds(5));
            }
            catch (...)
            {
            }
            firstFrameOk = win->surface->WaitForFirstFrame(std::chrono::seconds(43));
        }
        if (firstFrameOk && !win->config.screenshotPath.empty())
        {
            win->surface->WaitForScreenshot(std::chrono::seconds(15));
        }
    }

    auto resp = MakeUiOk();
    resp.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
    resp.SetNamedValue(L"scanoutId", JsonValue::CreateNumberValue(scanoutId));
    resp.SetNamedValue(L"displayId", JsonValue::CreateNumberValue(static_cast<double>(win->displayId.load())));
    resp.SetNamedValue(L"width", JsonValue::CreateNumberValue(win->width.load()));
    resp.SetNamedValue(L"height", JsonValue::CreateNumberValue(win->height.load()));
    resp.SetNamedValue(L"densityDpi", JsonValue::CreateNumberValue(win->densityDpi.load()));
    resp.SetNamedValue(
        L"windowMode", JsonValue::CreateStringValue(winrt::to_hstring(win->config.windowMode)));
    resp.SetNamedValue(L"firstFrame", JsonValue::CreateBooleanValue(firstFrameOk));
    resp.SetNamedValue(L"luidMatched", JsonValue::CreateBooleanValue(m_hub->LuidMatched()));
    resp.SetNamedValue(
        L"framesPresented",
        JsonValue::CreateNumberValue(static_cast<double>(win->counters.framesPresented.load())));
    resp.SetNamedValue(
        L"screenshotSaved",
        JsonValue::CreateBooleanValue(win->surface && win->surface->ScreenshotSaved()));
    resp.SetNamedValue(
        L"screenshotNonBlack",
        JsonValue::CreateNumberValue(static_cast<double>(win->counters.screenshotNonBlack.load())));
    return resp;
}

JsonObject WindowHostApp::HandleDaemonCloseWindow(const JsonObject& req)
{
    const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    std::shared_ptr<AndroidWindow> target;
    {
        std::lock_guard lk(m_windowsMutex);
        for (const auto& w : m_windows)
        {
            if (w->windowId == winId)
            {
                target = w;
                break;
            }
        }
    }
    if (!target)
    {
        return MakeUiErr("windowId not found in window-host: " + std::to_string(winId));
    }
    const bool removed = CloseRemoteWindow(*target, true);
    {
        std::lock_guard lk(m_windowsMutex);
        std::erase_if(m_windows, [winId](const auto& w) { return w->windowId == winId; });
    }
    auto resp = MakeUiOk();
    resp.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
    resp.SetNamedValue(L"taskRemoved", JsonValue::CreateBooleanValue(removed));
    std::thread([this] {
        std::this_thread::sleep_for(std::chrono::milliseconds(150));
        CheckExitIfDaemonIdle();
    }).detach();
    return resp;
}

JsonObject WindowHostApp::HandleDaemonScreenshotWindow(const JsonObject& req)
{
    const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    const std::wstring path = req.GetNamedString(L"path", L"").c_str();
    if (winId == 0 || path.empty())
    {
        return MakeUiErr("screenshot_window requires windowId and path");
    }
    std::shared_ptr<AndroidWindow> target;
    {
        std::lock_guard lk(m_windowsMutex);
        for (const auto& w : m_windows)
        {
            if (w->windowId == winId)
            {
                target = w;
                break;
            }
        }
    }
    if (!target || !target->surface)
    {
        return MakeUiErr("windowId surface not found: " + std::to_string(winId));
    }
    std::filesystem::path outPath(path);
    std::error_code ec;
    if (outPath.has_parent_path())
    {
        std::filesystem::create_directories(outPath.parent_path(), ec);
    }
    target->surface->RequestScreenshot(outPath);
    const bool saved = target->surface->WaitForScreenshot(std::chrono::seconds(12));
    if (!saved)
    {
        return MakeUiErr("timed out waiting for non-black zero-copy screenshot");
    }
    auto resp = MakeUiOk();
    resp.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
    resp.SetNamedValue(L"path", JsonValue::CreateStringValue(winrt::hstring(outPath.wstring())));
    resp.SetNamedValue(L"width", JsonValue::CreateNumberValue(target->counters.currentWidth.load()));
    resp.SetNamedValue(L"height", JsonValue::CreateNumberValue(target->counters.currentHeight.load()));
    resp.SetNamedValue(
        L"nonBlack",
        JsonValue::CreateNumberValue(static_cast<double>(target->counters.screenshotNonBlack.load())));
    resp.SetNamedValue(
        L"totalPixels",
        JsonValue::CreateNumberValue(static_cast<double>(target->counters.screenshotTotalPixels.load())));
    resp.SetNamedValue(
        L"framesPresented",
        JsonValue::CreateNumberValue(static_cast<double>(target->counters.framesPresented.load())));
    return resp;
}

JsonObject WindowHostApp::HandleDaemonResizeWindow(const JsonObject& req)
{
    const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    const uint32_t newW = static_cast<uint32_t>(req.GetNamedNumber(L"width", 0));
    const uint32_t newH = static_cast<uint32_t>(req.GetNamedNumber(L"height", 0));
    if (winId == 0 || newW < 64 || newH < 64)
    {
        return MakeUiErr("resize_window requires windowId and width/height >= 64");
    }
    std::shared_ptr<AndroidWindow> target;
    {
        std::lock_guard lk(m_windowsMutex);
        for (const auto& w : m_windows)
        {
            if (w->windowId == winId)
            {
                target = w;
                break;
            }
        }
    }
    if (!target)
    {
        return MakeUiErr("windowId not found: " + std::to_string(winId));
    }
    const uint32_t newDpi = static_cast<uint32_t>(
        req.GetNamedNumber(L"densityDpi", target->densityDpi.load()));
    const auto fitted = FitDisplaySize(static_cast<int32_t>(newW), static_cast<int32_t>(newH));
    RunOnUi([&target, fitted] { target->ResizeClient(fitted.width, fitted.height); });
    const bool ok = ApplyGeometry(*target, fitted.width, fitted.height, newDpi);
    if (!ok)
    {
        return MakeUiErr("ApplyGeometry failed for window " + std::to_string(winId));
    }
    auto resp = MakeUiOk();
    resp.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
    resp.SetNamedValue(L"width", JsonValue::CreateNumberValue(target->width.load()));
    resp.SetNamedValue(L"height", JsonValue::CreateNumberValue(target->height.load()));
    resp.SetNamedValue(L"densityDpi", JsonValue::CreateNumberValue(target->densityDpi.load()));
    resp.SetNamedValue(
        L"geometryVersion", JsonValue::CreateNumberValue(target->geometryVersion.load()));
    return resp;
}

JsonObject WindowHostApp::HandleDaemonApplyWindowMode(const JsonObject& req)
{
    std::string mode = ToUtf8(req.GetNamedString(L"windowMode", L"tablet").c_str());
    for (char& c : mode)
    {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (mode != "tablet" && mode != "phone")
    {
        return MakeUiErr("windowMode must be 'tablet' or 'phone'");
    }
    const bool applyOpen = req.GetNamedBoolean(L"applyOpen", true);
    UpdateLauncherModeUi(mode);

    uint32_t applied = 0;
    if (applyOpen)
    {
        std::vector<std::shared_ptr<AndroidWindow>> openWins;
        {
            std::lock_guard lk(m_windowsMutex);
            openWins = m_windows;
        }
        for (const auto& w : openWins)
        {
            if (!w || w->closed.load(std::memory_order_acquire)
                || !w->remoteOpen.load(std::memory_order_acquire))
            {
                continue;
            }
            w->config.windowMode = mode;
            const uint32_t dpi = w->densityDpi.load(std::memory_order_acquire);
            HostOutputSize preset{};
            RunOnUi([&w, &preset, &mode, dpi] {
                if (w->appWindow)
                {
                    const bool isMin = (w->hwnd && ::IsIconic(w->hwnd));
                    if (!isMin && w->appWindow.Presenter().Kind() != AppWindowPresenterKind::Overlapped)
                    {
                        w->appWindow.SetPresenter(AppWindowPresenterKind::Overlapped);
                    }
                    if (!isMin)
                    {
                        if (const auto presenter = w->appWindow.Presenter().try_as<OverlappedPresenter>())
                        {
                            if (presenter.State() == OverlappedPresenterState::Maximized)
                            {
                                presenter.Restore();
                            }
                        }
                    }
                }
                preset = w->ComputeModePresetPixels(mode, dpi > 0 ? dpi : w->config.densityDpi);
                w->ResizeClient(preset.width, preset.height);
            });
            if (preset.width >= 64 && preset.height >= 64
                && ApplyGeometry(*w, preset.width, preset.height, dpi))
            {
                ++applied;
            }
        }
    }
    auto resp = MakeUiOk();
    resp.SetNamedValue(L"windowMode", JsonValue::CreateStringValue(winrt::to_hstring(mode)));
    resp.SetNamedValue(L"appliedWindows", JsonValue::CreateNumberValue(applied));
    return resp;
}

JsonObject WindowHostApp::HandleDaemonFocusWindow(const JsonObject& req)
{
    const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    std::shared_ptr<AndroidWindow> target;
    {
        std::lock_guard lk(m_windowsMutex);
        for (const auto& w : m_windows)
        {
            if (w->windowId == winId)
            {
                target = w;
                break;
            }
        }
    }
    if (!target)
    {
        return MakeUiErr("windowId not found: " + std::to_string(winId));
    }
    RunOnUi([this, &target] {
        if (target->appWindow)
        {
            if (auto presenter = target->appWindow.Presenter().try_as<OverlappedPresenter>())
            {
                if (presenter.State() == OverlappedPresenterState::Minimized)
                {
                    presenter.Restore();
                }
            }
        }
        if (target->window)
        {
            target->window.Activate();
        }
        if (target->hwnd)
        {
            ::SetForegroundWindow(target->hwnd);
        }
        FocusWindow(target.get());
    });
    auto resp = MakeUiOk();
    resp.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
    resp.SetNamedValue(L"focused", JsonValue::CreateBooleanValue(true));
    return resp;
}

void WindowHostApp::UpdateLauncherModeUi(std::string mode, std::wstring statusNote)
{
    const std::string norm = (mode == "phone") ? "phone" : "tablet";
    {
        std::lock_guard lk(m_launcherModeMutex);
        m_cachedWindowMode = norm;
    }
    const std::wstring lbl =
        (norm == "phone") ? L"Mode: Phone (Portrait)" : L"Mode: Tablet (2-Pane)";
    if (m_uiDispatcher)
    {
        m_uiDispatcher.TryEnqueue([this, lbl, statusNote] {
            if (m_launcherOpen.load(std::memory_order_acquire) && m_launcherModeBtn)
            {
                m_launcherModeBtn.Content(box_value(lbl));
            }
            if (!statusNote.empty() && m_launcherOpen.load(std::memory_order_acquire)
                && m_launcherStatusText)
            {
                m_launcherStatusText.Text(statusNote);
            }
        });
    }
}

void WindowHostApp::SyncLauncherModeFromDaemonAsync()
{
    if (!m_daemonClient)
    {
        return;
    }
    std::thread([this] {
        winrt::init_apartment(apartment_type::multi_threaded);
        try
        {
            JsonObject req;
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"window_mode"));
            req.SetNamedValue(L"op", JsonValue::CreateStringValue(L"status"));
            const auto resp = m_daemonClient->Call(req, std::chrono::seconds(10));
            if (resp.GetNamedBoolean(L"ok", false))
            {
                UpdateLauncherModeUi(
                    ToUtf8(resp.GetNamedString(L"windowMode", L"tablet").c_str()));
            }
        }
        catch (...)
        {
        }
        winrt::uninit_apartment();
    }).detach();
}

void WindowHostApp::OpenLauncherWindow()
{
    if (m_launcherOpen.load(std::memory_order_acquire) && m_launcherWindow)
    {
        SyncLauncherModeFromDaemonAsync();
        m_launcherWindow.Activate();
        return;
    }

    auto win = Window();
    win.Title(L"WSA Android App Launcher (WHP Zero-Copy)");
    ResizeWindowClientDips(win, 620, 720);

    Grid root;
    root.Background(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 24, 24, 24)));
    root.Padding(Thickness{16, 16, 16, 16});
    root.AllowDrop(true);

    StackPanel layout;
    layout.Spacing(10);

    TextBlock header;
    header.Text(L"Installed Android Apps (Drag & Drop .apk here to install)");
    header.FontSize(16);
    header.Foreground(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 245, 245, 245)));
    layout.Children().Append(header);

    StackPanel toolbar;
    toolbar.Orientation(Orientation::Horizontal);
    toolbar.Spacing(8);

    Button refreshBtn;
    refreshBtn.Content(box_value(L"Refresh"));
    Button reclaimBtn;
    reclaimBtn.Content(box_value(L"Reclaim RAM"));
    Button sharedBtn;
    sharedBtn.Content(box_value(L"Open Shared Folder"));
    Button modeBtn;
    modeBtn.Content(box_value(L"Mode: Tablet (2-Pane)"));
    Button settingsBtn;
    settingsBtn.Content(box_value(L"Settings"));
    settingsBtn.Click([this](IInspectable const&, RoutedEventArgs const&) {
        OpenSettingsWindow("addons");
    });
    toolbar.Children().Append(refreshBtn);
    toolbar.Children().Append(reclaimBtn);
    toolbar.Children().Append(sharedBtn);
    toolbar.Children().Append(modeBtn);
    toolbar.Children().Append(settingsBtn);
    layout.Children().Append(toolbar);

    TextBlock statusText;
    statusText.Text(L"Loading installed apps...");
    statusText.FontSize(12);
    statusText.Foreground(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(220, 180, 220, 255)));
    layout.Children().Append(statusText);

    StackPanel appList;
    appList.Spacing(6);
    ScrollViewer scroller;
    scroller.Height(520);
    scroller.Content(appList);
    layout.Children().Append(scroller);

    root.Children().Append(layout);
    win.Content(root);

    auto populateAppsRef = std::make_shared<std::function<void()>>();
    std::weak_ptr<std::function<void()>> weakPopulate = populateAppsRef;
    *populateAppsRef = [this, appList, statusText, weakPopulate]() {
        std::thread([this, appList, statusText, weakPopulate] {
            winrt::init_apartment(apartment_type::multi_threaded);
            try
            {
                struct AppRowInfo
                {
                    std::wstring label;
                    std::wstring pkg;
                    std::wstring act;
                    std::wstring iconPngPath;
                    bool isSystem = false;
                };
                JsonObject req;
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"list_apps"));
                const auto resp = m_daemonClient->Call(req, std::chrono::seconds(15));
                std::vector<AppRowInfo> apps;
                if (resp.GetNamedBoolean(L"ok", false) && resp.HasKey(L"apps"))
                {
                    const auto arr = resp.GetNamedArray(L"apps");
                    for (uint32_t i = 0; i < arr.Size(); ++i)
                    {
                        const auto item = arr.GetObjectAt(i);
                        AppRowInfo row;
                        row.label = item.GetNamedString(L"label", L"").c_str();
                        row.pkg = item.GetNamedString(L"packageName", L"").c_str();
                        row.act = item.GetNamedString(L"activity", L"").c_str();
                        row.iconPngPath = item.GetNamedString(L"iconPngPath", L"").c_str();
                        row.isSystem = item.GetNamedBoolean(L"isSystem", false);
                        apps.push_back(std::move(row));
                    }
                }
                m_uiDispatcher.TryEnqueue([this, appList, statusText, weakPopulate, apps = std::move(apps)] {
                    appList.Children().Clear();
                    for (const auto& info : apps)
                    {
                        const auto label = info.label;
                        const auto pkg = info.pkg;
                        const auto act = info.act;

                        Grid rowGrid;
                        ColumnDefinition colMain;
                        colMain.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
                        rowGrid.ColumnDefinitions().Append(colMain);
                        if (!info.isSystem)
                        {
                            ColumnDefinition colDel;
                            colDel.Width(GridLengthHelper::Auto());
                            rowGrid.ColumnDefinitions().Append(colDel);
                        }

                        StackPanel btnContent;
                        btnContent.Orientation(Orientation::Horizontal);
                        btnContent.Spacing(10);

                        if (!info.iconPngPath.empty()
                            && std::filesystem::is_regular_file(info.iconPngPath))
                        {
                            try
                            {
                                Image img;
                                img.Width(28);
                                img.Height(28);
                                std::wstring uriStr = L"file:///"
                                    + std::filesystem::path(info.iconPngPath).generic_wstring();
                                img.Source(BitmapImage(Windows::Foundation::Uri(uriStr)));
                                btnContent.Children().Append(img);
                            }
                            catch (...)
                            {
                            }
                        }

                        TextBlock txt;
                        txt.VerticalAlignment(VerticalAlignment::Center);
                        txt.Text(label + L"  (" + pkg + L")");
                        btnContent.Children().Append(txt);

                        Button btn;
                        btn.HorizontalAlignment(HorizontalAlignment::Stretch);
                        btn.HorizontalContentAlignment(HorizontalAlignment::Left);
                        btn.Content(btnContent);
                        btn.Click([this, pkg, act, statusText](IInspectable const&, RoutedEventArgs const&) {
                            statusText.Text(L"Launching " + pkg + L"...");
                            std::thread([this, pkg, act, statusText] {
                                winrt::init_apartment(apartment_type::multi_threaded);
                                try
                                {
                                    JsonObject launchReq;
                                    launchReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"launch"));
                                    launchReq.SetNamedValue(L"packageName", JsonValue::CreateStringValue(pkg));
                                    if (!act.empty())
                                    {
                                        launchReq.SetNamedValue(L"activity", JsonValue::CreateStringValue(act));
                                    }
                                    launchReq.SetNamedValue(L"autoDensity", JsonValue::CreateBooleanValue(true));
                                    launchReq.SetNamedValue(L"autoFps", JsonValue::CreateBooleanValue(true));
                                    const auto r = m_daemonClient->Call(launchReq, std::chrono::seconds(90));
                                    const auto ok = r.GetNamedBoolean(L"ok", false);
                                    m_uiDispatcher.TryEnqueue([statusText, pkg, ok] {
                                        statusText.Text(ok ? (L"Launched " + pkg) : (L"Launch failed: " + pkg));
                                    });
                                }
                                catch (const std::exception& e)
                                {
                                    const auto msg = Widen(e.what());
                                    m_uiDispatcher.TryEnqueue([statusText, msg] {
                                        statusText.Text(L"Error: " + msg);
                                    });
                                }
                                winrt::uninit_apartment();
                            }).detach();
                        });
                        Grid::SetColumn(btn, 0);
                        rowGrid.Children().Append(btn);

                        if (!info.isSystem)
                        {
                            Button uninstBtn;
                            uninstBtn.Margin(Thickness{6, 0, 0, 0});
                            uninstBtn.Content(box_value(L"Uninstall"));
                            uninstBtn.Click([this, pkg, statusText, weakPopulate](
                                                IInspectable const&, RoutedEventArgs const&) {
                                statusText.Text(L"Uninstalling " + pkg + L"...");
                                std::thread([this, pkg, statusText, weakPopulate] {
                                    winrt::init_apartment(apartment_type::multi_threaded);
                                    try
                                    {
                                        JsonObject uReq;
                                        uReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"uninstall"));
                                        uReq.SetNamedValue(L"packageName", JsonValue::CreateStringValue(pkg));
                                        const auto r = m_daemonClient->Call(uReq, std::chrono::seconds(90));
                                        const bool ok = r.GetNamedBoolean(L"ok", false);
                                        m_uiDispatcher.TryEnqueue([statusText, pkg, ok, weakPopulate] {
                                            statusText.Text(ok
                                                ? (L"Uninstalled " + pkg + L" & removed Start Menu shortcut")
                                                : (L"Uninstall failed: " + pkg));
                                            if (ok)
                                            {
                                                if (auto fn = weakPopulate.lock(); fn && *fn)
                                                {
                                                    (*fn)();
                                                }
                                            }
                                        });
                                    }
                                    catch (const std::exception& e)
                                    {
                                        const auto msg = Widen(e.what());
                                        m_uiDispatcher.TryEnqueue([statusText, msg] {
                                            statusText.Text(L"Uninstall error: " + msg);
                                        });
                                    }
                                    winrt::uninit_apartment();
                                }).detach();
                            });
                            Grid::SetColumn(uninstBtn, 1);
                            rowGrid.Children().Append(uninstBtn);
                        }

                        appList.Children().Append(rowGrid);
                    }
                    statusText.Text(
                        L"Ready (" + std::to_wstring(apps.size())
                        + L" apps, Start Menu synced) - drop any .apk here to install");
                });
            }
            catch (const std::exception& e)
            {
                const auto msg = Widen(e.what());
                m_uiDispatcher.TryEnqueue([statusText, msg] {
                    statusText.Text(L"ListApps failed: " + msg);
                });
            }
            winrt::uninit_apartment();
        }).detach();
    };

    auto populateApps = [populateAppsRef]() {
        if (populateAppsRef && *populateAppsRef)
        {
            (*populateAppsRef)();
        }
    };

    refreshBtn.Click([populateApps](IInspectable const&, RoutedEventArgs const&) { populateApps(); });
    reclaimBtn.Click([this, statusText](IInspectable const&, RoutedEventArgs const&) {
        statusText.Text(L"Reclaiming idle memory...");
        std::thread([this, statusText] {
            winrt::init_apartment(apartment_type::multi_threaded);
            try
            {
                JsonObject req;
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"reclaim"));
                const auto resp = m_daemonClient->Call(req, std::chrono::seconds(60));
                const bool ok = resp.GetNamedBoolean(L"ok", false);
                const std::wstring msg = ok
                    ? (L"Reclaimed: balloon="
                       + std::to_wstring(static_cast<int>(resp.GetNamedNumber(L"balloonActualMb", 0)))
                       + L" MiB, crosvm WS="
                       + std::to_wstring(static_cast<int>(resp.GetNamedNumber(L"crosvmWorkingSetMb", 0)))
                       + L" MiB")
                    : std::wstring(resp.GetNamedString(L"error", L"reclaim rejected").c_str());
                m_uiDispatcher.TryEnqueue([statusText, msg] { statusText.Text(msg); });
            }
            catch (const std::exception& e)
            {
                const auto msg = Widen(e.what());
                m_uiDispatcher.TryEnqueue([statusText, msg] { statusText.Text(msg); });
            }
            winrt::uninit_apartment();
        }).detach();
    });
    sharedBtn.Click([this, statusText](IInspectable const&, RoutedEventArgs const&) {
        std::thread([this, statusText] {
            winrt::init_apartment(apartment_type::multi_threaded);
            try
            {
                JsonObject req;
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"shared_status"));
                const auto resp = m_daemonClient->Call(req, std::chrono::seconds(10));
                const std::wstring dir = resp.GetNamedString(L"hostRoot", L"").c_str();
                if (!dir.empty())
                {
                    ::ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    m_uiDispatcher.TryEnqueue([statusText, dir] {
                        statusText.Text(L"Opened shared folder: " + dir);
                    });
                }
            }
            catch (const std::exception& e)
            {
                const auto msg = Widen(e.what());
                m_uiDispatcher.TryEnqueue([statusText, msg] { statusText.Text(msg); });
            }
            winrt::uninit_apartment();
        }).detach();
    });

    m_launcherModeBtn = modeBtn;
    m_launcherStatusText = statusText;
    SyncLauncherModeFromDaemonAsync();

    modeBtn.Click([this, modeBtn, statusText](IInspectable const&, RoutedEventArgs const&) {
        if (m_modeSwitchInFlight.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }
        modeBtn.IsEnabled(false);
        std::string curMode;
        {
            std::lock_guard lk(m_launcherModeMutex);
            curMode = m_cachedWindowMode;
        }
        const std::string nextMode = (curMode == "tablet") ? "phone" : "tablet";
        statusText.Text(
            nextMode == "tablet"
                ? L"Switching to Tablet Mode (2-Pane Landscape)..."
                : L"Switching to Phone Mode (Compact Portrait)...");
        std::thread([this, modeBtn, statusText, nextMode] {
            winrt::init_apartment(apartment_type::multi_threaded);
            try
            {
                JsonObject req;
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"window_mode"));
                req.SetNamedValue(L"op", JsonValue::CreateStringValue(L"set"));
                req.SetNamedValue(
                    L"mode", JsonValue::CreateStringValue(winrt::to_hstring(nextMode)));
                req.SetNamedValue(L"applyOpen", JsonValue::CreateBooleanValue(true));
                const auto resp = m_daemonClient->Call(req, std::chrono::seconds(45));
                if (resp.GetNamedBoolean(L"ok", false))
                {
                    const uint32_t appliedWins = static_cast<uint32_t>(
                        resp.GetNamedNumber(L"appliedWindows", 0));
                    const std::wstring note =
                        (nextMode == "tablet"
                             ? L"Window Mode: Tablet (1120x760dp 2-Pane)"
                             : L"Window Mode: Phone (412x840dp Portrait)")
                        + (appliedWins > 0
                               ? (L" - resized " + std::to_wstring(appliedWins) + L" open window(s)")
                               : L"");
                    UpdateLauncherModeUi(nextMode, note);
                }
                else
                {
                    const std::wstring err = resp.GetNamedString(L"error", L"switch failed").c_str();
                    m_uiDispatcher.TryEnqueue([statusText, err] {
                        statusText.Text(L"Mode switch failed: " + err);
                    });
                }
            }
            catch (const std::exception& e)
            {
                const auto msg = Widen(e.what());
                m_uiDispatcher.TryEnqueue([statusText, msg] {
                    statusText.Text(L"Mode switch error: " + msg);
                });
            }
            m_uiDispatcher.TryEnqueue([this, modeBtn] {
                if (m_launcherOpen.load(std::memory_order_acquire) && modeBtn)
                {
                    modeBtn.IsEnabled(true);
                }
                m_modeSwitchInFlight.store(false, std::memory_order_release);
            });
            winrt::uninit_apartment();
        }).detach();
    });

    root.DragOver([](IInspectable const&, DragEventArgs const& e) {
        if (e.DataView().Contains(StandardDataFormats::StorageItems()))
        {
            e.AcceptedOperation(DataPackageOperation::Copy);
        }
    });
    root.Drop([this, statusText, populateApps](IInspectable const&, DragEventArgs const& e) {
        if (!e.DataView().Contains(StandardDataFormats::StorageItems()))
        {
            return;
        }
        auto deferral = e.GetDeferral();
        auto asyncOp = e.DataView().GetStorageItemsAsync();
        asyncOp.Completed([this, deferral, statusText, populateApps](auto const& op, auto const&) {
            try
            {
                const auto items = op.GetResults();
                for (uint32_t i = 0; i < items.Size(); ++i)
                {
                    if (const auto file = items.GetAt(i).try_as<StorageFile>())
                    {
                        const std::filesystem::path p(file.Path().c_str());
                        if (p.extension() == L".apk" || p.extension() == L".APK")
                        {
                            m_uiDispatcher.TryEnqueue([statusText, p] {
                                statusText.Text(L"Installing " + p.filename().wstring() + L"...");
                            });
                            std::thread([this, p, statusText, populateApps] {
                                winrt::init_apartment(apartment_type::multi_threaded);
                                try
                                {
                                    JsonObject req;
                                    req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"install"));
                                    req.SetNamedValue(L"apkPath", JsonValue::CreateStringValue(p.wstring()));
                                    const auto r = m_daemonClient->Call(req, std::chrono::seconds(180));
                                    const bool ok = r.GetNamedBoolean(L"ok", false);
                                    const std::wstring installedPkg = r.GetNamedString(L"packageName", L"").c_str();
                                    const std::wstring errMsg = r.GetNamedString(L"error", L"install failed").c_str();
                                    m_uiDispatcher.TryEnqueue([statusText, ok, p, installedPkg, errMsg, populateApps] {
                                        statusText.Text(ok
                                            ? (L"Installed " + installedPkg + L" from " + p.filename().wstring())
                                            : (L"Install failed: " + errMsg));
                                        if (ok) populateApps();
                                    });
                                }
                                catch (const std::exception& ex)
                                {
                                    const auto msg = Widen(ex.what());
                                    m_uiDispatcher.TryEnqueue([statusText, msg] {
                                        statusText.Text(L"Install error: " + msg);
                                    });
                                }
                                winrt::uninit_apartment();
                            }).detach();
                        }
                    }
                }
            }
            catch (...)
            {
            }
            deferral.Complete();
        });
    });

    win.Activated([this](IInspectable const&, WindowActivatedEventArgs const& args) {
        if (args.WindowActivationState() != WindowActivationState::Deactivated)
        {
            SyncLauncherModeFromDaemonAsync();
        }
    });
    win.Closed([this, weakWin = winrt::make_weak(win)](IInspectable const&, WindowEventArgs const&) {
        if (auto closedWin = weakWin.get())
        {
            if (m_launcherWindow && m_launcherWindow != closedWin)
            {
                return;
            }
        }
        m_launcherOpen.store(false, std::memory_order_release);
        m_launcherModeBtn = nullptr;
        m_launcherStatusText = nullptr;
        m_launcherWindow = nullptr;
        CheckExitIfDaemonIdle();
    });

    m_launcherWindow = win;
    m_launcherOpen.store(true, std::memory_order_release);
    win.Activate();
    populateApps();
}

void WindowHostApp::OpenSettingsWindow(const std::string& tab)
{
    if (!m_settingsWindow)
    {
        SettingsWindow::Dependencies deps;
        deps.dispatcher = m_uiDispatcher;
        deps.daemonPipePath = m_options.daemonPipePath;
        deps.zeroCopyHub = m_hub.get();
        deps.onWindowModeChanged = [this](const std::string& mode) {
            UpdateLauncherModeUi(mode);
        };
        deps.onClosed = [this] {
            CheckExitIfDaemonIdle();
        };
        m_settingsWindow = std::make_shared<SettingsWindow>(std::move(deps));
    }
    m_settingsWindow->ShowOrActivate(tab);
}

namespace
{
bool SaveBgraPixelsToPng(
    const std::filesystem::path& outPath, uint32_t width, uint32_t height, const uint8_t* bgra)
{
    if (width == 0 || height == 0 || !bgra)
    {
        return false;
    }
    std::error_code ec;
    if (outPath.has_parent_path())
    {
        std::filesystem::create_directories(outPath.parent_path(), ec);
    }
    winrt::com_ptr<IWICImagingFactory> factory;
    if (FAILED(::CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.put()))))
    {
        return false;
    }
    winrt::com_ptr<IWICStream> stream;
    if (FAILED(factory->CreateStream(stream.put()))
        || FAILED(stream->InitializeFromFilename(outPath.c_str(), GENERIC_WRITE)))
    {
        return false;
    }
    winrt::com_ptr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()))
        || FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache)))
    {
        return false;
    }
    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    if (FAILED(encoder->CreateNewFrame(frame.put(), nullptr)) || FAILED(frame->Initialize(nullptr)))
    {
        return false;
    }
    if (FAILED(frame->SetSize(width, height)))
    {
        return false;
    }
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&fmt)))
    {
        return false;
    }
    const UINT stride = width * 4u;
    const UINT total = stride * height;
    if (FAILED(frame->WritePixels(height, stride, total, const_cast<BYTE*>(bgra)))
        || FAILED(frame->Commit()) || FAILED(encoder->Commit()))
    {
        return false;
    }
    return true;
}

bool CopyUnicodeTextToClipboard(const std::wstring& text) noexcept
{
    if (!::OpenClipboard(nullptr))
    {
        return false;
    }
    ::EmptyClipboard();
    const size_t cb = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = ::GlobalAlloc(GMEM_MOVEABLE, cb);
    if (!hMem)
    {
        ::CloseClipboard();
        return false;
    }
    void* ptr = ::GlobalLock(hMem);
    if (ptr)
    {
        std::memcpy(ptr, text.c_str(), cb);
        ::GlobalUnlock(hMem);
    }
    const HANDLE hSet = ::SetClipboardData(CF_UNICODETEXT, hMem);
    if (!hSet)
    {
        ::GlobalFree(hMem);
    }
    ::CloseClipboard();
    return hSet != nullptr;
}

winrt::fire_and_forget CaptureXamlElementPngAsync(
    Microsoft::UI::Xaml::UIElement element,
    std::filesystem::path shotPath,
    std::shared_ptr<std::promise<void>> done)
{
    try
    {
        Microsoft::UI::Xaml::Media::Imaging::RenderTargetBitmap rtb;
        co_await rtb.RenderAsync(element);
        const auto pixBuf = co_await rtb.GetPixelsAsync();
        const uint32_t w = static_cast<uint32_t>(rtb.PixelWidth());
        const uint32_t h = static_cast<uint32_t>(rtb.PixelHeight());
        if (SaveBgraPixelsToPng(shotPath, w, h, pixBuf.data()))
        {
            std::cout << "whp_guide_screenshot_saved=" << shotPath.string() << " size=" << w << "x"
                      << h << '\n';
            std::cout.flush();
        }
        else
        {
            std::cerr << "whp_guide_screenshot_save_failed w=" << w << " h=" << h << '\n';
        }
    }
    catch (const winrt::hresult_error& e)
    {
        std::cerr << "whp_guide_screenshot_error hr=0x" << std::hex
                  << static_cast<uint32_t>(e.code()) << '\n';
    }
    catch (...)
    {
    }
    done->set_value();
}
}  // namespace

void WindowHostApp::OpenWhpSetupGuideWindow(const wsa::whp::PreflightResult& preflight)
{
    using namespace Microsoft::UI::Xaml;
    using namespace Microsoft::UI::Xaml::Controls;
    using namespace Microsoft::UI::Xaml::Media;
    using namespace Microsoft::UI::Xaml::Media::Imaging;

    Window win;
    win.Title(L"WSA — 需要开启 Windows 虚拟机监控程序平台 (WHP)");
    ResizeWindowClientDips(win, 760, 470);

    Border root;
    root.RequestedTheme(ElementTheme::Dark);
    root.Background(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 17, 24, 39)));
    root.Padding(Thickness{28, 24, 28, 24});

    StackPanel stack;
    stack.Spacing(14);

    TextBlock heading;
    heading.Text(L"未检测到 Windows 虚拟机监控程序平台 (HypervisorPlatform)");
    heading.FontSize(22);
    heading.FontWeight(Windows::UI::Text::FontWeight{600});
    heading.Foreground(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 248, 113, 113)));
    heading.TextWrapping(TextWrapping::Wrap);
    stack.Children().Append(heading);

    TextBlock desc;
    desc.Text(
        L"WSA 依赖 Windows 11 原生用户态虚拟化接口（WinHvPlatform.dll / Windows Hypervisor Platform）"
        L"以普通用户权限运行 Android 17 子系统。当前系统尚未启用该组件或 BIOS/UEFI 虚拟化未开启。\n\n"
        L"请按以下任一方式开启后重启电脑：");
    desc.FontSize(14);
    desc.Foreground(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 229, 231, 235)));
    desc.TextWrapping(TextWrapping::Wrap);
    stack.Children().Append(desc);

    TextBlock step1;
    step1.Text(
        L"方式 1（图形界面）：点击下方“打开 Windows 可选功能”，勾选“Windows 虚拟机监控程序平台”"
        L"（Windows Hypervisor Platform），点击确定并重启 Windows。");
    step1.FontSize(13.5);
    step1.Foreground(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 191, 219, 254)));
    step1.TextWrapping(TextWrapping::Wrap);
    stack.Children().Append(step1);

    TextBlock step2;
    step2.Text(L"方式 2（管理员 PowerShell 命令）：");
    step2.FontSize(13.5);
    step2.Foreground(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 191, 219, 254)));
    stack.Children().Append(step2);

    TextBox cmdBox;
    cmdBox.IsReadOnly(true);
    cmdBox.Text(winrt::hstring(preflight.enablePowerShellCommand));
    cmdBox.FontFamily(FontFamily(L"Consolas"));
    cmdBox.FontSize(13.5);
    stack.Children().Append(cmdBox);

    std::wostringstream diag;
    diag << L"诊断详情: " << Widen(preflight.detail) << L" (hr=0x" << std::hex << preflight.hresult
         << L")";
    TextBlock statusText;
    statusText.Text(diag.str());
    statusText.FontSize(12.5);
    statusText.Foreground(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 156, 163, 175)));
    statusText.TextWrapping(TextWrapping::Wrap);
    stack.Children().Append(statusText);

    StackPanel btnRow;
    btnRow.Orientation(Orientation::Horizontal);
    btnRow.Spacing(12);
    btnRow.Margin(Thickness{0, 8, 0, 0});

    Button openFeatBtn;
    openFeatBtn.Content(box_value(L"打开 Windows 可选功能 (OptionalFeatures.exe)"));
    openFeatBtn.Padding(Thickness{16, 9, 16, 9});
    openFeatBtn.Click([statusText](IInspectable const&, RoutedEventArgs const&) {
        if (wsa::whp::OpenWindowsOptionalFeaturesDialog())
        {
            statusText.Text(
                L"已打开 Windows 可选功能窗口：请勾选“Windows 虚拟机监控程序平台”，确定后重启电脑。");
        }
        else
        {
            statusText.Text(L"未能自动拉起 OptionalFeatures.exe，请手动在开始菜单搜索“启用或关闭 Windows 功能”。");
        }
    });
    btnRow.Children().Append(openFeatBtn);

    const std::wstring psCmd = preflight.enablePowerShellCommand;
    Button copyCmdBtn;
    copyCmdBtn.Content(box_value(L"复制开启命令"));
    copyCmdBtn.Padding(Thickness{16, 9, 16, 9});
    copyCmdBtn.Click([statusText, psCmd](IInspectable const&, RoutedEventArgs const&) {
        if (CopyUnicodeTextToClipboard(psCmd))
        {
            statusText.Text(L"已复制 PowerShell 命令到剪贴板，请在管理员 PowerShell 中粘贴执行并重启。");
        }
    });
    btnRow.Children().Append(copyCmdBtn);

    Button exitBtn;
    exitBtn.Content(box_value(L"退出"));
    exitBtn.Padding(Thickness{18, 9, 18, 9});
    exitBtn.Click([win](IInspectable const&, RoutedEventArgs const&) mutable { win.Close(); });
    btnRow.Children().Append(exitBtn);

    stack.Children().Append(btnRow);
    ScrollViewer scroller;
    scroller.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);
    scroller.HorizontalScrollBarVisibility(ScrollBarVisibility::Disabled);
    scroller.Content(stack);
    root.Child(scroller);
    win.Content(root);

    const int guideExitCode = m_options.whpGuideScreenshotPath.empty() ? 3 : 0;
    if (m_exitCodeOut)
    {
        m_exitCodeOut->store(guideExitCode, std::memory_order_release);
    }

    win.Closed([this, guideExitCode](IInspectable const&, WindowEventArgs const&) {
        if (m_exitCodeOut)
        {
            m_exitCodeOut->store(guideExitCode, std::memory_order_release);
        }
        std::cout << "whp_preflight_guide_closed exit_code=" << guideExitCode << '\n';
        std::cout.flush();
        Application::Current().Exit();
    });

    m_launcherWindow = win;
    win.Activate();
    std::cout << "whp_preflight_guide_shown hypervisor_present=false simulated="
              << (preflight.simulatedMissing ? "true" : "false") << '\n';

    if (!m_options.whpGuideScreenshotPath.empty() || m_options.autoCloseMs > 0)
    {
        const auto shotPath = m_options.whpGuideScreenshotPath;
        const uint32_t closeMs = m_options.autoCloseMs;
        std::thread([this, root, win, shotPath, closeMs]() mutable {
            std::this_thread::sleep_for(std::chrono::milliseconds(700));
            if (!shotPath.empty() && m_uiDispatcher)
            {
                auto done = std::make_shared<std::promise<void>>();
                auto fut = done->get_future();
                if (m_uiDispatcher.TryEnqueue([root, shotPath, done]() {
                        CaptureXamlElementPngAsync(root, shotPath, done);
                    }))
                {
                    fut.wait_for(std::chrono::seconds(10));
                }
            }
            if (closeMs > 0)
            {
                if (closeMs > 700)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(closeMs - 700));
                }
                if (m_uiDispatcher)
                {
                    m_uiDispatcher.TryEnqueue([win]() mutable {
                        try
                        {
                            win.Close();
                        }
                        catch (...)
                        {
                        }
                    });
                }
            }
        }).detach();
    }
}

void WindowHostApp::StartPackagedEntryMode()
{
    using namespace Microsoft::UI::Xaml;
    using namespace Microsoft::UI::Xaml::Controls;
    using namespace Microsoft::UI::Xaml::Media;

    // Inspect packaged WinRT activation event args (.apk FileTypeAssociation or wsa-toast: Protocol)
    if (m_options.activateApkPath.empty() && m_options.activateToastUri.empty()
        && wsa::pkg::IsRunningPackaged())
    {
        try
        {
            const auto actArgs = Windows::ApplicationModel::AppInstance::GetActivatedEventArgs();
            if (actArgs)
            {
                const auto kind = actArgs.Kind();
                if (kind == Windows::ApplicationModel::Activation::ActivationKind::File)
                {
                    if (auto fileArgs =
                            actArgs.try_as<Windows::ApplicationModel::Activation::IFileActivatedEventArgs>())
                    {
                        const auto files = fileArgs.Files();
                        if (files && files.Size() > 0)
                        {
                            if (auto sf = files.GetAt(0).try_as<Windows::Storage::IStorageItem>())
                            {
                                m_options.activateApkPath = std::filesystem::path(sf.Path().c_str());
                            }
                        }
                    }
                }
                else if (kind == Windows::ApplicationModel::Activation::ActivationKind::Protocol)
                {
                    if (auto protoArgs = actArgs.try_as<
                                         Windows::ApplicationModel::Activation::IProtocolActivatedEventArgs>())
                    {
                        if (auto uri = protoArgs.Uri())
                        {
                            m_options.activateToastUri = ToUtf8(uri.RawUri().c_str());
                        }
                    }
                }
            }
        }
        catch (...)
        {
        }
    }

    const auto preflight = wsa::whp::CheckHypervisorPlatform(m_options.simulateWhpMissing);
    if (!preflight.hypervisorPresent)
    {
        OpenWhpSetupGuideWindow(preflight);
        return;
    }

    // WHP is enabled: show responsive bootstrapper window while ensuring wsa-daemon is ready,
    // then dispatch launcher / install-apk / toast-activate cleanly via sibling wsa-ctl.exe!
    Window bootWin;
    bootWin.Title(L"WSA Android Subsystem");
    ResizeWindowClientDips(bootWin, 520, 210);

    Border root;
    root.RequestedTheme(ElementTheme::Dark);
    root.Background(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 17, 24, 39)));
    root.Padding(Thickness{24, 24, 24, 24});

    StackPanel stack;
    stack.Spacing(14);
    stack.VerticalAlignment(VerticalAlignment::Center);

    StackPanel row;
    row.Orientation(Orientation::Horizontal);
    row.Spacing(14);
    ProgressRing ring;
    ring.IsActive(true);
    ring.Width(28);
    ring.Height(28);
    row.Children().Append(ring);

    TextBlock titleText;
    if (!m_options.activateApkPath.empty())
    {
        titleText.Text(L"正在启动 WSA 并安装 APK: " + m_options.activateApkPath.filename().wstring());
    }
    else if (!m_options.activateToastUri.empty())
    {
        titleText.Text(L"正在打开 Android 通知对应应用窗口...");
    }
    else
    {
        titleText.Text(L"正在启动 WSA Android 子系统...");
    }
    titleText.FontSize(16);
    titleText.FontWeight(Windows::UI::Text::FontWeight{600});
    titleText.Foreground(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 243, 244, 246)));
    titleText.VerticalAlignment(VerticalAlignment::Center);
    titleText.TextWrapping(TextWrapping::Wrap);
    row.Children().Append(titleText);
    stack.Children().Append(row);

    TextBlock detailText;
    detailText.Text(L"首次冷启动 Android 17 虚拟机约需 15–25 秒，常驻后二次打开应用仅需 < 1 秒。");
    detailText.FontSize(12.5);
    detailText.Foreground(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 156, 163, 175)));
    detailText.TextWrapping(TextWrapping::Wrap);
    stack.Children().Append(detailText);

    root.Child(stack);
    bootWin.Content(root);
    bootWin.Closed([this](IInspectable const&, WindowEventArgs const&) {
        Application::Current().Exit();
    });
    m_launcherWindow = bootWin;
    bootWin.Activate();

    const auto apkPath = m_options.activateApkPath;
    const auto toastUri = m_options.activateToastUri;
    std::thread([this, bootWin, ring, titleText, detailText, apkPath, toastUri]() mutable {
        std::filesystem::path ctlExe;
        if (wsa::pkg::IsRunningPackaged())
        {
            const auto inst = wsa::pkg::PackagedInstalledLocation();
            if (!inst.empty() && std::filesystem::is_regular_file(inst / L"wsa-ctl.exe"))
            {
                ctlExe = inst / L"wsa-ctl.exe";
            }
        }
        if (ctlExe.empty())
        {
            wchar_t selfBuf[MAX_PATH * 2]{};
            ::GetModuleFileNameW(nullptr, selfBuf, static_cast<DWORD>(std::size(selfBuf)));
            const auto selfDir = std::filesystem::path(selfBuf).parent_path();
            const std::array<std::filesystem::path, 2> cands = {
                selfDir / L"wsa-ctl.exe",
                selfDir / L".." / L".." / L".." / L".." / L"ctl" / L"bin" / L"Release" / L"x64"
                    / L"wsa-ctl.exe",
            };
            for (const auto& c : cands)
            {
                if (std::filesystem::is_regular_file(c))
                {
                    ctlExe = c;
                    break;
                }
            }
        }

        auto quoteWinArg = [](std::wstring_view s) -> std::wstring {
            std::wstring out = L"\"";
            size_t bsCount = 0;
            for (wchar_t ch : s)
            {
                if (ch == L'\\')
                {
                    ++bsCount;
                }
                else if (ch == L'"')
                {
                    out.append(bsCount * 2 + 1, L'\\');
                    out.push_back(L'"');
                    bsCount = 0;
                }
                else
                {
                    out.append(bsCount, L'\\');
                    bsCount = 0;
                    out.push_back(ch);
                }
            }
            out.append(bsCount * 2, L'\\');
            out.push_back(L'"');
            return out;
        };

        std::wstring cmdLine = quoteWinArg(ctlExe.wstring()) + L" ";
        if (!apkPath.empty())
        {
            cmdLine += L"install-apk " + quoteWinArg(apkPath.wstring());
        }
        else if (!toastUri.empty())
        {
            cmdLine += L"toast-activate " + quoteWinArg(Widen(toastUri));
        }
        else
        {
            cmdLine += L"launcher";
        }

        SECURITY_ATTRIBUTES pipeSa{};
        pipeSa.nLength = sizeof(pipeSa);
        pipeSa.bInheritHandle = TRUE;
        HANDLE hReadOut = nullptr;
        HANDLE hWriteOut = nullptr;
        const bool hasPipe = (::CreatePipe(&hReadOut, &hWriteOut, &pipeSa, 0) != FALSE);
        if (hasPipe)
        {
            ::SetHandleInformation(hReadOut, HANDLE_FLAG_INHERIT, 0);
        }

        STARTUPINFOW si{};
        si.cb = sizeof(si);
        if (hasPipe)
        {
            si.dwFlags = STARTF_USESTDHANDLES;
            si.hStdInput = ::GetStdHandle(STD_INPUT_HANDLE);
            si.hStdOutput = hWriteOut;
            si.hStdError = hWriteOut;
        }
        PROCESS_INFORMATION pi{};
        DWORD exitCode = 1;
        std::string capturedOutput;
        if (!ctlExe.empty()
            && ::CreateProcessW(
                ctlExe.c_str(),
                cmdLine.data(),
                nullptr,
                nullptr,
                hasPipe ? TRUE : FALSE,
                CREATE_NO_WINDOW,
                nullptr,
                ctlExe.parent_path().c_str(),
                &si,
                &pi))
        {
            if (hasPipe)
            {
                ::CloseHandle(hWriteOut);
                hWriteOut = nullptr;
                std::thread reader([hReadOut, &capturedOutput] {
                    char buf[4096];
                    DWORD got = 0;
                    while (::ReadFile(hReadOut, buf, sizeof(buf), &got, nullptr) && got > 0)
                    {
                        if (capturedOutput.size() < 16384)
                        {
                            capturedOutput.append(buf, got);
                        }
                    }
                });
                const DWORD waitRes = ::WaitForSingleObject(pi.hProcess, 240000);
                if (waitRes == WAIT_TIMEOUT)
                {
                    ::TerminateProcess(pi.hProcess, 1);
                    exitCode = 124;
                }
                else
                {
                    ::GetExitCodeProcess(pi.hProcess, &exitCode);
                }
                reader.join();
                ::CloseHandle(hReadOut);
                hReadOut = nullptr;
            }
            else
            {
                ::WaitForSingleObject(pi.hProcess, 240000);
                ::GetExitCodeProcess(pi.hProcess, &exitCode);
            }
            ::CloseHandle(pi.hThread);
            ::CloseHandle(pi.hProcess);
        }
        else
        {
            if (hWriteOut) ::CloseHandle(hWriteOut);
            if (hReadOut) ::CloseHandle(hReadOut);
            capturedOutput = "cannot launch wsa-ctl.exe (err=" + std::to_string(::GetLastError()) + ")";
        }

        if (exitCode == 0)
        {
            if (m_exitCodeOut)
            {
                m_exitCodeOut->store(0, std::memory_order_release);
            }
            if (m_uiDispatcher)
            {
                m_uiDispatcher.TryEnqueue([bootWin]() mutable {
                    try
                    {
                        bootWin.Close();
                    }
                    catch (...)
                    {
                    }
                });
            }
        }
        else
        {
            if (m_exitCodeOut)
            {
                m_exitCodeOut->store(static_cast<int>(exitCode), std::memory_order_release);
            }
            std::string extractedErr;
            std::istringstream iss(capturedOutput);
            std::string line;
            while (std::getline(iss, line))
            {
                while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
                {
                    line.pop_back();
                }
                if (line.empty()) continue;
                if (line.front() == '{')
                {
                    try
                    {
                        const auto jo = JsonObject::Parse(winrt::to_hstring(line));
                        const auto errStr = ToUtf8(jo.GetNamedString(L"error", L"").c_str());
                        if (!errStr.empty())
                        {
                            extractedErr = errStr;
                            continue;
                        }
                    }
                    catch (...)
                    {
                    }
                }
                extractedErr = line;
            }
            std::wstring errHeading = !apkPath.empty()
                ? (L"APK 安装失败 (rc=" + std::to_wstring(exitCode) + L")")
                : (!toastUri.empty()
                       ? (L"打开通知失败 (rc=" + std::to_wstring(exitCode) + L")")
                       : (L"WSA 启动失败 (rc=" + std::to_wstring(exitCode) + L")"));
            std::wstring errDetail;
            if (!extractedErr.empty())
            {
                errDetail = Widen(extractedErr);
                if (extractedErr.find("INSTALL_FAILED_NO_MATCHING_ABIS") != std::string::npos)
                {
                    errDetail += L"\n\n提示：该 APK 仅包含 ARM (arm64-v8a) 原生库，当前安装的系统镜像未启用 ARM64 转译。";
                }
            }
            else
            {
                errDetail = L"请检查 LocalState\\logs\\ 目录中的守护进程日志。";
            }
            if (m_uiDispatcher)
            {
                m_uiDispatcher.TryEnqueue(
                    [bootWin, ring, titleText, detailText, errHeading, errDetail]() mutable {
                        ring.IsActive(false);
                        ring.Visibility(Visibility::Collapsed);
                        titleText.Text(errHeading);
                        titleText.Foreground(
                            SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 248, 113, 113)));
                        detailText.Text(errDetail);
                        ResizeWindowClientDips(bootWin, 580, 270);
                    });
            }
        }
    }).detach();
}

void WindowHostApp::CheckExitIfDaemonIdle()
{
    if (!m_options.IsDaemonAttached() || m_closing.load(std::memory_order_acquire))
    {
        return;
    }
    if (m_launcherOpen.load(std::memory_order_acquire)
        || (m_settingsWindow && m_settingsWindow->IsOpen()))
    {
        return;
    }
    bool empty = false;
    {
        std::lock_guard lk(m_windowsMutex);
        empty = std::all_of(m_windows.begin(), m_windows.end(), [](const auto& w) {
            return w->closed.load(std::memory_order_acquire);
        });
    }
    if (empty)
    {
        Finalize(0);
    }
}

void WindowHostApp::NotifyWindowLoaded()
{
    if (!m_options.IsDaemonAttached()
        && !m_closing.load(std::memory_order_acquire)
        && !m_sessionStarted.exchange(true, std::memory_order_acq_rel))
    {
        StartSession();
    }
}

void WindowHostApp::StartControlWorker()
{
    m_controlThread = std::thread([this] {
        winrt::init_apartment(apartment_type::multi_threaded);
        for (;;)
        {
            std::function<void()> action;
            {
                std::unique_lock lock(m_asyncControlMutex);
                m_asyncControlCondition.wait(lock, [this] {
                    return m_closing.load(std::memory_order_acquire) || !m_asyncControls.empty();
                });
                if (m_asyncControls.empty())
                {
                    break;
                }
                action = std::move(m_asyncControls.front().action);
                m_asyncControls.pop_front();
            }
            action();
        }
        winrt::uninit_apartment();
    });
    m_controlThread.detach();
}

void WindowHostApp::OpenRemoteWindow(AndroidWindow& win, uint32_t nextWindowId)
{
    win.windowId = nextWindowId;
    const uint32_t w = win.config.width;
    const uint32_t h = win.config.height;
    const uint32_t dpi = win.config.densityDpi;
    const uint32_t fps = win.config.fps;
    const uint32_t scanoutId = m_displayCtrl->AddDisplay(w, h, dpi, fps);
    win.scanoutId.store(scanoutId, std::memory_order_release);

    RunOnUi([this, &win, scanoutId, w, h] {
        win.surface = m_hub->RegisterWindow(
            scanoutId,
            win.panel,
            win.dispatcher,
            w,
            h,
            win.counters,
            win.config.screenshotPath,
            win.config.screenshotDelaySeconds);
        if (m_options.compositionScaleTest)
        {
            win.surface->RunCompositionScaleTest();
        }
        win.surfaceReady.store(true, std::memory_order_release);
    });

    const auto opened = m_control->OpenApp(
        win.windowId,
        win.config.packageName,
        win.config.activity,
        scanoutId,
        w,
        h,
        dpi,
        fps,
        win.config.stringExtras);
    win.displayId.store(static_cast<uint64_t>(opened.GetNamedNumber(L"displayId")), std::memory_order_release);
    win.geometryVersion.store(
        static_cast<uint32_t>(opened.GetNamedNumber(L"geometryVersion")), std::memory_order_release);
    win.width.store(static_cast<uint32_t>(opened.GetNamedNumber(L"width")), std::memory_order_release);
    win.height.store(static_cast<uint32_t>(opened.GetNamedNumber(L"height")), std::memory_order_release);
    win.densityDpi.store(
        static_cast<uint32_t>(opened.GetNamedNumber(L"densityDpi")), std::memory_order_release);
    win.remoteOpen.store(true, std::memory_order_release);

    if (win.surface && !win.config.screenshotPath.empty()
        && (win.config.screenshotDelaySeconds > 0 || !m_options.IsAutomated()))
    {
        win.surface->ArmScreenshot(win.config.screenshotDelaySeconds);
    }
    std::cout << "open_app window=" << win.windowId
              << " scanout=" << scanoutId
              << " " << ToUtf8(opened.Stringify().c_str()) << '\n';
}

bool WindowHostApp::CloseRemoteWindow(AndroidWindow& win, bool closeUi)
{
    bool taskRemoved = true;
    const uint32_t sid = win.scanoutId.exchange(0, std::memory_order_acq_rel);
    if (win.remoteOpen.exchange(false, std::memory_order_acq_rel))
    {
        if (m_options.IsDaemonAttached() && m_daemonClient)
        {
            JsonObject req;
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"win_close"));
            req.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(win.windowId));
            req.SetNamedValue(L"scanoutId", JsonValue::CreateNumberValue(sid));
            try
            {
                const auto resp = m_daemonClient->Call(req, std::chrono::seconds(15));
                taskRemoved = resp.GetNamedBoolean(L"taskRemoved", false);
            }
            catch (...)
            {
            }
        }
        else if (m_control)
        {
            const auto response = m_control->CloseWindow(win.windowId);
            taskRemoved = response.GetNamedBoolean(L"taskRemoved", false);
        }
    }
    if (sid >= 1)
    {
        if (!m_options.IsDaemonAttached())
        {
            try
            {
                if (m_displayCtrl)
                {
                    m_displayCtrl->RemoveDisplay(sid);
                }
            }
            catch (...)
            {
            }
        }
        if (m_hub)
        {
            m_hub->UnregisterWindow(sid);
        }
    }
    win.surfaceReady.store(false, std::memory_order_release);
    win.surface.reset();
    if (closeUi)
    {
        RunOnUi([&win] { win.CloseFromUi(); });
    }
    return taskRemoved;
}

void WindowHostApp::StartSession()
{
    m_sessionThread = std::thread([this] {
        try
        {
            m_displayCtrl->WaitReady(std::chrono::seconds(m_options.connectWaitSeconds));
            const uint32_t requiredMinor =
                m_options.f4Acceptance ? 7u : (m_options.f1Acceptance ? 5u : 4u);
            auto control = ControlClient::ConnectAndHelloWithRetry(
                m_options.controlPipePath,
                std::chrono::seconds(m_options.connectWaitSeconds),
                requiredMinor,
                "wsa-window-host");
            m_sessionId = control->SessionId();
            std::cout << "session_id=" << m_sessionId
                      << " protocol=1." << control->NegotiatedMinor() << '\n';
            if (!m_options.skipInstall)
            {
                std::cout << "installing " << m_options.apkPath.string() << '\n';
                control->Install(m_options.apkPath, m_options.packageName);
                std::cout << "install=ok\n";
            }
            m_control = std::move(control);
            m_geometryTx = std::make_unique<GeometryTxEngine>(*m_displayCtrl, *m_control);

            if (m_options.IsAutomated())
            {
                m_acceptanceRunning.store(true, std::memory_order_release);
            }

            uint32_t maxFps = 60;
            for (const auto& win : m_windows)
            {
                maxFps = std::max(maxFps, win->config.fps);
            }
            try
            {
                m_displayCtrl->ResizeDisplay(0, 256, 256, 160, maxFps);
            }
            catch (...)
            {
            }

            for (auto& win : m_windows)
            {
                OpenRemoteWindow(*win, win->windowId);
            }
            m_controlReady.store(true, std::memory_order_release);

            if (!m_windows.empty())
            {
                m_control->SetFocus(m_windows[0]->windowId, true);
                SetFocusedWindowDirect(m_windows[0]->windowId);
            }

            StartStatisticsTimer();
            if (m_options.stressCycles > 0)
            {
                RunE1Stress(*this);
            }
            else if (m_options.c3Acceptance)
            {
                RunC3Acceptance(*this);
            }
            else if (m_options.f1Acceptance)
            {
                RunF1Acceptance(*this);
            }
            else if (m_options.f4Acceptance)
            {
                RunF4Acceptance(*this);
            }
            else if (m_options.acceptance)
            {
                RunC2Acceptance(*this);
            }
            else
            {
                RunOnUi([this] {
                    for (const auto& win : m_windows)
                    {
                        win->geometryEventsArmed.store(true, std::memory_order_release);
                    }
                    if (!m_windows.empty())
                    {
                        m_windows[0]->FocusImeBox();
                    }
                });
            }
        }
        catch (const std::exception& error)
        {
            ReportError(nullptr, error.what());
            if (m_options.IsAutomated())
            {
                Finalize(1);
            }
        }
    });
    m_sessionThread.detach();
}

void WindowHostApp::StartStatisticsTimer()
{
    std::thread([this] {
        while (!m_closing.load(std::memory_order_acquire))
        {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            std::vector<std::shared_ptr<AndroidWindow>> snapshot;
            {
                std::lock_guard lk(m_windowsMutex);
                snapshot = m_windows;
            }
            for (const auto& win : snapshot)
            {
                if (win->closed.load(std::memory_order_acquire))
                {
                    continue;
                }
                const auto [p50, p95] = win->counters.ComputeLatencyP50P95();
                std::ostringstream stream;
                if (snapshot.size() > 1)
                {
                    stream << "window=" << win->windowId
                           << " scanout=" << win->scanoutId.load()
                           << " display=" << win->displayId.load()
                           << " geometry=" << win->width.load() << "x" << win->height.load()
                           << "@" << win->densityDpi.load()
                           << " v" << win->geometryVersion.load()
                           << " presented=" << win->counters.framesPresented.load()
                           << " handoff_p95_ms=" << std::fixed << std::setprecision(2) << p95
                           << " vram_mb=" << std::setprecision(1) << m_hub->QueryLocalVramUsageMB();
                    std::cout << "c3_performance " << stream.str() << '\n';
                }
                else
                {
                    stream << "scanout=" << win->scanoutId.load()
                           << " display=" << win->displayId.load()
                           << " size=" << win->counters.currentWidth.load() << "x"
                           << win->counters.currentHeight.load()
                           << " presented=" << win->counters.framesPresented.load()
                           << " dropped=" << win->counters.framesDropped.load()
                           << " handoff_p50_ms=" << std::fixed << std::setprecision(2) << p50
                           << " handoff_p95_ms=" << p95
                           << " vram_mb=" << std::setprecision(1) << m_hub->QueryLocalVramUsageMB()
                           << " zeroCopy=true";
                    std::cout << "performance " << stream.str() << '\n';
                }
                win->UpdateStatusText(stream.str());
            }
        }
    }).detach();
}

void WindowHostApp::QueueControl(
    std::function<void()> action, uint32_t coalesceWindowId, bool coalescableMove)
{
    std::lock_guard lock(m_asyncControlMutex);
    if (m_closing.load(std::memory_order_acquire))
    {
        return;
    }
    if (coalescableMove && !m_asyncControls.empty()
        && m_asyncControls.back().coalescableMove
        && m_asyncControls.back().coalesceWindowId == coalesceWindowId)
    {
        m_asyncControls.back().action = std::move(action);
        m_asyncControlCondition.notify_one();
        return;
    }
    if (m_asyncControls.size() >= 512)
    {
        m_asyncControls.pop_front();
    }
    m_asyncControls.push_back(QueuedControlAction{std::move(action), coalesceWindowId, coalescableMove});
    m_asyncControlCondition.notify_one();
}

void WindowHostApp::QueueGeometry(AndroidWindow& win)
{
    if (!win.hwnd || win.closed.load(std::memory_order_acquire))
    {
        return;
    }
    if (win.geometryTransition.load(std::memory_order_acquire))
    {
        win.geometryPending.store(true, std::memory_order_release);
        return;
    }
    HostOutputSize client{};
    try
    {
        client = GetHostOutputSize(win.hwnd, false);
    }
    catch (...)
    {
        return;
    }
    if (client.width < 64 || client.height < 64)
    {
        return;
    }
    const uint32_t density = std::clamp<uint32_t>(win.baseAndroidDpi, 72, 640);
    const auto fitted = FitDisplaySize(
        static_cast<int32_t>(client.width), static_cast<int32_t>(client.height));
    if (fitted.width == win.width.load(std::memory_order_acquire)
        && fitted.height == win.height.load(std::memory_order_acquire)
        && density == win.densityDpi.load(std::memory_order_acquire))
    {
        return;
    }
    const uint64_t key =
        ((static_cast<uint64_t>(fitted.width) << 16) | fitted.height) << 16 | density;
    auto prev = win.queuedGeometryKey.load(std::memory_order_acquire);
    while (prev != key
        && !win.queuedGeometryKey.compare_exchange_weak(
            prev, key, std::memory_order_acq_rel, std::memory_order_acquire))
    {
    }
    if (prev == key)
    {
        return;
    }
    QueueControl([this, &win, w = fitted.width, h = fitted.height, d = density] {
        ApplyGeometry(win, w, h, d);
    });
}

bool WindowHostApp::ApplyGeometry(
    AndroidWindow& win, uint32_t width, uint32_t height, uint32_t densityDpi)
{
    std::lock_guard geomLock(win.geometryMutex);
    if (!win.remoteOpen.load(std::memory_order_acquire)
        || win.closed.load(std::memory_order_acquire))
    {
        return false;
    }
    if (!m_options.IsDaemonAttached() && !m_geometryTx)
    {
        return false;
    }
    const uint32_t scanoutId = win.scanoutId.load(std::memory_order_acquire);
    if (scanoutId == 0)
    {
        return false;
    }
    if (width == win.width.load(std::memory_order_acquire)
        && height == win.height.load(std::memory_order_acquire)
        && densityDpi == win.densityDpi.load(std::memory_order_acquire))
    {
        return true;
    }

    win.geometryTransition.store(true, std::memory_order_release);
    if (win.dispatcher)
    {
        win.dispatcher.TryEnqueue([&win] { win.ResetInputState(); });
    }
    try
    {
        const uint32_t expectedVersion = win.geometryVersion.load(std::memory_order_acquire);
        GeometryTxResult tx{};
        if (m_options.IsDaemonAttached())
        {
            JsonObject req;
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"win_resize"));
            req.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(win.windowId));
            req.SetNamedValue(L"scanoutId", JsonValue::CreateNumberValue(scanoutId));
            req.SetNamedValue(L"width", JsonValue::CreateNumberValue(width));
            req.SetNamedValue(L"height", JsonValue::CreateNumberValue(height));
            req.SetNamedValue(L"densityDpi", JsonValue::CreateNumberValue(densityDpi));
            req.SetNamedValue(L"fps", JsonValue::CreateNumberValue(win.config.fps));
            req.SetNamedValue(L"expectedGeometryVersion", JsonValue::CreateNumberValue(expectedVersion));
            const auto resp = m_daemonClient->Call(req, std::chrono::seconds(30));
            if (!resp.GetNamedBoolean(L"ok", false))
            {
                throw std::runtime_error(ToUtf8(resp.GetNamedString(L"error", L"win_resize failed").c_str()));
            }
            tx.width = static_cast<uint32_t>(resp.GetNamedNumber(L"width"));
            tx.height = static_cast<uint32_t>(resp.GetNamedNumber(L"height"));
            tx.densityDpi = static_cast<uint32_t>(resp.GetNamedNumber(L"densityDpi"));
            tx.geometryVersion = static_cast<uint32_t>(resp.GetNamedNumber(L"geometryVersion"));
            tx.streamReset = resp.GetNamedBoolean(L"streamReset", false);
        }
        else
        {
            tx = m_geometryTx->Resize(
                win.windowId, scanoutId, width, height, densityDpi, win.config.fps, expectedVersion);
        }
        win.width.store(tx.width, std::memory_order_release);
        win.height.store(tx.height, std::memory_order_release);
        win.densityDpi.store(tx.densityDpi, std::memory_order_release);
        win.geometryVersion.store(tx.geometryVersion, std::memory_order_release);
        std::cout << "geometry window=" << win.windowId
                  << " scanout=" << scanoutId
                  << " display=" << win.displayId.load()
                  << " width=" << tx.width
                  << " height=" << tx.height
                  << " densityDpi=" << tx.densityDpi
                  << " version=" << tx.geometryVersion
                  << " streamReset=" << (tx.streamReset ? "true" : "false") << '\n';

        const bool sizePresented =
            win.surface && win.surface->WaitForSize(tx.width, tx.height, std::chrono::seconds(20));
        win.queuedGeometryKey.store(0, std::memory_order_release);
        win.geometryTransition.store(false, std::memory_order_release);
        if (win.dispatcher)
        {
            win.dispatcher.TryEnqueue([this, &win] {
                if (win.surface && !win.closed.load(std::memory_order_acquire))
                {
                    win.surface->UpdateCompositionScale();
                }
                if (win.geometryPending.exchange(false, std::memory_order_acq_rel)
                    && !win.closed.load(std::memory_order_acquire))
                {
                    QueueGeometry(win);
                }
            });
        }
        return sizePresented;
    }
    catch (const std::exception& error)
    {
        win.queuedGeometryKey.store(0, std::memory_order_release);
        win.geometryTransition.store(false, std::memory_order_release);
        if (win.geometryPending.exchange(false, std::memory_order_acq_rel) && win.dispatcher)
        {
            win.dispatcher.TryEnqueue([this, &win] {
                if (!win.closed.load(std::memory_order_acquire))
                {
                    QueueGeometry(win);
                }
            });
        }
        m_geometryFailures.fetch_add(1, std::memory_order_relaxed);
        ReportError(&win, "UpdateGeometry failed: " + std::string(error.what()));
        return false;
    }
}

void WindowHostApp::SetFocusedWindowDirect(uint32_t windowId)
{
    m_focusedWindow.store(windowId, std::memory_order_release);
    std::lock_guard lk(m_windowsMutex);
    for (const auto& w : m_windows)
    {
        w->focused.store(w->windowId == windowId, std::memory_order_release);
    }
}

void WindowHostApp::FocusWindow(AndroidWindow* win)
{
    const uint64_t token = m_focusToken.fetch_add(1, std::memory_order_acq_rel) + 1;
    const uint32_t targetId = win ? win->windowId : 0u;
    SetFocusedWindowDirect(targetId);
    QueueControl([this, targetId, token] {
        if (token != m_focusToken.load(std::memory_order_acquire))
        {
            return;
        }
        std::vector<std::shared_ptr<AndroidWindow>> snapshot;
        {
            std::lock_guard lk(m_windowsMutex);
            snapshot = m_windows;
        }
        try
        {
            auto sendFocus = [this](uint32_t id, bool f) {
                if (m_options.IsDaemonAttached())
                {
                    JsonObject req;
                    req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"win_focus"));
                    req.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(id));
                    req.SetNamedValue(L"focused", JsonValue::CreateBooleanValue(f));
                    m_daemonClient->Call(req, std::chrono::seconds(10));
                }
                else if (m_control)
                {
                    m_control->SetFocus(id, f);
                }
            };
            bool targetRemoteOpen = false;
            for (const auto& w : snapshot)
            {
                if (w->remoteOpen.load(std::memory_order_acquire))
                {
                    if (w->windowId == targetId)
                    {
                        targetRemoteOpen = true;
                    }
                    else
                    {
                        sendFocus(w->windowId, false);
                    }
                }
            }
            if (targetId != 0 && targetRemoteOpen)
            {
                sendFocus(targetId, true);
            }
        }
        catch (const std::exception& e)
        {
            ReportError(nullptr, std::string("SetFocus failed: ") + e.what());
        }
    });
}

void WindowHostApp::HandleActivation(AndroidWindow& win, bool activated)
{
    if (win.closed.load(std::memory_order_acquire)
        || m_acceptanceRunning.load(std::memory_order_acquire)
        || !m_controlReady.load(std::memory_order_acquire))
    {
        return;
    }
    if (activated)
    {
        FocusWindow(&win);
    }
    else if (m_focusedWindow.load(std::memory_order_acquire) == win.windowId)
    {
        FocusWindow(nullptr);
    }
}

void WindowHostApp::HandleWindowClosed(AndroidWindow& win)
{
    win.closed.store(true, std::memory_order_release);
    if (win.remoteOpen.exchange(false, std::memory_order_acq_rel))
    {
        const uint32_t winId = win.windowId;
        const uint32_t sid = win.scanoutId.exchange(0, std::memory_order_acq_rel);
        QueueControl([this, &win, winId, sid] {
            if (m_options.IsDaemonAttached() && m_daemonClient)
            {
                JsonObject req;
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"win_close"));
                req.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
                req.SetNamedValue(L"scanoutId", JsonValue::CreateNumberValue(sid));
                try { m_daemonClient->Call(req, std::chrono::seconds(15)); } catch (...) {}
            }
            else
            {
                try { if (m_control) m_control->CloseWindow(winId); } catch (...) {}
                if (sid >= 1)
                {
                    try { if (m_displayCtrl) m_displayCtrl->RemoveDisplay(sid); } catch (...) {}
                }
            }
            if (sid >= 1 && m_hub)
            {
                m_hub->UnregisterWindow(sid);
            }
            win.surface.reset();
            if (m_options.IsDaemonAttached())
            {
                {
                    std::lock_guard lk(m_windowsMutex);
                    std::erase_if(m_windows, [winId](const auto& w) { return w->windowId == winId; });
                }
                CheckExitIfDaemonIdle();
            }
        });
    }
    if (!m_options.IsDaemonAttached()
        && !m_acceptanceRunning.load(std::memory_order_acquire)
        && AllWindowsClosed()
        && !m_closing.load(std::memory_order_acquire))
    {
        Finalize(0);
    }
}

void WindowHostApp::SendInput(AndroidWindow& win, const JsonObject& payload, bool coalescableMove)
{
    QueueControl([this, &win, copy = payload]() mutable {
        if (!win.remoteOpen.load(std::memory_order_acquire)
            || win.geometryTransition.load(std::memory_order_acquire))
        {
            return;
        }
        const auto kind = copy.GetNamedString(L"kind", L"");
        const uint32_t currentVer = win.geometryVersion.load(std::memory_order_acquire);
        if (kind == L"key" || kind == L"text")
        {
            copy.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(currentVer));
        }
        else if (static_cast<uint32_t>(copy.GetNamedNumber(L"geometryVersion", 0)) != currentVer)
        {
            return;
        }
        try
        {
            if (m_options.IsDaemonAttached())
            {
                JsonObject req;
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"win_input"));
                req.SetNamedValue(L"payload", copy);
                const auto resp = m_daemonClient->Call(req, std::chrono::seconds(10));
                if (!resp.GetNamedBoolean(L"ok", false))
                {
                    throw std::runtime_error(
                        ToUtf8(resp.GetNamedString(L"error", L"win_input failed").c_str()));
                }
            }
            else if (m_control)
            {
                m_control->Input(copy);
            }
        }
        catch (const std::exception& e)
        {
            m_inputFailures.fetch_add(1, std::memory_order_relaxed);
            ReportError(&win, std::string("Input failed: ") + e.what());
        }
    }, win.windowId, coalescableMove);
}

void WindowHostApp::SendFastInput(
    AndroidWindow& win, const FastInputPacket& packet, bool coalescableMove)
{
    QueueControl([this, &win, pkt = packet]() mutable {
        if (!win.remoteOpen.load(std::memory_order_acquire)
            || win.geometryTransition.load(std::memory_order_acquire))
        {
            return;
        }
        const uint32_t currentVer = win.geometryVersion.load(std::memory_order_acquire);
        if (pkt.geometryVersion != currentVer)
        {
            return;
        }
        try
        {
            if (m_options.IsDaemonAttached())
            {
                JsonObject req;
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"win_fast_input"));
                req.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(pkt.windowId));
                req.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(pkt.geometryVersion));
                req.SetNamedValue(L"kind", JsonValue::CreateNumberValue(pkt.kind));
                req.SetNamedValue(L"x", JsonValue::CreateNumberValue(pkt.x));
                req.SetNamedValue(L"y", JsonValue::CreateNumberValue(pkt.y));
                req.SetNamedValue(L"vScroll", JsonValue::CreateNumberValue(pkt.vScroll));
                req.SetNamedValue(L"hScroll", JsonValue::CreateNumberValue(pkt.hScroll));
                req.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(pkt.metaState));
                m_daemonClient->Call(req, std::chrono::seconds(5));
            }
            else if (m_control)
            {
                m_control->SendFastInput(pkt);
            }
            m_fastInputsSent.fetch_add(1, std::memory_order_relaxed);
        }
        catch (const std::exception& e)
        {
            m_inputFailures.fetch_add(1, std::memory_order_relaxed);
            ReportError(&win, std::string("SendFastInput failed: ") + e.what());
        }
    }, win.windowId, coalescableMove);
}

void WindowHostApp::SendFastTouchMove(
    AndroidWindow& win, const FastTouchMovePacket& packet, bool coalescableMove)
{
    QueueControl([this, &win, pkt = packet]() mutable {
        if (!win.remoteOpen.load(std::memory_order_acquire)
            || win.geometryTransition.load(std::memory_order_acquire))
        {
            return;
        }
        const uint32_t currentVer = win.geometryVersion.load(std::memory_order_acquire);
        if (pkt.header.geometryVersion != currentVer)
        {
            return;
        }
        try
        {
            if (m_options.IsDaemonAttached())
            {
                JsonObject req;
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"win_fast_touch_move"));
                req.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(pkt.header.windowId));
                req.SetNamedValue(
                    L"geometryVersion", JsonValue::CreateNumberValue(pkt.header.geometryVersion));
                req.SetNamedValue(L"source", JsonValue::CreateNumberValue(pkt.header.source));
                req.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(pkt.header.metaState));
                Windows::Data::Json::JsonArray arr;
                for (uint8_t i = 0; i < pkt.header.pointerCount && i < kMaxTouchPointers; ++i)
                {
                    JsonObject p;
                    p.SetNamedValue(L"id", JsonValue::CreateNumberValue(pkt.pointers[i].pointerId));
                    p.SetNamedValue(
                        L"toolType", JsonValue::CreateNumberValue(pkt.pointers[i].toolType));
                    p.SetNamedValue(L"x", JsonValue::CreateNumberValue(pkt.pointers[i].x));
                    p.SetNamedValue(L"y", JsonValue::CreateNumberValue(pkt.pointers[i].y));
                    p.SetNamedValue(
                        L"pressure", JsonValue::CreateNumberValue(pkt.pointers[i].pressure));
                    p.SetNamedValue(
                        L"touchMajor", JsonValue::CreateNumberValue(pkt.pointers[i].touchMajor));
                    p.SetNamedValue(
                        L"touchMinor", JsonValue::CreateNumberValue(pkt.pointers[i].touchMinor));
                    p.SetNamedValue(L"tilt", JsonValue::CreateNumberValue(pkt.pointers[i].tilt));
                    arr.Append(p);
                }
                req.SetNamedValue(L"pointers", arr);
                m_daemonClient->Call(req, std::chrono::seconds(5));
            }
            else if (m_control)
            {
                m_control->SendFastTouchMove(pkt);
            }
            m_fastInputsSent.fetch_add(1, std::memory_order_relaxed);
        }
        catch (const std::exception& e)
        {
            m_inputFailures.fetch_add(1, std::memory_order_relaxed);
            ReportError(&win, std::string("SendFastTouchMove failed: ") + e.what());
        }
    }, win.windowId, coalescableMove);
}

void WindowHostApp::RunOnUi(std::function<void()> action)
{
    if (!m_uiDispatcher)
    {
        throw std::runtime_error("WinUI dispatcher unavailable");
    }
    if (m_uiDispatcher.HasThreadAccess())
    {
        action();
        return;
    }
    auto completion = std::make_shared<std::promise<void>>();
    auto future = completion->get_future();
    if (!m_uiDispatcher.TryEnqueue([a = std::move(action), p = std::move(completion)]() {
            try
            {
                a();
                p->set_value();
            }
            catch (...)
            {
                p->set_exception(std::current_exception());
            }
        }))
    {
        throw std::runtime_error("cannot enqueue WinUI action");
    }
    future.get();
}

void WindowHostApp::ReportError(AndroidWindow* win, const std::string& message)
{
    if (win)
    {
        std::cerr << "window " << win->windowId << " error: " << message << '\n';
        win->UpdateStatusText(message);
    }
    else
    {
        std::cerr << "session error: " << message << '\n';
    }
}

bool WindowHostApp::AllWindowsClosed() const
{
    std::lock_guard lk(m_windowsMutex);
    return std::all_of(m_windows.begin(), m_windows.end(), [](const auto& w) {
        return w->closed.load(std::memory_order_acquire);
    });
}

void WindowHostApp::Finalize(int exitCode)
{
    if (m_closing.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }
    if (m_exitCodeOut)
    {
        m_exitCodeOut->store(exitCode, std::memory_order_release);
    }
    if (m_options.IsDaemonAttached())
    {
        // Start hard exit watchdog at the very beginning of Finalize so daemon-attached
        // window-host is guaranteed to exit within 1.5s even if pipe or XAML teardown stalls.
        std::thread([this, exitCode] {
            std::this_thread::sleep_for(std::chrono::milliseconds(1500));
            const int finalCode = m_exitCodeOut ? m_exitCodeOut->load(std::memory_order_acquire) : exitCode;
            std::cout << "exit_code=" << finalCode << '\n';
            std::cout.flush();
            ::ExitProcess(static_cast<UINT>(finalCode));
        }).detach();
    }
    m_asyncControlCondition.notify_all();
    std::thread([this, exitCode]() mutable {
        if (m_uiRpcServer)
        {
            m_uiRpcServer->Stop();
        }
        std::vector<std::shared_ptr<AndroidWindow>> snapshot;
        {
            std::lock_guard lk(m_windowsMutex);
            snapshot = m_windows;
        }
        for (const auto& w : snapshot)
        {
            try
            {
                CloseRemoteWindow(*w, false);
            }
            catch (const std::exception& error)
            {
                std::cerr << "close error: " << error.what() << '\n';
                exitCode = 1;
            }
        }
        if (m_exitCodeOut)
        {
            m_exitCodeOut->store(exitCode, std::memory_order_release);
        }
        if (m_hub)
        {
            m_hub->Stop();
        }
        bool printedExit = false;
        if (m_uiDispatcher)
        {
            auto done = std::make_shared<std::promise<void>>();
            auto fut = done->get_future();
            if (m_uiDispatcher.TryEnqueue([this, exitCode, snapshot = std::move(snapshot), done]() {
                    try
                    {
                        for (const auto& w : snapshot)
                        {
                            w->CloseFromUi();
                        }
                        if (m_launcherWindow)
                        {
                            m_launcherWindow.Close();
                            m_launcherWindow = nullptr;
                        }
                        if (m_settingsWindow)
                        {
                            m_settingsWindow->Close();
                            m_settingsWindow.reset();
                        }
                        std::cout << "exit_code=" << exitCode << '\n';
                        std::cout.flush();
                        Application::Current().Exit();
                    }
                    catch (...)
                    {
                    }
                    done->set_value();
                }))
            {
                printedExit = (fut.wait_for(std::chrono::milliseconds(900)) == std::future_status::ready);
            }
        }
        if (!printedExit)
        {
            std::cout << "exit_code=" << exitCode << '\n';
            std::cout.flush();
        }
        if (m_options.IsDaemonAttached())
        {
            ::ExitProcess(static_cast<UINT>(exitCode));
        }
    }).detach();
}

int RunWindowHostApp(const CliOptions& options)
{
    std::atomic<int> exitCode{0};
    Application::Start([options, &exitCode](auto&&) { make<WindowHostApp>(options, &exitCode); });
    return exitCode.load(std::memory_order_acquire);
}
