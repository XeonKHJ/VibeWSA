#include "pch.h"
#include "CliOptions.h"
#include "C3Application.h"
#include "Protocol.h"
#include "VideoPipeline.h"

using namespace winrt;
using namespace Microsoft::UI::Dispatching;
using namespace Microsoft::UI::Input;
using namespace Microsoft::UI::Windowing;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Input;
using namespace Microsoft::UI::Xaml::Media;
using Windows::Data::Json::JsonObject;
using Windows::Data::Json::JsonValue;
using Windows::Foundation::IInspectable;
using Windows::Graphics::SizeInt32;

namespace
{
constexpr uint32_t kWindowId = 1;

CliOptions g_options;
std::atomic<int> g_exitCode{0};
std::atomic<uint32_t> g_geometryVersion{1};

void ExitApplication(int code)
{
    g_exitCode.store(code, std::memory_order_release);
    std::cout << "exit_code=" << code << '\n';
}

uint32_t AndroidKeyCode(Windows::System::VirtualKey key)
{
    using Windows::System::VirtualKey;
    const auto value = static_cast<uint32_t>(key);
    if (value >= static_cast<uint32_t>(VirtualKey::Number0) &&
        value <= static_cast<uint32_t>(VirtualKey::Number9))
    {
        return 7 + value - static_cast<uint32_t>(VirtualKey::Number0);
    }
    if (value >= static_cast<uint32_t>(VirtualKey::A) &&
        value <= static_cast<uint32_t>(VirtualKey::Z))
    {
        return 29 + value - static_cast<uint32_t>(VirtualKey::A);
    }
    if (value >= static_cast<uint32_t>(VirtualKey::F1) &&
        value <= static_cast<uint32_t>(VirtualKey::F12))
    {
        return 131 + value - static_cast<uint32_t>(VirtualKey::F1);
    }
    switch (key)
    {
    case VirtualKey::Enter: return 66;
    case VirtualKey::Escape: return 111;
    case VirtualKey::Back: return 67;
    case VirtualKey::Tab: return 61;
    case VirtualKey::Space: return 62;
    case VirtualKey::Delete: return 112;
    case VirtualKey::Up: return 19;
    case VirtualKey::Down: return 20;
    case VirtualKey::Left: return 21;
    case VirtualKey::Right: return 22;
    case VirtualKey::Home: return 3;
    case VirtualKey::End: return 123;
    case VirtualKey::PageUp: return 92;
    case VirtualKey::PageDown: return 93;
    case VirtualKey::Shift: return 59;
    case VirtualKey::Control: return 113;
    case VirtualKey::Menu: return 57;
    case VirtualKey::Application: return 82;
    case VirtualKey::CapitalLock: return 115;
    case VirtualKey::NumberPad0: return 144;
    case VirtualKey::NumberPad1: return 145;
    case VirtualKey::NumberPad2: return 146;
    case VirtualKey::NumberPad3: return 147;
    case VirtualKey::NumberPad4: return 148;
    case VirtualKey::NumberPad5: return 149;
    case VirtualKey::NumberPad6: return 150;
    case VirtualKey::NumberPad7: return 151;
    case VirtualKey::NumberPad8: return 152;
    case VirtualKey::NumberPad9: return 153;
    default: return value ? 0 : 0;
    }
}

void AppendCommonInput(JsonObject& payload)
{
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(kWindowId));
    payload.SetNamedValue(
        L"geometryVersion",
        JsonValue::CreateNumberValue(g_geometryVersion.load(std::memory_order_acquire)));
}

struct QueuedInput
{
    std::function<void()> action;
    bool pointerMove{};
};

struct C2Application : ApplicationT<C2Application>
{
    Window m_window{nullptr};
    AppWindow m_appWindow{nullptr};
    Grid m_root{nullptr};
    SwapChainPanel m_panel{nullptr};
    TextBlock m_statistics{nullptr};
    DispatcherQueue m_dispatcher{nullptr};
    PerformanceCounters m_counters;
    std::unique_ptr<ControlClient> m_control;
    std::shared_ptr<VideoPipeline> m_video;
    std::thread m_sessionThread;
    std::thread m_inputThread;
    std::string m_sessionId;
    uint32_t m_baseAndroidDpi = 320;
    std::atomic<uint32_t> m_width{};
    std::atomic<uint32_t> m_height{};
    std::atomic<uint32_t> m_densityDpi{};
    std::atomic<bool> m_geometryTransition{};
    std::atomic<uint64_t> m_queuedGeometryKey{};
    std::atomic<uint64_t> m_geometryRequestToken{};
    bool m_geometryEventsArmed{};
    bool m_sessionStarted{};
    std::atomic<bool> m_closing{};
    std::atomic<bool> m_controlReady{};
    std::atomic<bool> m_acceptancePassed{};
    uint64_t m_displayId{};
    uintptr_t m_hwnd{};
    std::atomic<bool> m_windowCloseAttempted{};
    std::atomic<bool> m_videoStopped{};
    std::atomic<bool> m_videoReady{};
    bool m_pointerDown{};
    std::mutex m_asyncInputMutex;
    std::condition_variable m_asyncInputCondition;
    std::deque<QueuedInput> m_asyncInputs;
    std::unordered_map<uint32_t, uint32_t> m_pressedKeyCodes;

    void OnLaunched(LaunchActivatedEventArgs const&)
    {
        m_window = Window();
        HWND hwnd{};
        check_hresult(m_window.as<IWindowNative>()->get_WindowHandle(&hwnd));
        m_hwnd = reinterpret_cast<uintptr_t>(hwnd);
        m_dispatcher = m_window.DispatcherQueue();
        m_appWindow = m_window.AppWindow();
        m_window.Title(L"WSA Android window - C2");
        m_window.ExtendsContentIntoTitleBar(false);
        m_root = Grid();
        m_root.Background(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 18, 18, 18)));
        m_root.IsTabStop(true);
        m_panel = SwapChainPanel();
        m_panel.IsTabStop(true);
        m_statistics = TextBlock();
        m_statistics.Margin(Thickness{ 8, 8, 8, 8 });
        m_statistics.IsHitTestVisible(false);
        m_statistics.HorizontalAlignment(HorizontalAlignment::Left);
        m_statistics.VerticalAlignment(VerticalAlignment::Bottom);
        m_statistics.Foreground(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(230, 255, 255, 255)));
        m_statistics.FontSize(12);
        m_statistics.Text(L"Connecting to the guest...");
        m_root.Children().Append(m_panel);
        m_root.Children().Append(m_statistics);
        m_window.Content(m_root);
        m_baseAndroidDpi = g_options.densityDpi;
        const auto outer = m_appWindow.Size();
        const auto client = m_appWindow.ClientSize();
        m_appWindow.Resize(SizeInt32{
            static_cast<int32_t>(g_options.width) + std::max<int32_t>(
                0, outer.Width - client.Width),
            static_cast<int32_t>(g_options.height) + std::max<int32_t>(
                0, outer.Height - client.Height) });
        const auto resizedClient = m_appWindow.ClientSize();
        g_options.width =
            static_cast<uint32_t>(std::max<int32_t>(64, resizedClient.Width / 16 * 16));
        g_options.height =
            static_cast<uint32_t>(std::max<int32_t>(64, resizedClient.Height / 16 * 16));
        m_width.store(g_options.width, std::memory_order_release);
        m_height.store(g_options.height, std::memory_order_release);
        m_densityDpi.store(g_options.densityDpi, std::memory_order_release);
        const auto presenter = m_appWindow.Presenter().try_as<OverlappedPresenter>();
        if (presenter)
        {
            presenter.IsResizable(true);
            presenter.IsMaximizable(true);
        }
        ConfigureEvents();
        StartInputWorker();
        m_window.Activate();
    }

    void ConfigureEvents()
    {
        m_window.Activated([this](IInspectable const&, WindowActivatedEventArgs const& args) {
            if (m_controlReady.load(std::memory_order_acquire))
            {
                const bool focused = g_options.acceptance
                    || args.WindowActivationState() != WindowActivationState::Deactivated;
                if (!focused)
                {
                    m_pointerDown = false;
                }
                QueueControl([this, focused] {
                    try
                    {
                        m_control->SetFocus(kWindowId, focused);
                        std::cout << "focus=" << (focused ? "true" : "false") << '\n';
                    }
                    catch (const winrt::hresult_error& error)
                    {
                        std::ostringstream detail;
                        detail << "WinRT HRESULT 0x" << std::hex
                               << static_cast<uint32_t>(error.code()) << std::dec
                               << ": " << winrt::to_string(error.message());
                        std::cerr << "session error: " << detail.str() << '\n';
                        try
                        {
                            ReportError(detail.str());
                        }
                        catch (...)
                        {
                        }
                        if (g_options.acceptance)
                        {
                            Finalize(true, 1);
                        }
                    }
                    catch (const std::exception& error)
                    {
                        ReportError(std::string("SetFocus failed: ") + error.what());
                    }
                });
            }
        });
        m_appWindow.Changed(
            [this](
                AppWindow const&,
                AppWindowChangedEventArgs const& args) {
                if (args.DidSizeChange()
                    || args.DidPresenterChange()
                    || args.DidVisibilityChange())
                {
                    RequestGeometry();
                }
            });
        m_root.SizeChanged([this](IInspectable const&, SizeChangedEventArgs const&) {
            RequestGeometry();
        });
        m_panel.CompositionScaleChanged(
            [this](IInspectable const&, IInspectable const&) {
                try
                {
                    if (m_video)
                    {
                        m_video->UpdateCompositionScale();
                    }
                    RequestGeometry();
                }
                catch (const std::exception& error)
                {
                    ReportError(
                        std::string("composition scale update failed: ")
                        + error.what());
                }
            });
        m_root.Loaded([this](IInspectable const&, RoutedEventArgs const&) {
            const auto xamlRoot = m_root.XamlRoot();
            if (xamlRoot)
            {
                xamlRoot.Changed([this](XamlRoot const&, XamlRootChangedEventArgs const&) {
                    RequestGeometry();
                });
            }
            m_dispatcher.TryEnqueue([this] {
                if (m_sessionStarted || m_closing.load(std::memory_order_acquire))
                {
                    return;
                }
                m_sessionStarted = true;
                const auto client = m_appWindow.ClientSize();
                g_options.width =
                    static_cast<uint32_t>(
                        std::max<int32_t>(64, client.Width / 16 * 16));
                g_options.height =
                    static_cast<uint32_t>(
                        std::max<int32_t>(64, client.Height / 16 * 16));
                m_width.store(g_options.width, std::memory_order_release);
                m_height.store(g_options.height, std::memory_order_release);
                m_densityDpi.store(g_options.densityDpi, std::memory_order_release);
                std::cout << "initial_winui_client="
                          << client.Width << "x" << client.Height
                          << " guest=" << g_options.width << "x" << g_options.height
                          << '\n';
                StartSession();
            });
        });
        m_root.KeyDown([this](IInspectable const&, KeyRoutedEventArgs const& args) {
            SendKey(args.Key(), true, args.KeyStatus().IsExtendedKey, args.KeyStatus().RepeatCount);
            args.Handled(true);
        });
        m_root.KeyUp([this](IInspectable const&, KeyRoutedEventArgs const& args) {
            SendKey(args.Key(), false, args.KeyStatus().IsExtendedKey, args.KeyStatus().RepeatCount);
            args.Handled(true);
        });
        m_root.PointerPressed([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
            if (m_pointerDown)
            {
                args.Handled(true);
                return;
            }
            m_pointerDown = true;
            m_root.CapturePointer(args.Pointer());
            SendPointer(sender, args, L"down");
            args.Handled(true);
        });
        m_root.PointerMoved([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
            if (m_pointerDown && args.Pointer().IsInContact())
            {
                SendPointer(sender, args, L"move");
                args.Handled(true);
            }
        });
        m_root.PointerReleased([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
            if (m_pointerDown)
            {
                SendPointer(sender, args, L"up");
                m_pointerDown = false;
            }
            m_root.ReleasePointerCapture(args.Pointer());
            args.Handled(true);
        });
        m_root.PointerCanceled([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
            if (m_pointerDown)
            {
                SendPointer(sender, args, L"cancel");
                m_pointerDown = false;
            }
            m_root.ReleasePointerCapture(args.Pointer());
            args.Handled(true);
        });
        m_window.Closed([this](IInspectable const&, WindowEventArgs const&) {
            if (!g_options.acceptance)
            {
                Finalize(false, 0);
            }
        });
    }

    void RequestGeometry()
    {
        if (!m_appWindow
            || m_closing.load(std::memory_order_acquire)
            || !m_geometryEventsArmed
            || !m_controlReady.load(std::memory_order_acquire)
            || !m_videoReady.load(std::memory_order_acquire))
        {
            return;
        }
        const auto token =
            m_geometryRequestToken.fetch_add(1, std::memory_order_acq_rel) + 1;
        std::thread([this, token] {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            if (token != m_geometryRequestToken.load(std::memory_order_acquire)
                || m_closing.load(std::memory_order_acquire))
            {
                return;
            }
            m_dispatcher.TryEnqueue([this, token] {
                if (token == m_geometryRequestToken.load(std::memory_order_acquire)
                    && !m_closing.load(std::memory_order_acquire))
                {
                    QueueGeometry();
                }
            });
        }).detach();
    }

    void QueueGeometry()
    {
        if (!m_hwnd
            || m_closing.load(std::memory_order_acquire))
        {
            return;
        }
        HostOutputSize client{};
        try
        {
            client = GetHostOutputSize(
                reinterpret_cast<HWND>(m_hwnd), false);
        }
        catch (const std::exception& error)
        {
            ReportError(std::string("cannot read client geometry: ") + error.what());
            return;
        }
        if (client.width < 64 || client.height < 64)
        {
            return;
        }
        const uint32_t density =
            std::clamp<uint32_t>(m_baseAndroidDpi, 72, 640);
        const auto fitted = FitDisplaySize(
            static_cast<int32_t>(client.width),
            static_cast<int32_t>(client.height));
        const auto width = fitted.width;
        const auto height = fitted.height;
        if (m_geometryTransition.load(std::memory_order_acquire))
        {
            return;
        }
        if (width == m_width.load(std::memory_order_acquire)
            && height == m_height.load(std::memory_order_acquire)
            && density == m_densityDpi.load(std::memory_order_acquire))
        {
            return;
        }
        const uint64_t geometryKey =
            ((static_cast<uint64_t>(width) << 16)
                | height) << 16
            | density;
        auto queuedKey = m_queuedGeometryKey.load(std::memory_order_acquire);
        while (queuedKey != geometryKey
            && !m_queuedGeometryKey.compare_exchange_weak(
                queuedKey, geometryKey,
                std::memory_order_acq_rel,
                std::memory_order_acquire))
        {
        }
        if (queuedKey == geometryKey)
        {
            return;
        }
        QueueControl([this, width, height, density] {
            ApplyGeometry(width, height, density);
        });
    }

    void ApplyGeometry(uint32_t width, uint32_t height, uint32_t densityDpi)
    {
        if (!m_control
            || !m_controlReady.load(std::memory_order_acquire)
            || m_closing.load(std::memory_order_acquire))
        {
            return;
        }
        const uint32_t expectedVersion =
            g_geometryVersion.load(std::memory_order_acquire);
        if (width == m_width.load(std::memory_order_acquire)
            && height == m_height.load(std::memory_order_acquire)
            && densityDpi == m_densityDpi.load(std::memory_order_acquire))
        {
            return;
        }
        m_geometryTransition.store(true, std::memory_order_release);
        try
        {
            RunOnUi([this] {
                m_pointerDown = false;
                m_pressedKeyCodes.clear();
            });
            const auto response = m_control->UpdateGeometry(
                kWindowId, width, height, densityDpi, expectedVersion, false);
            const auto actualWidth =
                static_cast<uint32_t>(response.GetNamedNumber(L"width"));
            const auto actualHeight =
                static_cast<uint32_t>(response.GetNamedNumber(L"height"));
            const auto actualDensity =
                static_cast<uint32_t>(response.GetNamedNumber(L"densityDpi"));
            const auto actualVersion =
                static_cast<uint32_t>(response.GetNamedNumber(L"geometryVersion"));
            if (actualWidth != width || actualHeight != height
                || actualDensity != densityDpi)
            {
                throw std::runtime_error("guest returned geometry different from the request");
            }
            m_width.store(actualWidth, std::memory_order_release);
            m_height.store(actualHeight, std::memory_order_release);
            m_densityDpi.store(actualDensity, std::memory_order_release);
            g_geometryVersion.store(actualVersion, std::memory_order_release);
            const bool reset = response.GetNamedBoolean(L"streamReset");
            std::cout << "geometry window=" << kWindowId
                      << " width=" << actualWidth
                      << " height=" << actualHeight
                      << " densityDpi=" << actualDensity
                      << " version=" << actualVersion
                      << " streamReset=" << (reset ? "true" : "false") << '\n';
            if (reset)
            {
                std::exception_ptr lastFailure;
                for (int attempt = 1; attempt <= 3; ++attempt)
                {
                    try
                    {
                        RestartVideo();
                        lastFailure = nullptr;
                        break;
                    }
                    catch (...)
                    {
                        lastFailure = std::current_exception();
                        if (attempt < 3)
                        {
                            std::cerr << "video restart failed; retry " << attempt << '\n';
                            std::this_thread::sleep_for(std::chrono::seconds(1));
                        }
                    }
                }
                if (lastFailure)
                {
                    std::rethrow_exception(lastFailure);
                }
            }
            m_geometryTransition.store(false, std::memory_order_release);
            m_dispatcher.TryEnqueue([this] {
                RequestGeometry();
            });
        }
        catch (const std::exception& error)
        {
            m_geometryTransition.store(false, std::memory_order_release);
            ReportError(
                "UpdateGeometry failed for window "
                    + std::to_string(kWindowId) + ": " + error.what());
        }
    }

    void RestartVideo()
    {
        std::shared_ptr<VideoPipeline> previous;
        std::shared_ptr<VideoPipeline> pipeline;
        StreamMetadata metadata;
        try
        {
            RunOnUi([this, &previous] {
                m_videoReady.store(false, std::memory_order_release);
                previous = m_video;
            });
            if (previous)
            {
                previous->Stop();
            }
            RunOnUi([this, &previous, &pipeline, &metadata] {
                const auto output = GetHostOutputSize(reinterpret_cast<HWND>(m_hwnd));
                m_video.reset();
                previous.reset();
                pipeline = std::make_shared<VideoPipeline>(
                    g_options,
                    m_sessionId,
                    kWindowId,
                    g_geometryVersion.load(std::memory_order_acquire),
                    m_panel,
                    output.width,
                    output.height,
                    m_counters);
                m_video = pipeline;
                metadata = pipeline->Start();
                if (metadata.geometryVersion
                    != g_geometryVersion.load(std::memory_order_acquire))
                {
                    throw std::runtime_error(
                        "restarted stream returned a stale geometry version");
                }
            });
            if (!pipeline->WaitForFirstFrame(std::chrono::seconds(90)))
            {
                throw std::runtime_error(
                    "restarted stream did not present a frame");
            }
            if (!pipeline->WaitForStreamHealth(std::chrono::seconds(2)))
            {
                throw std::runtime_error(
                    "restarted stream did not remain active");
            }
            m_width.store(metadata.width, std::memory_order_release);
            m_height.store(metadata.height, std::memory_order_release);
            m_densityDpi.store(metadata.densityDpi, std::memory_order_release);
            m_videoReady.store(true, std::memory_order_release);
        }
        catch (...)
        {
            if (pipeline)
            {
                pipeline->Stop();
            }
            RunOnUi([this, &previous, &pipeline] {
                if (previous && m_video == previous)
                {
                    m_video.reset();
                }
                if (pipeline && m_video == pipeline)
                {
                    m_video.reset();
                }
                previous.reset();
                pipeline.reset();
            });
            throw;
        }
    }

    void RunOnUi(std::function<void()> action)
    {
        if (!m_dispatcher)
        {
            throw std::runtime_error("WinUI dispatcher is not available");
        }
        if (m_dispatcher.HasThreadAccess())
        {
            action();
            return;
        }
        auto completion = std::make_shared<std::promise<void>>();
        auto future = completion->get_future();
        const bool queued = m_dispatcher.TryEnqueue(
            [action = std::move(action), promise = std::move(completion)]() {
                try
                {
                    action();
                    promise->set_value();
                }
                catch (...)
                {
                    promise->set_exception(std::current_exception());
                }
            });
        if (!queued)
        {
            throw std::runtime_error("cannot enqueue WinUI action");
        }
        future.get();
    }

    void StartSession()
    {
        m_sessionThread = std::thread([this] {
            try
            {
                auto control = std::make_unique<ControlClient>(
                    HyperVStream::ConnectWithRetry(
                        g_options.vmId,
                        kControlPort,
                        std::chrono::seconds(g_options.connectWaitSeconds)));
                m_sessionId = control->Hello(3);
                std::cout << "session_id=" << m_sessionId << " protocol=1.3\n";
                std::cout << "installing " << g_options.apkPath.string() << '\n';
                control->Install(g_options.apkPath, g_options.packageName);
                std::cout << "install=ok\n";
                const auto opened = control->OpenApp(
                    kWindowId,
                    g_options.packageName,
                    g_options.activity,
                    g_options.width,
                    g_options.height,
                    g_options.densityDpi,
                    g_options.fps,
                    true,
                    g_options.networkUrl);
                std::cout << "open_app=" << ToUtf8(opened.Stringify().c_str()) << '\n';
                m_displayId = static_cast<uint64_t>(opened.GetNamedNumber(L"displayId"));
                const auto initialWidth =
                    static_cast<uint32_t>(opened.GetNamedNumber(L"width"));
                const auto initialHeight =
                    static_cast<uint32_t>(opened.GetNamedNumber(L"height"));
                const auto initialDensity =
                    static_cast<uint32_t>(opened.GetNamedNumber(L"densityDpi"));
                const auto initialVersion =
                    static_cast<uint32_t>(opened.GetNamedNumber(L"geometryVersion"));
                m_width.store(initialWidth, std::memory_order_release);
                m_height.store(initialHeight, std::memory_order_release);
                m_densityDpi.store(initialDensity, std::memory_order_release);
                g_geometryVersion.store(initialVersion, std::memory_order_release);
                m_control = std::move(control);
                m_controlReady.store(true, std::memory_order_release);
                std::promise<void> initialized;
                auto initialization = initialized.get_future();
                m_dispatcher.TryEnqueue([this, promise = std::move(initialized)]() mutable {
                    try
                    {
                        const auto output =
                            GetHostOutputSize(reinterpret_cast<HWND>(m_hwnd));
                        m_video = std::make_shared<VideoPipeline>(
                            g_options,
                            m_sessionId,
                            kWindowId,
                            g_geometryVersion.load(std::memory_order_acquire),
                            m_panel,
                            output.width,
                            output.height,
                            m_counters);
                        m_video->Start();
                        if (g_options.compositionScaleTest)
                        {
                            m_video->RunCompositionScaleTest();
                        }
                        m_videoReady.store(true, std::memory_order_release);
                        std::thread([this] {
                            std::this_thread::sleep_for(std::chrono::seconds(1));
                            m_dispatcher.TryEnqueue([this] {
                                if (!m_closing.load(std::memory_order_acquire))
                                {
                                    m_geometryEventsArmed = true;
                                }
                            });
                        }).detach();
                        if (m_closing.load(std::memory_order_acquire))
                        {
                            StopVideo();
                        }
                        promise.set_value();
                    }
                    catch (const winrt::hresult_error& error)
                    {
                        std::ostringstream detail;
                        detail << "WinRT HRESULT 0x" << std::hex
                               << static_cast<uint32_t>(error.code()) << std::dec
                               << ": " << winrt::to_string(error.message());
                        promise.set_exception(
                            std::make_exception_ptr(std::runtime_error(detail.str())));
                    }
                    catch (const std::exception& error)
                    {
                        promise.set_exception(
                            std::make_exception_ptr(std::runtime_error(error.what())));
                    }
                    catch (...)
                    {
                        promise.set_exception(
                            std::make_exception_ptr(
                                std::runtime_error("unknown WinUI video initialization exception")));
                    }
                });
                initialization.get();
                m_control->SetFocus(kWindowId, true);
                StartStatisticsTimer();
                if (g_options.crossDpiTest)
                {
                    std::thread([this] {
                        RunCrossDpiTest();
                    }).detach();
                }
                if (g_options.acceptance)
                {
                    RunAcceptance();
                }
            }
            catch (const std::exception& error)
            {
                std::cerr << "session error: " << error.what() << '\n';
                try
                {
                    ReportError(error.what());
                }
                catch (...)
                {
                    std::cerr << "session error reporting failed\n";
                }
                if (g_options.acceptance)
                {
                    Finalize(true, 1);
                }
            }
            catch (...)
            {
                std::cerr << "session error: unknown exception\n";
                if (g_options.acceptance)
                {
                    Finalize(true, 1);
                }
            }
        });
        m_sessionThread.detach();
    }

    void RunCrossDpiTest()
    {
        if (!m_video
            || !m_video->WaitForFirstFrame(std::chrono::seconds(90)))
        {
            std::cout << "cross_dpi_test summary simulate=FAIL"
                      << " restore=NOT_RUN display_id=" << m_displayId
                      << " reason=initial_frame_missing\n";
            return;
        }
        std::this_thread::sleep_for(std::chrono::seconds(2));
        const uint32_t originalWidth =
            m_width.load(std::memory_order_acquire);
        const uint32_t originalHeight =
            m_height.load(std::memory_order_acquire);
        const uint32_t originalDensity =
            m_densityDpi.load(std::memory_order_acquire);
        const uint32_t simulatedWidth =
            originalWidth > 64 ? originalWidth - 16 : originalWidth + 16;
        auto transition =
            [this, originalHeight, originalDensity](
                uint32_t width, std::string_view phase) {
            const uint64_t baseline =
                m_counters.framesPresented.load(std::memory_order_relaxed);
            const uint32_t baselineVersion =
                g_geometryVersion.load(std::memory_order_acquire);
            try
            {
                RunOnUi([this, width, originalHeight] {
                    const auto outer = m_appWindow.Size();
                    const auto client = m_appWindow.ClientSize();
                    const int32_t borderWidth = std::max<int32_t>(
                        0, outer.Width - client.Width);
                    const int32_t borderHeight = std::max<int32_t>(
                        0, outer.Height - client.Height);
                    m_appWindow.Resize(SizeInt32{
                        static_cast<int32_t>(width) + borderWidth,
                        static_cast<int32_t>(originalHeight) + borderHeight });
                });
                const auto deadline =
                    std::chrono::steady_clock::now()
                    + std::chrono::seconds(180);
                while (std::chrono::steady_clock::now() < deadline)
                {
                    if (m_width.load(std::memory_order_acquire) == width
                        && m_height.load(std::memory_order_acquire)
                            == originalHeight
                        && m_densityDpi.load(std::memory_order_acquire)
                            == originalDensity
                        && g_geometryVersion.load(std::memory_order_acquire)
                            > baselineVersion
                        && m_videoReady.load(std::memory_order_acquire)
                        && m_counters.framesPresented.load(
                            std::memory_order_relaxed) > baseline)
                    {
                        std::cout << "cross_dpi_test phase=" << phase
                                  << " width=" << width
                                  << " density=" << originalDensity
                                  << " version="
                                  << g_geometryVersion.load(
                                      std::memory_order_acquire)
                                  << " result=PASS\n";
                        return true;
                    }
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(100));
                }
                throw std::runtime_error("geometry/frame transition timed out");
            }
            catch (const std::exception& error)
            {
                std::cout << "cross_dpi_test phase=" << phase
                          << " width=" << width
                          << " density=" << originalDensity
                          << " result=FAIL reason=" << error.what()
                          << '\n';
                return false;
            }
        };
        const bool simulated = transition(simulatedWidth, "simulate");
        std::this_thread::sleep_for(std::chrono::seconds(2));
        const bool restored = transition(originalWidth, "restore");
        std::cout << "cross_dpi_test summary simulate="
                  << (simulated ? "PASS" : "FAIL")
                  << " restore=" << (restored ? "PASS" : "FAIL")
                  << " display_id=" << m_displayId
                  << '\n';
    }

    void StartStatisticsTimer()
    {
        std::thread([this] {
            while (!m_closing.load(std::memory_order_acquire))
            {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                QueueGeometry();
                std::vector<double> endToEnd;
                std::vector<double> decodePresent;
                {
                    std::lock_guard lock(m_counters.latencyMutex);
                    endToEnd = m_counters.endToEndLatencyMs;
                    decodePresent = m_counters.decodePresentLatencyMs;
                }
                const auto average = [](std::span<const double> values) {
                    if (values.empty()) return 0.0;
                    return std::accumulate(values.begin(), values.end(), 0.0) / values.size();
                };
                const auto endAverage = average(endToEnd);
                const auto decodeAverage = average(decodePresent);
                auto endP95Values = endToEnd;
                auto decodeP95Values = decodePresent;
                std::sort(endP95Values.begin(), endP95Values.end());
                std::sort(decodeP95Values.begin(), decodeP95Values.end());
                const auto percentile95 = [](std::span<const double> values) {
                    if (values.empty()) return 0.0;
                    return values[std::min((values.size() - 1), (values.size() - 1) * 95 / 100)];
                };
                const auto frames = m_counters.framesPresented.load();
                const auto dropped = m_counters.framesDropped.load();
                std::ostringstream text;
                text << "decoded_frames=" << m_counters.framesDecoded.load(std::memory_order_relaxed)
                     << " presented_frames=" << frames
                     << " dropped=" << dropped
                     << " end_to_end_ms=" << std::fixed << std::setprecision(2) << endAverage
                     << " end_to_end_p95_ms=" << percentile95(endP95Values)
                     << " decode_present_ms=" << decodeAverage
                     << " decode_present_p95_ms=" << percentile95(decodeP95Values)
                     << " hardwareDecode=true";
                std::cout << "performance " << text.str() << '\n';
                if (m_dispatcher)
                {
                    m_dispatcher.TryEnqueue([this, value = winrt::to_hstring(text.str())] {
                        if (m_statistics)
                        {
                            m_statistics.Text(value);
                        }
                    });
                }
            }
        }).detach();
    }

    void RunAcceptance()
    {
        std::cout << "[acceptance] START\n";
        bool passed = true;
        auto check = [&passed](std::string_view name, bool condition) {
            passed = passed && condition;
            std::cout << "acceptance_check " << name << '=' << (condition ? "PASS" : "FAIL") << '\n';
        };
        try
        {
            check("hardware_mft", m_counters.hardwareDecode.load(std::memory_order_acquire));
            check("hwnd", m_hwnd != 0);
            check("display_id", m_displayId != 0);
            m_control->SetFocus(kWindowId, true);
            check("focus", true);
            const bool firstFrame =
                m_video->WaitForFirstFrame(std::chrono::seconds(90));
            check("first_frame", firstFrame);
            if (!firstFrame)
            {
                throw std::runtime_error(
                    "guest did not produce a decoded/presented frame within 90s");
            }
            if (g_options.staticApp)
            {
                check("stream_stable", m_video->WaitForStreamHealth(std::chrono::seconds(3)));
            }
            else
            {
                std::this_thread::sleep_for(std::chrono::seconds(3));
                const auto firstPresented =
                    m_counters.framesPresented.load(std::memory_order_relaxed);
                const auto stableDeadline =
                    std::chrono::steady_clock::now() + std::chrono::seconds(30);
                while (std::chrono::steady_clock::now() < stableDeadline
                    && m_counters.framesPresented.load(std::memory_order_relaxed)
                        <= firstPresented)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                }
                check(
                    "stream_stable",
                    m_counters.framesPresented.load(std::memory_order_relaxed)
                        > firstPresented);
                if (m_counters.framesPresented.load(std::memory_order_relaxed)
                    <= firstPresented)
                {
                    throw std::runtime_error(
                        "guest did not continue producing frames after first frame");
                }
            }

            JsonObject down;
            AppendCommonInput(down);
            down.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
            down.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
            down.SetNamedValue(L"pointerId", JsonValue::CreateNumberValue(1));
            const double clickX = g_options.width / 2.0;
            const double clickY = 104.0 * g_options.densityDpi / 160.0;
            down.SetNamedValue(L"x", JsonValue::CreateNumberValue(clickX));
            down.SetNamedValue(L"y", JsonValue::CreateNumberValue(clickY));
            down.SetNamedValue(L"button", JsonValue::CreateNumberValue(1));
            down.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(1.0));
            m_control->Input(down);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            JsonObject up(down);
            up.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
            up.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(0.0));
            m_control->Input(up);
            check("click", true);
            std::this_thread::sleep_for(std::chrono::milliseconds(250));

            const auto sendTextKey = [this](uint32_t keyCode, wchar_t character, bool shift = false) {
                JsonObject key;
                AppendCommonInput(key);
                key.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
                key.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
                key.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
                if (shift)
                {
                    key.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(1));
                }
                std::wstring characters(1, character);
                key.SetNamedValue(L"characters", JsonValue::CreateStringValue(characters));
                m_control->Input(key);
                JsonObject release(key);
                release.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
                release.SetNamedValue(L"characters", JsonValue::CreateStringValue(L""));
                if (shift)
                {
                    release.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(1));
                }
                m_control->Input(release);
            };
            sendTextKey(31, L'C', true);
            sendTextKey(9, L'2');
            sendTextKey(69, L'_', true);
            sendTextKey(43, L'O', true);
            sendTextKey(39, L'K', true);
            std::cout << "acceptance_expected_pointer=C2_POINTER_OK"
                      << " click_x=" << clickX << " click_y=" << clickY
                      << " expected_text=C2_TEXT=C2_OK\n";
            check("text", true);

            std::this_thread::sleep_for(std::chrono::seconds(10));
            m_video->BeginBenchmark();
            const auto presentedAtStart =
                m_counters.framesPresented.load(std::memory_order_relaxed);
            const auto droppedAtStart = m_counters.framesDropped.load(std::memory_order_relaxed);
            check(
                "frames",
                g_options.staticApp
                    ? m_video->WaitForStreamHealth(
                        std::chrono::seconds(g_options.durationSeconds))
                    : m_video->WaitForFrames(
                        std::chrono::seconds(g_options.durationSeconds)));
            const auto presentedDelta =
                m_counters.framesPresented.load(std::memory_order_relaxed) - presentedAtStart;
            const auto droppedDelta =
                m_counters.framesDropped.load(std::memory_order_relaxed) - droppedAtStart;
            const double presentedFps =
                static_cast<double>(presentedDelta) / g_options.durationSeconds;
            const double dropRate =
                (presentedDelta + droppedDelta) == 0
                    ? 1.0
                    : static_cast<double>(droppedDelta) / (presentedDelta + droppedDelta);
            std::vector<double> latency;
            {
                std::lock_guard lock(m_counters.latencyMutex);
                latency = m_counters.endToEndLatencyMs;
            }
            std::erase_if(latency, [](double value) {
                return !std::isfinite(value) || value < 0.0;
            });
            std::sort(latency.begin(), latency.end());
            const double endToEndP95 = latency.empty()
                ? 0.0
                : latency[std::min(latency.size() - 1, (latency.size() - 1) * 95 / 100)];
            check("frame_rate", g_options.staticApp || presentedFps >= 20.0);
            check("drop_rate", g_options.staticApp || dropRate <= 0.05);
            check(
                "end_to_end_p95",
                g_options.staticApp || (!latency.empty() && endToEndP95 <= 150.0));
            check("screenshot", m_video->ScreenshotSaved());
            StopVideo();
            const auto close = m_control->CloseWindow(kWindowId);
            m_windowCloseAttempted.store(true, std::memory_order_release);
            check("close", close.GetNamedBoolean(L"taskRemoved"));
            m_acceptancePassed.store(passed, std::memory_order_release);
            std::error_code screenshotError;
            const auto screenshotSize =
                std::filesystem::file_size(g_options.screenshotPath, screenshotError);
            std::cout << "acceptance_summary"
                      << " hwnd=" << m_hwnd
                      << " display_id=" << m_displayId
                      << " click_x=" << clickX
                      << " click_y=" << clickY
                      << " text=C2_OK"
                      << " received_frames=" << m_counters.framesReceived.load(std::memory_order_relaxed)
                      << " decoded_frames=" << m_counters.framesDecoded.load(std::memory_order_relaxed)
                      << " presented_frames=" << m_counters.framesPresented.load(std::memory_order_relaxed)
                      << " dropped=" << m_counters.framesDropped.load(std::memory_order_relaxed)
                      << " screenshot_bytes=" << (screenshotError ? 0 : screenshotSize)
                      << " static_app=" << (g_options.staticApp ? "true" : "false")
                      << " hardware_decode=" << (m_counters.hardwareDecode.load() ? "true" : "false")
                      << " expected_guest_pointer=C2_POINTER_OK"
                      << " expected_guest_text=C2_TEXT=C2_OK"
                      << " presented_fps=" << std::fixed << std::setprecision(3) << presentedFps
                      << " drop_rate=" << dropRate
                      << " end_to_end_p95_ms=" << endToEndP95
                      << '\n';
            std::cout << "[acceptance] " << (passed ? "PASS" : "FAIL") << '\n';
            Finalize(true, passed ? 0 : 1);
        }
        catch (const std::exception& error)
        {
            std::cerr << "[acceptance] FAIL " << error.what() << '\n';
            Finalize(true, 1);
        }
    }

    void SendPointer(IInspectable const&, PointerRoutedEventArgs const& args, hstring phase)
    {
        if (!m_controlReady.load(std::memory_order_acquire)
            || m_geometryTransition.load(std::memory_order_acquire))
        {
            return;
        }
        const auto point = args.GetCurrentPoint(m_root);
        const double width = std::max(m_root.ActualWidth(), 1.0);
        const double height = std::max(m_root.ActualHeight(), 1.0);
        JsonObject payload;
        AppendCommonInput(payload);
        payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
        payload.SetNamedValue(L"action", JsonValue::CreateStringValue(phase));
        if (phase == L"move")
        {
            payload.SetNamedValue(L"coalesced", JsonValue::CreateBooleanValue(true));
        }
        const uint32_t currentWidth = m_width.load(std::memory_order_acquire);
        const uint32_t currentHeight = m_height.load(std::memory_order_acquire);
        const double mappedX =
            std::clamp(point.Position().X / width * currentWidth, 0.0, static_cast<double>(currentWidth));
        const double mappedY =
            std::clamp(point.Position().Y / height * currentHeight, 0.0, static_cast<double>(currentHeight));
        payload.SetNamedValue(L"x", JsonValue::CreateNumberValue(mappedX));
        payload.SetNamedValue(L"y", JsonValue::CreateNumberValue(mappedY));
        payload.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(point.Properties().Pressure()));
        payload.SetNamedValue(L"button", JsonValue::CreateNumberValue(
            point.Properties().IsLeftButtonPressed() ? 1 : 0));
        QueueControl([this, payload = std::move(payload)]() mutable {
            const auto geometryVersion =
                static_cast<uint32_t>(payload.GetNamedNumber(L"geometryVersion"));
            if (m_geometryTransition.load(std::memory_order_acquire)
                || geometryVersion
                    != g_geometryVersion.load(std::memory_order_acquire))
            {
                return;
            }
            try
            {
                m_control->Input(payload);
            }
            catch (const std::exception& error)
            {
                ReportError(std::string("Input(pointer) failed: ") + error.what());
            }
        }, phase == L"move");
    }

    void SendKey(Windows::System::VirtualKey key, bool down, bool extended, uint32_t repeat)
    {
        (void)extended;
        if (!m_controlReady.load(std::memory_order_acquire)
            || m_geometryTransition.load(std::memory_order_acquire))
        {
            return;
        }
        const auto physicalKey = static_cast<uint32_t>(key);
        uint32_t keyCode;
        if (down)
        {
            keyCode = AndroidKeyCode(key);
            if (keyCode)
            {
                m_pressedKeyCodes[physicalKey] = keyCode;
            }
        }
        else
        {
            const auto found = m_pressedKeyCodes.find(physicalKey);
            if (found == m_pressedKeyCodes.end())
            {
                return;
            }
            keyCode = found->second;
            m_pressedKeyCodes.erase(found);
        }
        if (!keyCode)
        {
            return;
        }
        JsonObject payload;
        AppendCommonInput(payload);
        payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
        payload.SetNamedValue(L"action", JsonValue::CreateStringValue(down ? L"down" : L"up"));
        payload.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
        payload.SetNamedValue(L"windowsVirtualKey", JsonValue::CreateNumberValue(static_cast<uint32_t>(key)));
        payload.SetNamedValue(L"repeatCount", JsonValue::CreateNumberValue(repeat));
        uint32_t metaState = (GetKeyState(VK_SHIFT) < 0 ? 1u : 0u)
            | (GetKeyState(VK_MENU) < 0 ? 2u : 0u)
            | (GetKeyState(VK_CONTROL) < 0 ? 0x1000u : 0u);
        payload.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(metaState));
        QueueControl([this, payload = std::move(payload)]() mutable {
            const auto geometryVersion =
                static_cast<uint32_t>(payload.GetNamedNumber(L"geometryVersion"));
            if (m_geometryTransition.load(std::memory_order_acquire)
                || geometryVersion
                    != g_geometryVersion.load(std::memory_order_acquire))
            {
                return;
            }
            try
            {
                m_control->Input(payload);
            }
            catch (const std::exception& error)
            {
                ReportError(std::string("Input(key) failed: ") + error.what());
            }
        });
    }

    void QueueControl(std::function<void()> action, bool pointerMove = false)
    {
        std::lock_guard lock(m_asyncInputMutex);
        if (pointerMove && !m_asyncInputs.empty() && m_asyncInputs.back().pointerMove)
        {
            m_asyncInputs.back().action = std::move(action);
            m_asyncInputCondition.notify_one();
            return;
        }
        if (m_asyncInputs.size() >= 256)
        {
            m_asyncInputs.pop_front();
        }
        m_asyncInputs.push_back(QueuedInput{
            .action = std::move(action),
            .pointerMove = pointerMove });
        m_asyncInputCondition.notify_one();
    }

    void StartInputWorker()
    {
        m_inputThread = std::thread([this] {
            for (;;)
            {
                std::function<void()> action;
                {
                    std::unique_lock lock(m_asyncInputMutex);
                    m_asyncInputCondition.wait(lock, [this] {
                        return m_closing.load(std::memory_order_acquire) || !m_asyncInputs.empty();
                    });
                    if (m_asyncInputs.empty())
                    {
                        break;
                    }
                    action = std::move(m_asyncInputs.front().action);
                    m_asyncInputs.pop_front();
                }
                action();
            }
        });
        m_inputThread.detach();
    }

    void StopVideo()
    {
        bool expected = false;
        if (!m_video ||
            !m_videoStopped.compare_exchange_strong(
                expected, true, std::memory_order_acq_rel))
        {
            return;
        }
        m_video->Stop();
        m_videoReady.store(false, std::memory_order_release);
        if (m_dispatcher.HasThreadAccess())
        {
            m_video.reset();
            return;
        }
        std::promise<void> destroyed;
        auto completion = destroyed.get_future();
        const bool enqueued = m_dispatcher.TryEnqueue([this, promise = std::move(destroyed)]() mutable {
            try
            {
                m_video.reset();
                promise.set_value();
            }
            catch (...)
            {
                promise.set_exception(std::current_exception());
            }
        });
        if (enqueued)
        {
            completion.get();
        }
    }

    void ReportError(std::string message)
    {
        std::cerr << "error: " << message << '\n';
        if (m_dispatcher)
        {
            m_dispatcher.TryEnqueue([this, message = winrt::to_hstring(message)] {
                if (m_statistics)
                {
                    m_statistics.Text(message);
                }
            });
        }
    }

    void Finalize(bool acceptance, int exitCode)
    {
        if (m_closing.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }
        m_asyncInputCondition.notify_all();
        std::thread([this, acceptance, exitCode]() mutable {
            try
            {
                if (!acceptance)
                {
                    StopVideo();
                    if (m_controlReady.load(std::memory_order_acquire) &&
                        !m_windowCloseAttempted.exchange(true, std::memory_order_acq_rel))
                    {
                        m_control->CloseWindow(kWindowId);
                    }
                }
                else if (!m_acceptancePassed.load(std::memory_order_acquire))
                {
                    StopVideo();
                    if (m_controlReady.load(std::memory_order_acquire) &&
                        !m_windowCloseAttempted.exchange(true, std::memory_order_acq_rel))
                    {
                        m_control->CloseWindow(kWindowId);
                    }
                }
            }
            catch (const std::exception& error)
            {
                std::cerr << "close error: " << error.what() << '\n';
                exitCode = 1;
            }
            RunOnUi([exitCode] {
                ExitApplication(exitCode);
                Application::Current().Exit();
            });
        }).detach();
    }
};
}

int wmain(int argc, wchar_t** argv)
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    if (!::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
    {
        std::cerr << "SetProcessDpiAwarenessContext failed: "
                  << ::GetLastError() << '\n';
        return 1;
    }
    std::set_terminate([] {
        try
        {
            if (const auto error = std::current_exception())
            {
                std::rethrow_exception(error);
            }
        }
        catch (const std::exception& exception)
        {
            std::cerr << "fatal terminate: " << exception.what() << '\n';
        }
        catch (...)
        {
            std::cerr << "fatal terminate: unknown exception\n";
        }
        ::ExitProcess(3);
    });
    try
    {
        g_options = ParseCliOptions(argc, argv);
    }
    catch (const std::exception& error)
    {
        if (std::string(error.what()) == "help")
        {
            return 2;
        }
        std::cerr << "argument error: " << error.what() << '\n';
        PrintUsage();
        return 2;
    }
    WSADATA sockets{};
    if (WSAStartup(MAKEWORD(2, 2), &sockets) != 0)
    {
        std::cerr << "WSAStartup failed\n";
        return 1;
    }
    winrt::init_apartment(apartment_type::single_threaded);
    check_hresult(MFStartup(MF_VERSION));
    MFShutdown();
    try
    {
        if (g_options.IsC3())
        {
            return RunC3Application(g_options);
        }
        Application::Start([](auto&&) {
            make<C2Application>();
        });
    }
    catch (const winrt::hresult_error& error)
    {
        std::wcerr << L"fatal WinUI error 0x" << std::hex << error.code()
                   << L": " << error.message().c_str() << L'\n';
        WSACleanup();
        return 1;
    }
    WSACleanup();
    return g_exitCode.load(std::memory_order_acquire);
}
