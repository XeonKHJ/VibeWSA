#include "pch.h"
#include "WindowHostApp.h"
#include "../tests/AcceptanceSuite.h"

using namespace winrt;
using namespace Microsoft::UI::Dispatching;
using namespace Microsoft::UI::Windowing;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using Windows::Data::Json::JsonObject;
using Windows::Data::Json::JsonValue;
using Windows::Foundation::IInspectable;
using Windows::Graphics::PointInt32;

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

    m_hub = std::make_unique<ZeroCopyHub>(m_options.zeroCopyPipePath);
    m_hub->Start();
    m_displayCtrl = std::make_unique<DisplayControlClient>(m_options.displayCtrlPipePath);
    StartControlWorker();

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

void WindowHostApp::NotifyWindowLoaded()
{
    if (!m_closing.load(std::memory_order_acquire)
        && !m_sessionStarted.exchange(true, std::memory_order_acq_rel))
    {
        StartSession();
    }
}

void WindowHostApp::StartControlWorker()
{
    m_controlThread = std::thread([this] {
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
    if (win.remoteOpen.exchange(false, std::memory_order_acq_rel))
    {
        if (m_control)
        {
            const auto response = m_control->CloseWindow(win.windowId);
            taskRemoved = response.GetNamedBoolean(L"taskRemoved", false);
        }
    }
    const uint32_t sid = win.scanoutId.exchange(0, std::memory_order_acq_rel);
    if (sid >= 1)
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
            const uint32_t requiredMinor = m_options.f1Acceptance ? 5u : 4u;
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

            // Align hidden primary placeholder display (scanout 0) refresh rate with max window FPS
            // so Android SurfaceFlinger's scheduler cadence matches both 60 Hz and 120+ Hz windows cleanly.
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
            for (const auto& win : m_windows)
            {
                if (win->closed.load(std::memory_order_acquire))
                {
                    continue;
                }
                const auto [p50, p95] = win->counters.ComputeLatencyP50P95();
                std::ostringstream stream;
                if (m_windows.size() > 1)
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
    if (!win.remoteOpen.load(std::memory_order_acquire)
        || win.closed.load(std::memory_order_acquire)
        || !m_geometryTx)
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
        const auto tx = m_geometryTx->Resize(
            win.windowId, scanoutId, width, height, densityDpi, win.config.fps, expectedVersion);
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
        if (token != m_focusToken.load(std::memory_order_acquire) || !m_control)
        {
            return;
        }
        try
        {
            for (const auto& w : m_windows)
            {
                if (w->remoteOpen.load(std::memory_order_acquire) && w->windowId != targetId)
                {
                    m_control->SetFocus(w->windowId, false);
                }
            }
            if (targetId != 0)
            {
                m_control->SetFocus(targetId, true);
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
        QueueControl([this, &win] {
            try
            {
                if (m_control)
                {
                    m_control->CloseWindow(win.windowId);
                }
            }
            catch (...)
            {
            }
            const uint32_t sid = win.scanoutId.exchange(0, std::memory_order_acq_rel);
            if (sid >= 1)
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
                if (m_hub)
                {
                    m_hub->UnregisterWindow(sid);
                }
            }
            win.surface.reset();
        });
    }
    if (!m_acceptanceRunning.load(std::memory_order_acquire)
        && AllWindowsClosed()
        && !m_closing.load(std::memory_order_acquire))
    {
        Finalize(0);
    }
}

void WindowHostApp::SendInput(AndroidWindow& win, const JsonObject& payload, bool coalescableMove)
{
    QueueControl([this, &win, copy = payload]() mutable {
        if (!m_control || !win.remoteOpen.load(std::memory_order_acquire)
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
            m_control->Input(copy);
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
        if (!m_control || !win.remoteOpen.load(std::memory_order_acquire)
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
            m_control->SendFastInput(pkt);
            m_fastInputsSent.fetch_add(1, std::memory_order_relaxed);
        }
        catch (const std::exception& e)
        {
            m_inputFailures.fetch_add(1, std::memory_order_relaxed);
            ReportError(&win, std::string("SendFastInput failed: ") + e.what());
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
    m_asyncControlCondition.notify_all();
    std::thread([this, exitCode]() mutable {
        for (const auto& w : m_windows)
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
        if (m_hub)
        {
            m_hub->Stop();
        }
        RunOnUi([this, exitCode] {
            for (const auto& w : m_windows)
            {
                w->CloseFromUi();
            }
            if (m_exitCodeOut)
            {
                m_exitCodeOut->store(exitCode, std::memory_order_release);
            }
            std::cout << "exit_code=" << exitCode << '\n';
            Application::Current().Exit();
        });
    }).detach();
}

int RunWindowHostApp(const CliOptions& options)
{
    std::atomic<int> exitCode{0};
    Application::Start([options, &exitCode](auto&&) { make<WindowHostApp>(options, &exitCode); });
    return exitCode.load(std::memory_order_acquire);
}
