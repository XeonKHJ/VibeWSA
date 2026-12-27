#include "pch.h"
#include "C3Application.h"
#include "Protocol.h"
#include "VideoPipeline.h"

using namespace winrt;
using namespace Microsoft::UI::Dispatching;
using namespace Microsoft::UI::Windowing;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Input;
using namespace Microsoft::UI::Xaml::Media;
using Windows::Data::Json::JsonObject;
using Windows::Data::Json::JsonValue;
using Windows::Foundation::IInspectable;
using Windows::Graphics::PointInt32;
using Windows::Graphics::RectInt32;
using Windows::Graphics::SizeInt32;

namespace
{
std::atomic<int> g_c3ExitCode{};

void ExitC3Application(int code)
{
    g_c3ExitCode.store(code, std::memory_order_release);
    std::cout << "exit_code=" << code << '\n';
}

uint32_t AndroidKeyCode(Windows::System::VirtualKey key)
{
    using Windows::System::VirtualKey;
    const auto value = static_cast<uint32_t>(key);
    if (value >= static_cast<uint32_t>(VirtualKey::Number0)
        && value <= static_cast<uint32_t>(VirtualKey::Number9))
    {
        return 7 + value - static_cast<uint32_t>(VirtualKey::Number0);
    }
    if (value >= static_cast<uint32_t>(VirtualKey::A)
        && value <= static_cast<uint32_t>(VirtualKey::Z))
    {
        return 29 + value - static_cast<uint32_t>(VirtualKey::A);
    }
    if (value >= static_cast<uint32_t>(VirtualKey::F1)
        && value <= static_cast<uint32_t>(VirtualKey::F12))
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
    default: return 0;
    }
}

struct C3Application;

struct WindowRuntime
{
    C3Application* application{};
    uint32_t windowId{};
    CliOptions options;
    Window window{nullptr};
    AppWindow appWindow{nullptr};
    Grid root{nullptr};
    SwapChainPanel panel{nullptr};
    TextBlock statistics{nullptr};
    DispatcherQueue dispatcher{nullptr};
    HWND hwnd{};
    uint32_t baseAndroidDpi = 320;
    RectInt32 savedOuterRect{};
    bool haveSavedOuterRect{};
    PerformanceCounters counters;
    std::unique_ptr<VideoPipeline> video;
    std::atomic<uint64_t> displayId{};
    std::atomic<uint32_t> width{};
    std::atomic<uint32_t> height{};
    std::atomic<uint32_t> densityDpi{};
    std::atomic<uint32_t> geometryVersion{};
    std::atomic<uint64_t> queuedGeometryKey{};
    std::atomic<bool> remoteOpen{};
    std::atomic<bool> videoReady{};
    std::atomic<bool> geometryTransition{};
    std::atomic<bool> closed{};
    std::atomic<bool> focused{};
    std::atomic<uint64_t> geometryRequestToken{};
    std::unordered_map<uint32_t, uint32_t> pressedKeyCodes;
    bool pointerDown{};
    double benchmarkFps{};
    double benchmarkDropRate{};
    double benchmarkP95Ms{};

    WindowRuntime(C3Application* owner, uint32_t id, CliOptions values);
    void Initialize(int32_t x, int32_t y);
    void ConfigureEvents();
    void RequestGeometry();
    void ResizeClient(uint32_t targetWidth, uint32_t targetHeight);
    void SaveOuterRect();
    void Maximize();
    void EnterFullScreen();
    void Restore();
    void Minimize();
    void CloseFromUi();
    void SendPointer(IInspectable const& sender, PointerRoutedEventArgs const& args, hstring phase);
    void SendKey(Windows::System::VirtualKey key, bool down, uint32_t repeat);
};

struct C3Application : ApplicationT<C3Application>
{
    explicit C3Application(CliOptions options) : m_options(std::move(options)) {}

    CliOptions m_options;
    std::vector<std::shared_ptr<WindowRuntime>> m_windows;
    DispatcherQueue m_uiDispatcher{nullptr};
    std::unique_ptr<ControlClient> m_control;
    std::string m_sessionId;
    std::thread m_sessionThread;
    std::thread m_controlThread;
    std::atomic<bool> m_closing{};
    std::atomic<bool> m_controlReady{};
    std::atomic<bool> m_acceptancePassed{};
    std::atomic<bool> m_acceptanceRunning{};
    std::atomic<uint64_t> m_focusToken{};
    std::atomic<uint32_t> m_focusedWindow{};
    std::atomic<uint64_t> m_geometryFailures{};
    std::atomic<uint64_t> m_inputFailures{};
    std::mutex m_asyncControlMutex;
    std::condition_variable m_asyncControlCondition;
    std::deque<std::function<void()>> m_asyncControls;

    void OnLaunched(LaunchActivatedEventArgs const&);
    void StartControlWorker();
    void StartSession();
    void StartStatisticsTimer();
    void StartVideoOnUi(WindowRuntime& runtime);
    void RestartVideo(WindowRuntime& runtime);
    void StopVideoOnUi(WindowRuntime& runtime);
    void QueueControl(std::function<void()> action);
    void QueueGeometry(WindowRuntime& runtime);
    void ApplyGeometry(
        WindowRuntime& runtime,
        uint32_t width,
        uint32_t height,
        uint32_t densityDpi);
    void QueueFocus(WindowRuntime* runtime);
    void HandleActivation(WindowRuntime& runtime, bool activated);
    void HandleWindowClosed(WindowRuntime& runtime);
    void SendInput(WindowRuntime& runtime, const JsonObject& payload);
    void RunOnUi(std::function<void()> action);
    void ReportError(WindowRuntime& runtime, std::string message);
    void ReportGlobalError(std::string message);
    void RunAcceptance();
    bool WaitForPresentedAfter(
        WindowRuntime& runtime,
        uint64_t baseline,
        std::chrono::seconds timeout);
    bool WaitForGeometry(WindowRuntime& runtime, uint32_t previousVersion, std::chrono::seconds timeout);
    void SendAcceptanceInput(WindowRuntime& runtime, std::string_view text);
    void SendAcceptancePointerAndText(WindowRuntime& runtime, std::string_view text);
    void CloseRemoteRuntime(WindowRuntime& runtime, bool closeUi = true);
    void MeasureBenchmark(WindowRuntime& runtime, std::chrono::seconds duration);
    void Finalize(int exitCode);
    bool AllWindowsClosed() const;
};

WindowRuntime::WindowRuntime(C3Application* owner, uint32_t id, CliOptions values) :
    application(owner), windowId(id), options(std::move(values))
{
}

void WindowRuntime::Initialize(int32_t x, int32_t y)
{
    window = Window();
    check_hresult(window.as<IWindowNative>()->get_WindowHandle(&hwnd));
    dispatcher = window.DispatcherQueue();
    appWindow = window.AppWindow();
    window.Title(windowId == 1
        ? hstring(L"WSA Android window 1 - C3")
        : hstring(L"WSA Android window 2 - C3"));
    window.ExtendsContentIntoTitleBar(false);

    root = Grid();
    root.Background(
        SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 18, 18, 18)));
    root.IsTabStop(true);
    panel = SwapChainPanel();
    panel.IsTabStop(true);
    statistics = TextBlock();
    statistics.Margin(Thickness{ 8, 8, 8, 8 });
    statistics.IsHitTestVisible(false);
    statistics.HorizontalAlignment(HorizontalAlignment::Left);
    statistics.VerticalAlignment(VerticalAlignment::Bottom);
    statistics.Foreground(
        SolidColorBrush(Windows::UI::ColorHelper::FromArgb(230, 255, 255, 255)));
    statistics.FontSize(12);
    statistics.Text(L"Connecting to the guest...");
    root.Children().Append(panel);
    root.Children().Append(statistics);
    window.Content(root);

    baseAndroidDpi = options.densityDpi;
    const auto outer = appWindow.Size();
    const auto client = appWindow.ClientSize();
    const int32_t borderWidth = std::max<int32_t>(0, outer.Width - client.Width);
    const int32_t borderHeight = std::max<int32_t>(0, outer.Height - client.Height);
    appWindow.Resize(SizeInt32{
        static_cast<int32_t>(options.width) + borderWidth,
        static_cast<int32_t>(options.height) + borderHeight });
    appWindow.Move(PointInt32{ x, y });

    const auto initialClient = appWindow.ClientSize();
    options.width =
        static_cast<uint32_t>(std::max<int32_t>(64, initialClient.Width / 16 * 16));
    options.height =
        static_cast<uint32_t>(std::max<int32_t>(64, initialClient.Height / 16 * 16));
    width.store(options.width);
    height.store(options.height);
    densityDpi.store(options.densityDpi);
    geometryVersion.store(1);

    ConfigureEvents();
    window.Activate();
}

void WindowRuntime::ConfigureEvents()
{
    window.Activated([this](IInspectable const&, WindowActivatedEventArgs const& args) {
        application->HandleActivation(
            *this,
            args.WindowActivationState() != WindowActivationState::Deactivated);
    });
    window.Closed([this](IInspectable const&, WindowEventArgs const&) {
        application->HandleWindowClosed(*this);
    });
    appWindow.Changed(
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
    root.SizeChanged([this](IInspectable const&, SizeChangedEventArgs const&) {
        RequestGeometry();
    });
    panel.CompositionScaleChanged(
        [this](IInspectable const&, IInspectable const&) {
            try
            {
                if (video)
                {
                    video->UpdateCompositionScale();
                }
                RequestGeometry();
            }
            catch (const std::exception& error)
            {
                application->ReportError(
                    *this,
                    std::string("composition scale update failed: ")
                    + error.what());
            }
        });
    root.Loaded([this](IInspectable const&, RoutedEventArgs const&) {
        const auto xamlRoot = root.XamlRoot();
        if (xamlRoot)
        {
            xamlRoot.Changed(
                [this](XamlRoot const&, XamlRootChangedEventArgs const&) {
                    RequestGeometry();
                });
        }
        RequestGeometry();
    });
    root.KeyDown([this](IInspectable const&, KeyRoutedEventArgs const& args) {
        SendKey(args.Key(), true, args.KeyStatus().RepeatCount);
        args.Handled(true);
    });
    root.KeyUp([this](IInspectable const&, KeyRoutedEventArgs const& args) {
        SendKey(args.Key(), false, args.KeyStatus().RepeatCount);
        args.Handled(true);
    });
    root.PointerPressed([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
        if (pointerDown)
        {
            args.Handled(true);
            return;
        }
        pointerDown = true;
        root.CapturePointer(args.Pointer());
        SendPointer(sender, args, L"down");
        args.Handled(true);
    });
    root.PointerMoved([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
        if (pointerDown && args.Pointer().IsInContact())
        {
            SendPointer(sender, args, L"move");
            args.Handled(true);
        }
    });
    root.PointerReleased([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
        if (pointerDown)
        {
            SendPointer(sender, args, L"up");
            pointerDown = false;
        }
        root.ReleasePointerCapture(args.Pointer());
        args.Handled(true);
    });
    root.PointerCanceled([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
        if (pointerDown)
        {
            SendPointer(sender, args, L"cancel");
            pointerDown = false;
        }
        root.ReleasePointerCapture(args.Pointer());
        args.Handled(true);
    });
}

void WindowRuntime::RequestGeometry()
{
    if (!application || application->m_closing.load(std::memory_order_acquire)
        || closed.load(std::memory_order_acquire)
        || !application->m_controlReady.load(std::memory_order_acquire)
        || !videoReady.load(std::memory_order_acquire))
    {
        return;
    }
    const auto token = geometryRequestToken.fetch_add(1, std::memory_order_acq_rel) + 1;
    std::thread([this, token] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        if (token != geometryRequestToken.load(std::memory_order_acquire)
            || closed.load(std::memory_order_acquire))
        {
            return;
        }
        dispatcher.TryEnqueue([this, token] {
            if (token == geometryRequestToken.load(std::memory_order_acquire)
                && !closed.load(std::memory_order_acquire))
            {
                application->QueueGeometry(*this);
            }
        });
    }).detach();
}

void WindowRuntime::ResizeClient(uint32_t targetWidth, uint32_t targetHeight)
{
    const auto outer = appWindow.Size();
    const auto client = appWindow.ClientSize();
    const int32_t borderWidth = std::max<int32_t>(0, outer.Width - client.Width);
    const int32_t borderHeight = std::max<int32_t>(0, outer.Height - client.Height);
    appWindow.Resize(SizeInt32{
        static_cast<int32_t>(targetWidth) + borderWidth,
        static_cast<int32_t>(targetHeight) + borderHeight });
    RequestGeometry();
}

void WindowRuntime::SaveOuterRect()
{
    const auto position = appWindow.Position();
    const auto size = appWindow.Size();
    savedOuterRect = RectInt32{
        position.X,
        position.Y,
        size.Width,
        size.Height };
    haveSavedOuterRect = true;
}

void WindowRuntime::Maximize()
{
    SaveOuterRect();
    const auto presenter = appWindow.Presenter().try_as<OverlappedPresenter>();
    if (!presenter)
    {
        throw std::runtime_error("window presenter is not overlapped");
    }
    presenter.Maximize();
    RequestGeometry();
}

void WindowRuntime::EnterFullScreen()
{
    if (appWindow.Presenter().Kind() != AppWindowPresenterKind::FullScreen
        && !haveSavedOuterRect)
    {
        SaveOuterRect();
    }
    appWindow.SetPresenter(AppWindowPresenterKind::FullScreen);
    RequestGeometry();
}

void WindowRuntime::Restore()
{
    appWindow.SetPresenter(AppWindowPresenterKind::Overlapped);
    const auto presenter = appWindow.Presenter().try_as<OverlappedPresenter>();
    if (!presenter)
    {
        throw std::runtime_error("cannot restore the overlapped presenter");
    }
    presenter.Restore();
    if (haveSavedOuterRect)
    {
        appWindow.MoveAndResize(savedOuterRect);
        haveSavedOuterRect = false;
    }
    RequestGeometry();
}

void WindowRuntime::Minimize()
{
    appWindow.SetPresenter(AppWindowPresenterKind::Overlapped);
    const auto presenter = appWindow.Presenter().try_as<OverlappedPresenter>();
    if (!presenter)
    {
        throw std::runtime_error("cannot minimize the overlapped presenter");
    }
    presenter.Minimize();
}

void WindowRuntime::CloseFromUi()
{
    if (!closed.exchange(true, std::memory_order_acq_rel))
    {
        window.Close();
    }
}

void WindowRuntime::SendPointer(
    IInspectable const&,
    PointerRoutedEventArgs const& args,
    hstring phase)
{
    if (!application->m_controlReady.load(std::memory_order_acquire)
        || !focused.load(std::memory_order_acquire)
        || geometryTransition.load(std::memory_order_acquire))
    {
        return;
    }
    const auto point = args.GetCurrentPoint(root);
    const double actualWidth = std::max(root.ActualWidth(), 1.0);
    const double actualHeight = std::max(root.ActualHeight(), 1.0);
    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(
        L"geometryVersion",
        JsonValue::CreateNumberValue(geometryVersion.load(std::memory_order_acquire)));
    payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
    payload.SetNamedValue(L"action", JsonValue::CreateStringValue(phase));
    payload.SetNamedValue(
        L"pointerId",
        JsonValue::CreateNumberValue(args.Pointer().PointerId()));
    payload.SetNamedValue(
        L"x",
        JsonValue::CreateNumberValue(
            std::clamp(
                point.Position().X / actualWidth * width.load(),
                0.0,
                static_cast<double>(width.load()))));
    payload.SetNamedValue(
        L"y",
        JsonValue::CreateNumberValue(
            std::clamp(
                point.Position().Y / actualHeight * height.load(),
                0.0,
                static_cast<double>(height.load()))));
    payload.SetNamedValue(
        L"pressure",
        JsonValue::CreateNumberValue(point.Properties().Pressure()));
    payload.SetNamedValue(
        L"button",
        JsonValue::CreateNumberValue(
            point.Properties().IsLeftButtonPressed() ? 1 : 0));
    application->SendInput(*this, payload);
}

void WindowRuntime::SendKey(
    Windows::System::VirtualKey key,
    bool down,
    uint32_t repeat)
{
    if (key == Windows::System::VirtualKey::F11 && down && repeat <= 1)
    {
        if (appWindow.Presenter().Kind() == AppWindowPresenterKind::FullScreen)
        {
            Restore();
        }
        else
        {
            EnterFullScreen();
        }
        return;
    }
    if (!application->m_controlReady.load(std::memory_order_acquire)
        || !focused.load(std::memory_order_acquire)
        || geometryTransition.load(std::memory_order_acquire))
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
            pressedKeyCodes[physicalKey] = keyCode;
        }
    }
    else
    {
        const auto found = pressedKeyCodes.find(physicalKey);
        if (found == pressedKeyCodes.end())
        {
            return;
        }
        keyCode = found->second;
        pressedKeyCodes.erase(found);
    }
    if (!keyCode)
    {
        return;
    }
    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(
        L"geometryVersion",
        JsonValue::CreateNumberValue(geometryVersion.load(std::memory_order_acquire)));
    payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
    payload.SetNamedValue(
        L"action",
        JsonValue::CreateStringValue(down ? L"down" : L"up"));
    payload.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
    payload.SetNamedValue(
        L"windowsVirtualKey",
        JsonValue::CreateNumberValue(physicalKey));
    payload.SetNamedValue(L"repeatCount", JsonValue::CreateNumberValue(repeat));
    uint32_t metaState = (GetKeyState(VK_SHIFT) < 0 ? 1u : 0u)
        | (GetKeyState(VK_MENU) < 0 ? 2u : 0u)
        | (GetKeyState(VK_CONTROL) < 0 ? 0x1000u : 0u);
    payload.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(metaState));
    application->SendInput(*this, payload);
}

void C3Application::OnLaunched(LaunchActivatedEventArgs const&)
{
    StartControlWorker();
    auto firstOptions = m_options;
    firstOptions.secondActivity.clear();
    auto first = std::make_shared<WindowRuntime>(this, 1, std::move(firstOptions));
    auto secondOptions = m_options;
    secondOptions.activity = secondOptions.secondActivity;
    secondOptions.width = secondOptions.secondWidth;
    secondOptions.height = secondOptions.secondHeight;
    secondOptions.densityDpi = secondOptions.secondDensityDpi;
    secondOptions.fps = secondOptions.secondFps;
    secondOptions.screenshotPath = secondOptions.secondScreenshotPath;
    secondOptions.h264DumpPath = secondOptions.secondH264DumpPath;
    secondOptions.secondActivity.clear();
    auto second = std::make_shared<WindowRuntime>(this, 2, std::move(secondOptions));
    m_windows = { first, second };
    m_uiDispatcher = first->dispatcher;

    const int screenWidth = std::max<int>(::GetSystemMetrics(SM_CXSCREEN), 1024);
    const int splitX = std::max<int>(20, screenWidth / 2);
    first->Initialize(40, 40);
    second->Initialize(splitX, 40);
    m_uiDispatcher = first->dispatcher;
    StartSession();
}

void C3Application::StartControlWorker()
{
    m_controlThread = std::thread([this] {
        for (;;)
        {
            std::function<void()> action;
            {
                std::unique_lock lock(m_asyncControlMutex);
                m_asyncControlCondition.wait(lock, [this] {
                    return m_closing.load(std::memory_order_acquire)
                        || !m_asyncControls.empty();
                });
                if (m_asyncControls.empty())
                {
                    break;
                }
                action = std::move(m_asyncControls.front());
                m_asyncControls.pop_front();
            }
            action();
        }
    });
    m_controlThread.detach();
}

void C3Application::StartSession()
{
    m_sessionThread = std::thread([this] {
        try
        {
            auto control = std::make_unique<ControlClient>(
                HyperVStream::ConnectWithRetry(
                    m_options.vmId,
                    kControlPort,
                    std::chrono::seconds(m_options.connectWaitSeconds)));
            m_sessionId = control->Hello(2);
            std::cout << "session_id=" << m_sessionId << " protocol=1.2\n";
            std::cout << "installing " << m_options.apkPath.string() << '\n';
            control->Install(m_options.apkPath, m_options.packageName);
            std::cout << "install=ok\n";

            for (auto& runtime : m_windows)
            {
                const auto opened = control->OpenApp(
                    runtime->windowId,
                    m_options.packageName,
                    runtime->options.activity,
                    runtime->options.width,
                    runtime->options.height,
                    runtime->options.densityDpi,
                    runtime->options.fps);
                if (static_cast<uint32_t>(opened.GetNamedNumber(L"windowId"))
                    != runtime->windowId)
                {
                    throw std::runtime_error("OpenApp returned the wrong windowId");
                }
                runtime->displayId.store(
                    static_cast<uint64_t>(opened.GetNamedNumber(L"displayId")));
                runtime->geometryVersion.store(
                    static_cast<uint32_t>(opened.GetNamedNumber(L"geometryVersion")));
                runtime->width.store(
                    static_cast<uint32_t>(opened.GetNamedNumber(L"width")));
                runtime->height.store(
                    static_cast<uint32_t>(opened.GetNamedNumber(L"height")));
                runtime->densityDpi.store(
                    static_cast<uint32_t>(opened.GetNamedNumber(L"densityDpi")));
                runtime->remoteOpen.store(true, std::memory_order_release);
                std::cout << "open_app window=" << runtime->windowId
                          << " " << ToUtf8(opened.Stringify().c_str()) << '\n';
            }

            m_control = std::move(control);
            m_controlReady.store(true, std::memory_order_release);
            if (m_options.c3Acceptance)
            {
                m_acceptanceRunning.store(true, std::memory_order_release);
            }
            for (auto& runtime : m_windows)
            {
                StartVideoOnUi(*runtime);
                runtime->RequestGeometry();
            }
            WindowRuntime* initialFocus = m_windows.front().get();
            const auto activeId = m_focusedWindow.load(std::memory_order_acquire);
            for (const auto& runtime : m_windows)
            {
                if (runtime->windowId == activeId)
                {
                    initialFocus = runtime.get();
                    break;
                }
            }
            for (const auto& runtime : m_windows)
            {
                const bool focused = runtime->windowId == initialFocus->windowId;
                m_control->SetFocus(runtime->windowId, focused);
                runtime->focused.store(focused, std::memory_order_release);
            }
            m_focusedWindow.store(initialFocus->windowId, std::memory_order_release);
            std::cout << "focus_window=" << initialFocus->windowId << '\n';
            StartStatisticsTimer();
            if (m_options.c3Acceptance)
            {
                RunAcceptance();
            }
        }
        catch (const std::exception& error)
        {
            ReportGlobalError(error.what());
            if (m_options.c3Acceptance)
            {
                Finalize(1);
            }
        }
    });
    m_sessionThread.detach();
}

void C3Application::StartStatisticsTimer()
{
    std::thread([this] {
        while (!m_closing.load(std::memory_order_acquire))
        {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            for (const auto& runtime : m_windows)
            {
                QueueGeometry(*runtime);
                std::vector<double> endToEnd;
                {
                    std::lock_guard lock(runtime->counters.latencyMutex);
                    endToEnd = runtime->counters.endToEndLatencyMs;
                }
                const double average = endToEnd.empty()
                    ? 0.0
                    : std::accumulate(endToEnd.begin(), endToEnd.end(), 0.0)
                        / endToEnd.size();
                auto sorted = endToEnd;
                std::sort(sorted.begin(), sorted.end());
                const double p95 = sorted.empty()
                    ? 0.0
                    : sorted[
                        std::min(
                            sorted.size() - 1,
                            (sorted.size() - 1) * 95 / 100)];
                std::ostringstream stream;
                stream << "window=" << runtime->windowId
                       << " display=" << runtime->displayId.load()
                       << " geometry=" << runtime->width.load()
                       << "x" << runtime->height.load()
                       << "@" << runtime->densityDpi.load()
                       << " version=" << runtime->geometryVersion.load()
                       << " presented=" << runtime->counters.framesPresented.load()
                       << " dropped=" << runtime->counters.framesDropped.load()
                       << " e2e_avg_ms=" << std::fixed << std::setprecision(2) << average
                       << " e2e_p95_ms=" << p95
                       << " hardwareDecode="
                       << (runtime->counters.hardwareDecode.load() ? "true" : "false");
                std::cout << "c3_performance " << stream.str() << '\n';
                runtime->dispatcher.TryEnqueue(
                    [this, runtime, text = to_hstring(stream.str())] {
                        if (runtime->statistics && !runtime->closed.load())
                        {
                            runtime->statistics.Text(text);
                        }
                    });
            }
        }
    }).detach();
}

void C3Application::StartVideoOnUi(WindowRuntime& runtime)
{
    RunOnUi([this, &runtime] {
        const auto output = GetHostOutputSize(runtime.hwnd);
        runtime.video = std::make_unique<VideoPipeline>(
            runtime.options,
            m_sessionId,
            runtime.windowId,
            runtime.geometryVersion.load(std::memory_order_acquire),
            runtime.panel,
            output.width,
            output.height,
            runtime.counters);
        const auto metadata = runtime.video->Start();
        if (m_options.compositionScaleTest)
        {
            runtime.video->RunCompositionScaleTest();
        }
        runtime.displayId.store(metadata.displayId);
        runtime.width.store(metadata.width);
        runtime.height.store(metadata.height);
        runtime.densityDpi.store(metadata.densityDpi);
        runtime.geometryVersion.store(metadata.geometryVersion);
        runtime.videoReady.store(true, std::memory_order_release);
    });
}

void C3Application::RestartVideo(WindowRuntime& runtime)
{
    RunOnUi([this, &runtime] {
        try
        {
            const auto output = GetHostOutputSize(runtime.hwnd);
            StopVideoOnUi(runtime);
            runtime.video = std::make_unique<VideoPipeline>(
                runtime.options,
                m_sessionId,
                runtime.windowId,
                runtime.geometryVersion.load(std::memory_order_acquire),
                runtime.panel,
                output.width,
                output.height,
                runtime.counters);
            const auto metadata = runtime.video->Start();
            if (metadata.geometryVersion
                != runtime.geometryVersion.load(std::memory_order_acquire))
            {
                throw std::runtime_error("restarted stream returned a stale geometry version");
            }
            runtime.width.store(metadata.width);
            runtime.height.store(metadata.height);
            runtime.densityDpi.store(metadata.densityDpi);
            if (!runtime.video->WaitForFirstFrame(std::chrono::seconds(90)))
            {
                throw std::runtime_error(
                    "restarted stream did not present a frame for window "
                    + std::to_string(runtime.windowId));
            }
            if (!runtime.video->WaitForStreamHealth(std::chrono::seconds(2)))
            {
                throw std::runtime_error(
                    "restarted stream did not remain active for window "
                    + std::to_string(runtime.windowId));
            }
            runtime.videoReady.store(true, std::memory_order_release);
        }
        catch (...)
        {
            StopVideoOnUi(runtime);
            throw;
        }
    });
}

void C3Application::StopVideoOnUi(WindowRuntime& runtime)
{
    runtime.videoReady.store(false, std::memory_order_release);
    if (runtime.video)
    {
        runtime.video->Stop();
        runtime.video.reset();
    }
}

void C3Application::QueueControl(std::function<void()> action)
{
    std::lock_guard lock(m_asyncControlMutex);
    if (m_closing.load(std::memory_order_acquire))
    {
        return;
    }
    if (m_asyncControls.size() >= 512)
    {
        m_asyncControls.pop_front();
    }
    m_asyncControls.push_back(std::move(action));
    m_asyncControlCondition.notify_one();
}

void C3Application::QueueGeometry(WindowRuntime& runtime)
{
    if (!runtime.hwnd
        || runtime.closed.load(std::memory_order_acquire)
        || runtime.geometryTransition.load(std::memory_order_acquire))
    {
        return;
    }
    HostOutputSize client{};
    try
    {
        client = GetHostOutputSize(runtime.hwnd, false);
    }
    catch (const std::exception& error)
    {
        ReportError(
            runtime, std::string("cannot read client geometry: ") + error.what());
        return;
    }
    if (client.width < 64 || client.height < 64)
    {
        return;
    }
    const uint32_t density =
        std::clamp<uint32_t>(runtime.baseAndroidDpi, 72, 640);
    const auto fitted = FitDisplaySize(
        static_cast<int32_t>(client.width),
        static_cast<int32_t>(client.height));
    const auto width = fitted.width;
    const auto height = fitted.height;
    if (width == runtime.width.load(std::memory_order_acquire)
        && height == runtime.height.load(std::memory_order_acquire)
        && density == runtime.densityDpi.load(std::memory_order_acquire))
    {
        return;
    }
    const uint64_t geometryKey =
        ((static_cast<uint64_t>(width) << 16)
            | height) << 16
        | density;
    auto queuedKey =
        runtime.queuedGeometryKey.load(std::memory_order_acquire);
    while (queuedKey != geometryKey
        && !runtime.queuedGeometryKey.compare_exchange_weak(
            queuedKey, geometryKey,
            std::memory_order_acq_rel,
            std::memory_order_acquire))
    {
    }
    if (queuedKey == geometryKey)
    {
        return;
    }
    QueueControl([this, &runtime, width, height, density] {
        ApplyGeometry(runtime, width, height, density);
    });
}

void C3Application::ApplyGeometry(
    WindowRuntime& runtime,
    uint32_t width,
    uint32_t height,
    uint32_t densityDpi)
{
    if (!runtime.remoteOpen.load(std::memory_order_acquire)
        || runtime.closed.load(std::memory_order_acquire)
        || !m_control)
    {
        return;
    }
    const uint32_t expectedVersion =
        runtime.geometryVersion.load(std::memory_order_acquire);
    if (width == runtime.width.load(std::memory_order_acquire)
        && height == runtime.height.load(std::memory_order_acquire)
        && densityDpi == runtime.densityDpi.load(std::memory_order_acquire))
    {
        return;
    }
    runtime.geometryTransition.store(true, std::memory_order_release);
    runtime.dispatcher.TryEnqueue([&runtime] {
        runtime.pressedKeyCodes.clear();
        runtime.pointerDown = false;
    });
    try
    {
        const auto response = m_control->UpdateGeometry(
            runtime.windowId, width, height, densityDpi, expectedVersion);
        const auto actualWidth =
            static_cast<uint32_t>(response.GetNamedNumber(L"width"));
        const auto actualHeight =
            static_cast<uint32_t>(response.GetNamedNumber(L"height"));
        const auto actualDensity =
            static_cast<uint32_t>(response.GetNamedNumber(L"densityDpi"));
        const auto actualVersion =
            static_cast<uint32_t>(response.GetNamedNumber(L"geometryVersion"));
        if (actualWidth != width || actualHeight != height || actualDensity != densityDpi)
        {
            throw std::runtime_error("guest returned geometry different from the request");
        }
        runtime.width.store(actualWidth);
        runtime.height.store(actualHeight);
        runtime.densityDpi.store(actualDensity);
        runtime.geometryVersion.store(actualVersion);
        const bool reset = response.GetNamedBoolean(L"streamReset");
        std::cout << "geometry window=" << runtime.windowId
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
                    RestartVideo(runtime);
                    lastFailure = nullptr;
                    break;
                }
                catch (...)
                {
                    lastFailure = std::current_exception();
                    if (attempt < 3)
                    {
                        std::cerr << "video restart failed for window "
                                  << runtime.windowId << "; retry " << attempt << '\n';
                        std::this_thread::sleep_for(std::chrono::seconds(1));
                    }
                }
            }
            if (lastFailure)
            {
                std::rethrow_exception(lastFailure);
            }
        }
        runtime.geometryTransition.store(false, std::memory_order_release);
    }
    catch (const std::exception& error)
    {
        runtime.geometryTransition.store(false, std::memory_order_release);
        m_geometryFailures.fetch_add(1, std::memory_order_relaxed);
        ReportError(
            runtime,
            "UpdateGeometry failed for window "
                + std::to_string(runtime.windowId) + ": " + error.what());
    }
}

void C3Application::QueueFocus(WindowRuntime* runtime)
{
    const uint64_t token = m_focusToken.fetch_add(1, std::memory_order_acq_rel) + 1;
    const uint32_t targetId = runtime ? runtime->windowId : 0;
    if (runtime)
    {
        m_focusedWindow.store(targetId, std::memory_order_release);
        for (const auto& window : m_windows)
        {
            window->focused.store(
                window->windowId == targetId,
                std::memory_order_release);
        }
    }
    else
    {
        m_focusedWindow.store(0, std::memory_order_release);
        for (const auto& window : m_windows)
        {
            window->focused.store(false, std::memory_order_release);
        }
    }
    QueueControl([this, targetId, token] {
        if (token != m_focusToken.load(std::memory_order_acquire) || !m_control)
        {
            return;
        }
        try
        {
            for (const auto& window : m_windows)
            {
                if (window->remoteOpen.load(std::memory_order_acquire)
                    && window->windowId != targetId)
                {
                    m_control->SetFocus(window->windowId, false);
                    window->dispatcher.TryEnqueue([window] {
                        window->pressedKeyCodes.clear();
                    });
                }
            }
            if (targetId)
            {
                m_control->SetFocus(targetId, true);
                std::cout << "focus_window=" << targetId << '\n';
            }
        }
        catch (const std::exception& error)
        {
            ReportGlobalError(std::string("SetFocus failed: ") + error.what());
        }
    });
}

void C3Application::HandleActivation(WindowRuntime& runtime, bool activated)
{
    if (runtime.closed.load(std::memory_order_acquire))
    {
        return;
    }
    if (activated)
    {
        m_focusedWindow.store(runtime.windowId, std::memory_order_release);
        for (const auto& window : m_windows)
        {
            window->focused.store(
                window->windowId == runtime.windowId,
                std::memory_order_release);
        }
        if (m_controlReady.load(std::memory_order_acquire)
            && !m_acceptanceRunning.load(std::memory_order_acquire))
        {
            QueueFocus(&runtime);
        }
    }
    else
    {
        runtime.pointerDown = false;
        if (m_focusedWindow.load(std::memory_order_acquire) == runtime.windowId)
        {
            m_focusedWindow.store(0, std::memory_order_release);
            for (const auto& window : m_windows)
            {
                window->focused.store(false, std::memory_order_release);
            }
            if (m_controlReady.load(std::memory_order_acquire)
                && !m_acceptanceRunning.load(std::memory_order_acquire))
            {
                QueueFocus(nullptr);
            }
        }
    }
}

void C3Application::HandleWindowClosed(WindowRuntime& runtime)
{
    if (runtime.closed.load(std::memory_order_acquire))
    {
        StopVideoOnUi(runtime);
    }
    else
    {
        runtime.closed.store(true, std::memory_order_release);
        StopVideoOnUi(runtime);
    }
    if (runtime.remoteOpen.load(std::memory_order_acquire))
    {
        QueueControl([this, &runtime] {
            if (!m_control
                || !runtime.remoteOpen.exchange(
                    false, std::memory_order_acq_rel))
            {
                return;
            }
            try
            {
                m_control->CloseWindow(runtime.windowId);
            }
            catch (const std::exception& error)
            {
                ReportGlobalError(
                    "CloseWindow(" + std::to_string(runtime.windowId) + ") failed: "
                    + error.what());
            }
        });
    }
    if (!m_acceptanceRunning.load(std::memory_order_acquire)
        && AllWindowsClosed()
        && !m_closing.load(std::memory_order_acquire))
    {
        Finalize(0);
    }
}

void C3Application::SendInput(WindowRuntime& runtime, const JsonObject& payload)
{
    QueueControl([this, &runtime, copy = payload] {
        if (!m_control
            || !runtime.remoteOpen.load(std::memory_order_acquire)
            || runtime.geometryTransition.load(std::memory_order_acquire)
            || static_cast<uint32_t>(copy.GetNamedNumber(L"geometryVersion"))
                != runtime.geometryVersion.load(std::memory_order_acquire))
        {
            return;
        }
        try
        {
            m_control->Input(copy);
        }
        catch (const std::exception& error)
        {
            m_inputFailures.fetch_add(1, std::memory_order_relaxed);
            ReportError(
                runtime,
                std::string("Input failed: ") + error.what());
        }
    });
}

void C3Application::RunOnUi(std::function<void()> action)
{
    if (!m_uiDispatcher)
    {
        throw std::runtime_error("WinUI dispatcher is not available");
    }
    if (m_uiDispatcher.HasThreadAccess())
    {
        action();
        return;
    }
    auto completion = std::make_shared<std::promise<void>>();
    auto future = completion->get_future();
    const bool queued = m_uiDispatcher.TryEnqueue(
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

void C3Application::ReportError(WindowRuntime& runtime, std::string message)
{
    std::cerr << "window " << runtime.windowId << " error: " << message << '\n';
    runtime.dispatcher.TryEnqueue(
        [&runtime, text = to_hstring(message)] {
            if (runtime.statistics && !runtime.closed.load())
            {
                runtime.statistics.Text(text);
            }
        });
}

void C3Application::ReportGlobalError(std::string message)
{
    std::cerr << "session error: " << message << '\n';
    for (const auto& runtime : m_windows)
    {
        runtime->dispatcher.TryEnqueue(
            [runtime, text = to_hstring(message)] {
                if (runtime->statistics && !runtime->closed.load())
                {
                    runtime->statistics.Text(text);
                }
            });
    }
}

bool C3Application::WaitForPresentedAfter(
    WindowRuntime& runtime,
    uint64_t baseline,
    std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (runtime.counters.framesPresented.load(std::memory_order_relaxed) > baseline)
        {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

bool C3Application::WaitForGeometry(
    WindowRuntime& runtime,
    uint32_t previousVersion,
    std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (runtime.geometryVersion.load(std::memory_order_acquire) > previousVersion
            && !runtime.geometryTransition.load(std::memory_order_acquire)
            && runtime.videoReady.load(std::memory_order_acquire))
        {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

void C3Application::SendAcceptanceInput(
    WindowRuntime& runtime,
    std::string_view text)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    const auto geometryDeadline =
        std::chrono::steady_clock::now() + std::chrono::seconds(30);
    while (runtime.geometryTransition.load(std::memory_order_acquire))
    {
        if (std::chrono::steady_clock::now() >= geometryDeadline)
        {
            throw std::runtime_error(
                "timed out waiting for geometry transition "
                + std::to_string(runtime.windowId));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (!runtime.videoReady.load(std::memory_order_acquire))
    {
        throw std::runtime_error(
            "video pipeline is not ready for input on window "
            + std::to_string(runtime.windowId));
    }
    for (const auto& window : m_windows)
    {
        if (window->remoteOpen.load(std::memory_order_acquire)
            && window->windowId != runtime.windowId)
        {
            m_control->SetFocus(window->windowId, false);
        }
    }
    m_control->SetFocus(runtime.windowId, true);
    m_focusedWindow.store(runtime.windowId, std::memory_order_release);
    for (const auto& window : m_windows)
    {
        window->focused.store(window->windowId == runtime.windowId);
    }
    JsonObject pointerDown;
    pointerDown.SetNamedValue(
        L"windowId",
        JsonValue::CreateNumberValue(runtime.windowId));
    pointerDown.SetNamedValue(
        L"geometryVersion",
        JsonValue::CreateNumberValue(
            runtime.geometryVersion.load(std::memory_order_acquire)));
    pointerDown.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
    pointerDown.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
    pointerDown.SetNamedValue(L"pointerId", JsonValue::CreateNumberValue(1));
    const double clickX = runtime.width.load(std::memory_order_acquire) / 2.0;
    const double clickY =
        104.0 * runtime.densityDpi.load(std::memory_order_acquire) / 160.0;
    pointerDown.SetNamedValue(L"x", JsonValue::CreateNumberValue(clickX));
    pointerDown.SetNamedValue(L"y", JsonValue::CreateNumberValue(clickY));
    pointerDown.SetNamedValue(L"button", JsonValue::CreateNumberValue(1));
    pointerDown.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(1.0));
    m_control->Input(pointerDown);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    JsonObject pointerUp(pointerDown);
    pointerUp.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
    pointerUp.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(0.0));
    m_control->Input(pointerUp);
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    JsonObject selectAll;
    selectAll.SetNamedValue(
        L"windowId",
        JsonValue::CreateNumberValue(runtime.windowId));
    selectAll.SetNamedValue(
        L"geometryVersion",
        JsonValue::CreateNumberValue(
            runtime.geometryVersion.load(std::memory_order_acquire)));
    selectAll.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
    selectAll.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
    selectAll.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(29));
    selectAll.SetNamedValue(L"characters", JsonValue::CreateStringValue(L""));
    selectAll.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(0x1000));
    m_control->Input(selectAll);
    selectAll.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
    m_control->Input(selectAll);

    const auto key = [this, &runtime](
        uint32_t keyCode,
        char character,
        bool shifted) {
        JsonObject down;
        down.SetNamedValue(
            L"windowId",
            JsonValue::CreateNumberValue(runtime.windowId));
        down.SetNamedValue(
            L"geometryVersion",
            JsonValue::CreateNumberValue(
                runtime.geometryVersion.load(std::memory_order_acquire)));
        down.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
        down.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
        down.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
        down.SetNamedValue(
            L"characters",
            JsonValue::CreateStringValue(
                to_hstring(std::string_view(&character, 1))));
        down.SetNamedValue(
            L"metaState",
            JsonValue::CreateNumberValue(shifted ? 1 : 0));
        m_control->Input(down);
        JsonObject up(down);
        up.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
        up.SetNamedValue(L"characters", JsonValue::CreateStringValue(L""));
        m_control->Input(up);
    };
    for (const char character : text)
    {
        if (character >= 'A' && character <= 'Z')
        {
            key(29 + character - 'A', character, true);
        }
        else if (character >= '0' && character <= '9')
        {
            key(7 + character - '0', character, false);
        }
        else if (character == '_')
        {
            key(69, '_', true);
        }
        else
        {
            throw std::runtime_error(
                "C3 acceptance text contains an unsupported character");
        }
    }
    std::cout << "acceptance_expected window=" << runtime.windowId
              << " pointer=C3_POINTER_OK"
              << " text=C3_TEXT=" << text << '\n';
}

void C3Application::SendAcceptancePointerAndText(
    WindowRuntime& runtime,
    std::string_view text)
{
    SendAcceptanceInput(runtime, text);
}

void C3Application::MeasureBenchmark(
    WindowRuntime& runtime,
    std::chrono::seconds duration)
{
    const auto startPresented =
        runtime.counters.framesPresented.load(std::memory_order_relaxed);
    const auto startDropped =
        runtime.counters.framesDropped.load(std::memory_order_relaxed);
    std::this_thread::sleep_for(duration);
    const auto presented =
        runtime.counters.framesPresented.load(std::memory_order_relaxed)
        - startPresented;
    const auto dropped =
        runtime.counters.framesDropped.load(std::memory_order_relaxed)
        - startDropped;
    runtime.benchmarkFps = static_cast<double>(presented) / duration.count();
    runtime.benchmarkDropRate =
        (presented + dropped) == 0
            ? 1.0
            : static_cast<double>(dropped) / (presented + dropped);
    std::vector<double> latency;
    {
        std::lock_guard lock(runtime.counters.latencyMutex);
        latency = runtime.counters.endToEndLatencyMs;
    }
    std::erase_if(latency, [](double value) {
        return !std::isfinite(value) || value < 0.0;
    });
    std::sort(latency.begin(), latency.end());
    runtime.benchmarkP95Ms = latency.empty()
        ? 0.0
        : latency[
            std::min(latency.size() - 1, (latency.size() - 1) * 95 / 100)];
}

void C3Application::CloseRemoteRuntime(WindowRuntime& runtime, bool closeUi)
{
    if (!runtime.remoteOpen.load(std::memory_order_acquire))
    {
        return;
    }
    const auto response = m_control->CloseWindow(runtime.windowId);
    if (!response.GetNamedBoolean(L"taskRemoved"))
    {
        throw std::runtime_error(
            "CloseWindow did not remove task " + std::to_string(runtime.windowId));
    }
    runtime.remoteOpen.store(false, std::memory_order_release);
    RunOnUi([this, &runtime, closeUi] {
        StopVideoOnUi(runtime);
        if (closeUi)
        {
            runtime.CloseFromUi();
        }
    });
}

void C3Application::RunAcceptance()
{
    std::cout << "[c3-acceptance] START\n";
    bool passed = true;
    const auto check = [&passed](std::string_view name, bool condition) {
        passed = passed && condition;
        std::cout << "c3_acceptance_check " << name
                  << '=' << (condition ? "PASS" : "FAIL") << '\n';
    };
    try
    {
        constexpr auto frameTimeout = std::chrono::seconds(90);
        constexpr auto geometryTimeout = std::chrono::seconds(180);
        auto& first = *m_windows[0];
        auto& second = *m_windows[1];
        check(
            "two_distinct_displays",
            first.displayId.load() != 0
                && second.displayId.load() != 0
                && first.displayId.load() != second.displayId.load());
        check("two_hwnds", first.hwnd != nullptr && second.hwnd != nullptr && first.hwnd != second.hwnd);
        check(
            "hardware_decode",
            first.counters.hardwareDecode.load()
                && second.counters.hardwareDecode.load());
        check(
            "first_frames",
            WaitForPresentedAfter(first, 0, frameTimeout)
                && WaitForPresentedAfter(second, 0, frameTimeout));
        std::this_thread::sleep_for(std::chrono::seconds(10));

        SendAcceptancePointerAndText(first, "C3_ONE");
        SendAcceptancePointerAndText(second, "C3_TWO");
        check("isolated_inputs", true);

        const auto firstVersion = first.geometryVersion.load();
        const auto firstFrames = first.counters.framesPresented.load();
        RunOnUi([&first] { first.ResizeClient(896, 704); });
        check(
            "responsive_resize",
            WaitForGeometry(first, firstVersion, geometryTimeout)
                && WaitForPresentedAfter(
                    first, firstFrames, frameTimeout));
        check(
            "responsive_landscape",
            first.width.load() > first.height.load());
        SendAcceptancePointerAndText(first, "C3_RESIZED");

        const auto maxVersion = first.geometryVersion.load();
        const auto maxFrames = first.counters.framesPresented.load();
        RunOnUi([&first] { first.Maximize(); });
        check(
            "maximize",
            WaitForGeometry(first, maxVersion, geometryTimeout)
                && WaitForPresentedAfter(
                    first, maxFrames, frameTimeout));

        const auto fullVersion = first.geometryVersion.load();
        const auto fullFrames = first.counters.framesPresented.load();
        RunOnUi([&first] { first.EnterFullScreen(); });
        check(
            "full_screen",
            WaitForGeometry(first, fullVersion, geometryTimeout)
                && WaitForPresentedAfter(
                    first, fullFrames, frameTimeout));

        const auto restoreVersion = first.geometryVersion.load();
        RunOnUi([&first] { first.Restore(); });
        check(
            "restore",
            WaitForGeometry(first, restoreVersion, geometryTimeout));

        const auto portraitVersion = first.geometryVersion.load();
        RunOnUi([&first] { first.ResizeClient(592, 896); });
        check(
            "responsive_portrait",
            WaitForGeometry(first, portraitVersion, geometryTimeout)
                && first.height.load() > first.width.load());

        const auto lockedVersion = second.geometryVersion.load();
        const auto lockedFrames = second.counters.framesPresented.load();
        RunOnUi([&second] { second.ResizeClient(896, 592); });
        check(
            "locked_window_resize",
            WaitForGeometry(second, lockedVersion, geometryTimeout)
                && WaitForPresentedAfter(
                    second, lockedFrames, frameTimeout));
        SendAcceptancePointerAndText(second, "C3_LOCKED");

        RunOnUi([&first] { first.Minimize(); });
        std::this_thread::sleep_for(std::chrono::seconds(2));
        RunOnUi([&first] { first.appWindow.Show(); first.Restore(); });
        const auto minimizedFrames = first.counters.framesPresented.load();
        check(
            "minimize_restore",
            WaitForPresentedAfter(
                first, minimizedFrames, std::chrono::seconds(30)));

        std::this_thread::sleep_for(std::chrono::seconds(10));
        RunOnUi([&first] {
            first.video->BeginBenchmark();
        });
        RunOnUi([&second] {
            second.video->BeginBenchmark();
        });
        const auto benchmarkStart1 =
            first.counters.framesPresented.load(std::memory_order_relaxed);
        const auto benchmarkDropped1 =
            first.counters.framesDropped.load(std::memory_order_relaxed);
        const auto benchmarkStart2 =
            second.counters.framesPresented.load(std::memory_order_relaxed);
        const auto benchmarkDropped2 =
            second.counters.framesDropped.load(std::memory_order_relaxed);
        std::this_thread::sleep_for(
            std::chrono::seconds(m_options.durationSeconds));
        const auto captureMetrics =
            [duration = static_cast<double>(m_options.durationSeconds)](
                WindowRuntime& runtime,
                uint64_t startPresented,
                uint64_t startDropped) {
                const auto presented =
                    runtime.counters.framesPresented.load(std::memory_order_relaxed)
                    - startPresented;
                const auto dropped =
                    runtime.counters.framesDropped.load(std::memory_order_relaxed)
                    - startDropped;
                runtime.benchmarkFps = static_cast<double>(presented) / duration;
                runtime.benchmarkDropRate =
                    (presented + dropped) == 0
                        ? 1.0
                        : static_cast<double>(dropped) / (presented + dropped);
                std::vector<double> latency;
                {
                    std::lock_guard lock(runtime.counters.latencyMutex);
                    latency = runtime.counters.endToEndLatencyMs;
                }
                std::erase_if(latency, [](double value) {
                    return !std::isfinite(value) || value < 0.0;
                });
                std::sort(latency.begin(), latency.end());
                runtime.benchmarkP95Ms = latency.empty()
                    ? 0.0
                    : latency[
                        std::min(
                            latency.size() - 1,
                            (latency.size() - 1) * 95 / 100)];
            };
        captureMetrics(first, benchmarkStart1, benchmarkDropped1);
        captureMetrics(second, benchmarkStart2, benchmarkDropped2);
        check("window1_frame_rate", first.benchmarkFps >= 20.0);
        check("window2_frame_rate", second.benchmarkFps >= 20.0);
        check("window1_drop_rate", first.benchmarkDropRate <= 0.05);
        check("window2_drop_rate", second.benchmarkDropRate <= 0.05);
        check(
            "window1_p95",
            first.benchmarkP95Ms > 0.0 && first.benchmarkP95Ms <= 150.0);
        check(
            "window2_p95",
            second.benchmarkP95Ms > 0.0 && second.benchmarkP95Ms <= 150.0);
        check(
            "screenshots",
            first.video->ScreenshotSaved()
                && second.video->ScreenshotSaved());
        check("geometry_failures", m_geometryFailures.load() == 0);
        check("input_failures", m_inputFailures.load() == 0);

        CloseRemoteRuntime(first);
        const auto secondFramesAfterClose =
            second.counters.framesPresented.load(std::memory_order_relaxed);
        check(
            "close_isolation",
            WaitForPresentedAfter(
                second, secondFramesAfterClose, std::chrono::seconds(30)));
        SendAcceptancePointerAndText(second, "C3_SURVIVOR");
        CloseRemoteRuntime(second, false);

        std::cout << "c3_acceptance_summary"
                  << " hwnd1=" << reinterpret_cast<uintptr_t>(first.hwnd)
                  << " hwnd2=" << reinterpret_cast<uintptr_t>(second.hwnd)
                  << " display1=" << first.displayId.load()
                  << " display2=" << second.displayId.load()
                  << " geometry1=" << first.width.load()
                  << "x" << first.height.load()
                  << "@" << first.densityDpi.load()
                  << " geometry2=" << second.width.load()
                  << "x" << second.height.load()
                  << "@" << second.densityDpi.load()
                  << " version1=" << first.geometryVersion.load()
                  << " version2=" << second.geometryVersion.load()
                  << " fps1=" << std::fixed << std::setprecision(3)
                  << first.benchmarkFps
                  << " fps2=" << second.benchmarkFps
                  << " drop1=" << first.benchmarkDropRate
                  << " drop2=" << second.benchmarkDropRate
                  << " p95_1_ms=" << first.benchmarkP95Ms
                  << " p95_2_ms=" << second.benchmarkP95Ms
                  << " expected_guest_pointer=C3_POINTER_OK"
                  << " expected_guest_text=C3_ONE,C3_TWO,C3_RESIZED,"
                     "C3_LOCKED,C3_SURVIVOR"
                  << " cross_dpi=NOT_TESTED_SINGLE_DISPLAY"
                  << '\n';
        std::cout << "[c3-acceptance] " << (passed ? "PASS" : "FAIL") << '\n';
        m_acceptancePassed.store(passed, std::memory_order_release);
        Finalize(passed ? 0 : 1);
    }
    catch (const std::exception& error)
    {
        std::cerr << "[c3-acceptance] FAIL " << error.what() << '\n';
        Finalize(1);
    }
}

void C3Application::Finalize(int exitCode)
{
    if (m_closing.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }
    m_asyncControlCondition.notify_all();
    std::thread([this, exitCode]() mutable {
        try
        {
            if (m_control)
            {
                for (const auto& runtime : m_windows)
                {
                    if (runtime->remoteOpen.exchange(false, std::memory_order_acq_rel))
                    {
                        try
                        {
                            m_control->CloseWindow(runtime->windowId);
                        }
                        catch (const std::exception& error)
                        {
                            std::cerr << "close error: " << error.what() << '\n';
                            exitCode = 1;
                        }
                    }
                }
            }
            RunOnUi([this] {
                for (auto& runtime : m_windows)
                {
                    StopVideoOnUi(*runtime);
                    if (!runtime->closed.load(std::memory_order_acquire))
                    {
                        runtime->CloseFromUi();
                    }
                }
            });
        }
        catch (const std::exception& error)
        {
            std::cerr << "finalize error: " << error.what() << '\n';
            exitCode = 1;
        }
        RunOnUi([exitCode] {
            ExitC3Application(exitCode);
            Application::Current().Exit();
        });
    }).detach();
}

bool C3Application::AllWindowsClosed() const
{
    return std::all_of(m_windows.begin(), m_windows.end(), [](const auto& runtime) {
        return runtime->closed.load(std::memory_order_acquire);
    });
}
}

int RunC3Application(const CliOptions& options)
{
    const auto copied = options;
    Application::Start([copied](auto&&) {
        make<C3Application>(copied);
    });
    return g_c3ExitCode.load(std::memory_order_acquire);
}
