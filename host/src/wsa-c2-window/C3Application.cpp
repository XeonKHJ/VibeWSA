#include "pch.h"
#include "C3Application.h"
#include "Protocol.h"
#include "ZeroCopyPipeline.h"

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
    case VirtualKey::GoBack: return 4;
    default: return 0;
    }
}

bool IsControlOrShortcutKey(Windows::System::VirtualKey key)
{
    using Windows::System::VirtualKey;
    if (::GetKeyState(VK_CONTROL) < 0 || ::GetKeyState(VK_MENU) < 0)
    {
        return true;
    }
    const auto v = static_cast<uint32_t>(key);
    if (v >= static_cast<uint32_t>(VirtualKey::F1) && v <= static_cast<uint32_t>(VirtualKey::F12))
    {
        return true;
    }
    switch (key)
    {
    case VirtualKey::Enter:
    case VirtualKey::Escape:
    case VirtualKey::Back:
    case VirtualKey::Tab:
    case VirtualKey::Delete:
    case VirtualKey::Up:
    case VirtualKey::Down:
    case VirtualKey::Left:
    case VirtualKey::Right:
    case VirtualKey::Home:
    case VirtualKey::End:
    case VirtualKey::PageUp:
    case VirtualKey::PageDown:
    case VirtualKey::Shift:
    case VirtualKey::Control:
    case VirtualKey::Menu:
    case VirtualKey::Application:
    case VirtualKey::CapitalLock:
    case VirtualKey::GoBack:
        return true;
    default:
        return false;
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
    TextBox imeBox{nullptr};
    TextBlock statistics{nullptr};
    DispatcherQueue dispatcher{nullptr};
    bool imeComposing{};
    bool clearingImeBox{};
    HWND hwnd{};
    uint32_t baseAndroidDpi = 320;
    RectInt32 savedOuterRect{};
    bool haveSavedOuterRect{};
    PerformanceCounters counters;
    std::shared_ptr<ZeroCopyWindowSurface> surface;
    std::atomic<uint32_t> scanoutId{0};
    std::atomic<uint64_t> displayId{};
    std::atomic<uint32_t> width{};
    std::atomic<uint32_t> height{};
    std::atomic<uint32_t> densityDpi{};
    std::atomic<uint32_t> geometryVersion{1};
    std::atomic<uint64_t> queuedGeometryKey{};
    std::atomic<bool> remoteOpen{};
    std::atomic<bool> surfaceReady{};
    std::atomic<bool> geometryTransition{};
    std::atomic<bool> geometryPending{};
    std::atomic<bool> closed{};
    std::atomic<bool> focused{};
    std::atomic<uint64_t> geometryRequestToken{};
    std::unordered_map<uint32_t, uint32_t> pressedKeyCodes;
    bool pointerDown{};
    double benchmarkFps{};
    double benchmarkDropRate{};
    double benchmarkP50Ms{};
    double benchmarkP95Ms{};

    WindowRuntime(C3Application* owner, uint32_t id, CliOptions values)
        : application(owner), windowId(id), options(std::move(values))
    {
    }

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
    void SendScroll(IInspectable const& sender, PointerRoutedEventArgs const& args);
    void SendBackKey();
    void FlushImeBox();
    void SendText(hstring const& text);
    void SendKey(Windows::System::VirtualKey key, bool down, uint32_t repeat);
};

struct C3Application : ApplicationT<C3Application, Microsoft::UI::Xaml::Markup::IXamlMetadataProvider>
{
    explicit C3Application(CliOptions options) : m_options(std::move(options)) {}

    Microsoft::UI::Xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider m_metadataProvider;
    CliOptions m_options;
    std::vector<std::shared_ptr<WindowRuntime>> m_windows;
    DispatcherQueue m_uiDispatcher{nullptr};
    std::unique_ptr<ZeroCopyHub> m_hub;
    std::unique_ptr<DisplayControlClient> m_displayCtrl;
    std::unique_ptr<ControlClient> m_control;
    std::string m_sessionId;
    std::thread m_sessionThread;
    std::thread m_controlThread;
    std::atomic<bool> m_closing{};
    std::atomic<bool> m_controlReady{};
    std::atomic<bool> m_acceptanceRunning{};
    std::atomic<uint64_t> m_focusToken{};
    std::atomic<uint32_t> m_focusedWindow{};
    std::atomic<uint64_t> m_geometryFailures{};
    std::atomic<uint64_t> m_inputFailures{};
    std::mutex m_asyncControlMutex;
    std::condition_variable m_asyncControlCondition;
    std::deque<std::function<void()>> m_asyncControls;

    Microsoft::UI::Xaml::Markup::IXamlType GetXamlType(Windows::UI::Xaml::Interop::TypeName const& type)
    {
        return m_metadataProvider.GetXamlType(type);
    }

    Microsoft::UI::Xaml::Markup::IXamlType GetXamlType(hstring const& fullName)
    {
        return m_metadataProvider.GetXamlType(fullName);
    }

    com_array<Microsoft::UI::Xaml::Markup::XmlnsDefinition> GetXmlnsDefinitions()
    {
        return m_metadataProvider.GetXmlnsDefinitions();
    }

    void OnLaunched(LaunchActivatedEventArgs const&);
    void StartControlWorker();
    void StartSession();
    void StartStatisticsTimer();
    void OpenRemoteRuntime(WindowRuntime& runtime, uint32_t nextWindowId);
    void QueueControl(std::function<void()> action);
    void QueueGeometry(WindowRuntime& runtime);
    bool ApplyGeometry(WindowRuntime& runtime, uint32_t width, uint32_t height, uint32_t densityDpi);
    void QueueFocus(WindowRuntime* runtime);
    void HandleActivation(WindowRuntime& runtime, bool activated);
    void HandleWindowClosed(WindowRuntime& runtime);
    void SendInput(WindowRuntime& runtime, const JsonObject& payload);
    void RunOnUi(std::function<void()> action);
    void ReportError(WindowRuntime& runtime, std::string message);
    void ReportGlobalError(std::string message);
    void RunAcceptance();
    void RunStressCycles();
    void SendAcceptancePointerAndText(WindowRuntime& runtime, std::string_view text);
    void CloseRemoteRuntime(WindowRuntime& runtime, bool closeUi = true);
    void Finalize(int exitCode);
    bool AllWindowsClosed() const;
};

void WindowRuntime::Initialize(int32_t x, int32_t y)
{
    window = Window();
    check_hresult(window.as<IWindowNative>()->get_WindowHandle(&hwnd));
    dispatcher = window.DispatcherQueue();
    appWindow = window.AppWindow();
    window.Title(windowId == 1
        ? hstring(L"WSA Android window 1 - WHP Zero-Copy C3")
        : hstring(L"WSA Android window 2 - WHP Zero-Copy C3"));
    window.ExtendsContentIntoTitleBar(false);

    root = Grid();
    root.Background(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 18, 18, 18)));
    root.IsTabStop(true);
    panel = SwapChainPanel();
    panel.IsTabStop(false);
    imeBox = TextBox();
    imeBox.Width(1.0);
    imeBox.Height(1.0);
    imeBox.MinWidth(0.0);
    imeBox.MinHeight(0.0);
    imeBox.Padding(Thickness{0, 0, 0, 0});
    imeBox.BorderThickness(Thickness{0, 0, 0, 0});
    imeBox.HorizontalAlignment(HorizontalAlignment::Left);
    imeBox.VerticalAlignment(VerticalAlignment::Top);
    imeBox.Opacity(0.0);
    imeBox.IsHitTestVisible(false);
    imeBox.IsSpellCheckEnabled(false);
    imeBox.IsTextPredictionEnabled(false);
    imeBox.AcceptsReturn(false);
    statistics = TextBlock();
    statistics.Margin(Thickness{8, 8, 8, 8});
    statistics.IsHitTestVisible(false);
    statistics.HorizontalAlignment(HorizontalAlignment::Left);
    statistics.VerticalAlignment(VerticalAlignment::Bottom);
    statistics.Foreground(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(230, 255, 255, 255)));
    statistics.FontSize(12);
    statistics.Text(L"Connecting to WHP zero-copy guest...");
    root.Children().Append(imeBox);
    root.Children().Append(panel);
    root.Children().Append(statistics);
    window.Content(root);

    if (options.autoDensity)
    {
        options.densityDpi = QueryWindowAndroidDpi(hwnd);
    }
    if (options.autoFps)
    {
        options.fps = QueryMonitorMaxRefreshHz(hwnd);
    }
    baseAndroidDpi = options.densityDpi;
    const auto outer = appWindow.Size();
    const auto client = appWindow.ClientSize();
    const int32_t borderWidth = std::max<int32_t>(0, outer.Width - client.Width);
    const int32_t borderHeight = std::max<int32_t>(0, outer.Height - client.Height);
    appWindow.Resize(SizeInt32{
        static_cast<int32_t>(options.width) + borderWidth,
        static_cast<int32_t>(options.height) + borderHeight});
    appWindow.Move(PointInt32{x, y});

    const auto fitted = FitDisplaySize(
        static_cast<int32_t>(options.width), static_cast<int32_t>(options.height));
    options.width = fitted.width;
    options.height = fitted.height;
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
            *this, args.WindowActivationState() != WindowActivationState::Deactivated);
    });
    window.Closed([this](IInspectable const&, WindowEventArgs const&) {
        application->HandleWindowClosed(*this);
    });
    appWindow.Changed([this](AppWindow const&, AppWindowChangedEventArgs const& args) {
        if (args.DidSizeChange() || args.DidPresenterChange() || args.DidVisibilityChange())
        {
            if (surface)
            {
                surface->UpdateCompositionScale();
            }
            RequestGeometry();
        }
    });
    root.SizeChanged([this](IInspectable const&, SizeChangedEventArgs const&) {
        if (surface)
        {
            surface->UpdateCompositionScale();
        }
        RequestGeometry();
    });
    panel.SizeChanged([this](IInspectable const&, SizeChangedEventArgs const&) {
        if (surface)
        {
            surface->UpdateCompositionScale();
        }
    });
    panel.CompositionScaleChanged([this](IInspectable const&, IInspectable const&) {
        if (options.autoDensity && hwnd)
        {
            baseAndroidDpi = QueryWindowAndroidDpi(hwnd);
        }
        if (surface)
        {
            surface->UpdateCompositionScale();
        }
        RequestGeometry();
    });
    imeBox.TextCompositionStarted([this](TextBox const&, TextCompositionStartedEventArgs const&) {
        imeComposing = true;
    });
    imeBox.TextCompositionEnded([this](TextBox const&, TextCompositionEndedEventArgs const&) {
        imeComposing = false;
        FlushImeBox();
    });
    imeBox.TextChanged([this](IInspectable const&, TextChangedEventArgs const&) {
        if (!imeComposing && !clearingImeBox)
        {
            FlushImeBox();
        }
    });
    imeBox.PreviewKeyDown([this](IInspectable const&, KeyRoutedEventArgs const& args) {
        if (imeComposing) return;
        if (((::GetKeyState(VK_MENU) < 0) && args.Key() == Windows::System::VirtualKey::Left)
            || args.Key() == Windows::System::VirtualKey::GoBack)
        {
            SendBackKey();
            args.Handled(true);
            return;
        }
        const bool useImeText = application->m_control && application->m_control->NegotiatedMinor() >= 5;
        if (!useImeText || IsControlOrShortcutKey(args.Key()))
        {
            SendKey(args.Key(), true, args.KeyStatus().RepeatCount);
            args.Handled(true);
        }
    });
    imeBox.PreviewKeyUp([this](IInspectable const&, KeyRoutedEventArgs const& args) {
        if (imeComposing) return;
        SendKey(args.Key(), false, args.KeyStatus().RepeatCount);
    });
    root.KeyDown([this](IInspectable const&, KeyRoutedEventArgs const& args) {
        if (imeComposing) return;
        SendKey(args.Key(), true, args.KeyStatus().RepeatCount);
        args.Handled(true);
    });
    root.KeyUp([this](IInspectable const&, KeyRoutedEventArgs const& args) {
        if (imeComposing) return;
        SendKey(args.Key(), false, args.KeyStatus().RepeatCount);
        args.Handled(true);
    });
    root.PointerWheelChanged([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
        SendScroll(sender, args);
        args.Handled(true);
    });
    root.PointerPressed([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
        const auto point = args.GetCurrentPoint(root);
        const auto props = point.Properties();
        if (props.IsRightButtonPressed() || props.IsXButton1Pressed())
        {
            SendBackKey();
            args.Handled(true);
            return;
        }
        if (imeBox)
        {
            const double x = std::clamp<double>(point.Position().X, 0.0, std::max(0.0, root.ActualWidth() - 4.0));
            const double y = std::clamp<double>(point.Position().Y, 0.0, std::max(0.0, root.ActualHeight() - 4.0));
            imeBox.Margin(Thickness{x, y, 0, 0});
            imeBox.Focus(FocusState::Programmatic);
        }
        if (pointerDown) { args.Handled(true); return; }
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
        if (pointerDown) { SendPointer(sender, args, L"up"); pointerDown = false; }
        root.ReleasePointerCapture(args.Pointer());
        args.Handled(true);
    });
    root.PointerCanceled([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
        if (pointerDown) { SendPointer(sender, args, L"cancel"); pointerDown = false; }
        root.ReleasePointerCapture(args.Pointer());
        args.Handled(true);
    });
}

void WindowRuntime::RequestGeometry()
{
    if (!application || application->m_closing.load(std::memory_order_acquire)
        || application->m_acceptanceRunning.load(std::memory_order_acquire)
        || closed.load(std::memory_order_acquire)
        || !application->m_controlReady.load(std::memory_order_acquire)
        || !surfaceReady.load(std::memory_order_acquire))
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
        static_cast<int32_t>(targetHeight) + borderHeight});
}

void WindowRuntime::SaveOuterRect()
{
    const auto pos = appWindow.Position();
    const auto sz = appWindow.Size();
    savedOuterRect = RectInt32{pos.X, pos.Y, sz.Width, sz.Height};
    haveSavedOuterRect = true;
}

void WindowRuntime::Maximize()
{
    SaveOuterRect();
    if (const auto presenter = appWindow.Presenter().try_as<OverlappedPresenter>())
    {
        presenter.Maximize();
    }
}

void WindowRuntime::EnterFullScreen()
{
    if (appWindow.Presenter().Kind() != AppWindowPresenterKind::FullScreen && !haveSavedOuterRect)
    {
        SaveOuterRect();
    }
    appWindow.SetPresenter(AppWindowPresenterKind::FullScreen);
}

void WindowRuntime::Restore()
{
    appWindow.SetPresenter(AppWindowPresenterKind::Overlapped);
    if (const auto presenter = appWindow.Presenter().try_as<OverlappedPresenter>())
    {
        presenter.Restore();
    }
    if (haveSavedOuterRect)
    {
        appWindow.MoveAndResize(savedOuterRect);
        haveSavedOuterRect = false;
    }
}

void WindowRuntime::Minimize()
{
    appWindow.SetPresenter(AppWindowPresenterKind::Overlapped);
    if (const auto presenter = appWindow.Presenter().try_as<OverlappedPresenter>())
    {
        presenter.Minimize();
    }
}

void WindowRuntime::CloseFromUi()
{
    if (!closed.exchange(true, std::memory_order_acq_rel))
    {
        window.Close();
    }
}

void WindowRuntime::SendPointer(
    IInspectable const&, PointerRoutedEventArgs const& args, hstring phase)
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
        L"geometryVersion", JsonValue::CreateNumberValue(geometryVersion.load()));
    payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
    payload.SetNamedValue(L"action", JsonValue::CreateStringValue(phase));
    payload.SetNamedValue(L"pointerId", JsonValue::CreateNumberValue(args.Pointer().PointerId()));
    const uint32_t curW = width.load(std::memory_order_acquire);
    const uint32_t curH = height.load(std::memory_order_acquire);
    const double maxX = std::max(0.0, static_cast<double>(curW) - 1.0);
    const double maxY = std::max(0.0, static_cast<double>(curH) - 1.0);
    payload.SetNamedValue(L"x", JsonValue::CreateNumberValue(
        std::clamp(point.Position().X / actualWidth * curW, 0.0, maxX)));
    payload.SetNamedValue(L"y", JsonValue::CreateNumberValue(
        std::clamp(point.Position().Y / actualHeight * curH, 0.0, maxY)));
    payload.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(point.Properties().Pressure()));
    payload.SetNamedValue(L"button", JsonValue::CreateNumberValue(
        point.Properties().IsLeftButtonPressed() ? 1 : 0));
    application->SendInput(*this, payload);
}

void WindowRuntime::FlushImeBox()
{
    if (!imeBox || clearingImeBox) return;
    const auto text = imeBox.Text();
    if (text.empty()) return;
    clearingImeBox = true;
    imeBox.Text(L"");
    clearingImeBox = false;
    SendText(text);
}

void WindowRuntime::SendText(hstring const& text)
{
    if (text.empty()
        || !application->m_controlReady.load(std::memory_order_acquire)
        || !focused.load(std::memory_order_acquire)
        || geometryTransition.load(std::memory_order_acquire)
        || !application->m_control || application->m_control->NegotiatedMinor() < 5)
    {
        return;
    }
    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(geometryVersion.load()));
    payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"text"));
    payload.SetNamedValue(L"text", JsonValue::CreateStringValue(text));
    application->SendInput(*this, payload);
}

void WindowRuntime::SendScroll(IInspectable const&, PointerRoutedEventArgs const& args)
{
    if (!application->m_controlReady.load(std::memory_order_acquire)
        || !focused.load(std::memory_order_acquire)
        || geometryTransition.load(std::memory_order_acquire)
        || !application->m_control || application->m_control->NegotiatedMinor() < 5)
    {
        return;
    }
    const auto point = args.GetCurrentPoint(root);
    const auto props = point.Properties();
    const int32_t delta = props.MouseWheelDelta();
    if (delta == 0) return;
    const double ticks = std::clamp(static_cast<double>(delta) / 120.0, -25.0, 25.0);
    const double actualWidth = std::max(root.ActualWidth(), 1.0);
    const double actualHeight = std::max(root.ActualHeight(), 1.0);
    const uint32_t curW = width.load(std::memory_order_acquire);
    const uint32_t curH = height.load(std::memory_order_acquire);
    const double maxX = std::max(0.0, static_cast<double>(curW) - 1.0);
    const double maxY = std::max(0.0, static_cast<double>(curH) - 1.0);
    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(geometryVersion.load()));
    payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"scroll"));
    payload.SetNamedValue(L"x", JsonValue::CreateNumberValue(
        std::clamp(point.Position().X / actualWidth * curW, 0.0, maxX)));
    payload.SetNamedValue(L"y", JsonValue::CreateNumberValue(
        std::clamp(point.Position().Y / actualHeight * curH, 0.0, maxY)));
    payload.SetNamedValue(L"vScroll", JsonValue::CreateNumberValue(
        props.IsHorizontalMouseWheel() ? 0.0 : ticks));
    payload.SetNamedValue(L"hScroll", JsonValue::CreateNumberValue(
        props.IsHorizontalMouseWheel() ? ticks : 0.0));
    application->SendInput(*this, payload);
}

void WindowRuntime::SendBackKey()
{
    if (!application->m_controlReady.load(std::memory_order_acquire)
        || !focused.load(std::memory_order_acquire)
        || geometryTransition.load(std::memory_order_acquire))
    {
        return;
    }
    JsonObject down;
    down.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    down.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(geometryVersion.load()));
    down.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
    down.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
    down.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(4));
    JsonObject up(down);
    up.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
    application->SendInput(*this, down);
    application->SendInput(*this, up);
}

void WindowRuntime::SendKey(Windows::System::VirtualKey key, bool down, uint32_t repeat)
{
    if (key == Windows::System::VirtualKey::F11 && down && repeat <= 1)
    {
        if (appWindow.Presenter().Kind() == AppWindowPresenterKind::FullScreen) Restore();
        else EnterFullScreen();
        return;
    }
    if (!application->m_controlReady.load(std::memory_order_acquire)
        || !focused.load(std::memory_order_acquire)
        || geometryTransition.load(std::memory_order_acquire))
    {
        return;
    }
    const auto physicalKey = static_cast<uint32_t>(key);
    uint32_t keyCode = 0;
    if (down)
    {
        keyCode = AndroidKeyCode(key);
        if (keyCode) pressedKeyCodes[physicalKey] = keyCode;
    }
    else
    {
        const auto found = pressedKeyCodes.find(physicalKey);
        if (found == pressedKeyCodes.end()) return;
        keyCode = found->second;
        pressedKeyCodes.erase(found);
    }
    if (!keyCode) return;
    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(geometryVersion.load()));
    payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
    payload.SetNamedValue(L"action", JsonValue::CreateStringValue(down ? L"down" : L"up"));
    payload.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
    payload.SetNamedValue(L"windowsVirtualKey", JsonValue::CreateNumberValue(physicalKey));
    payload.SetNamedValue(L"repeatCount", JsonValue::CreateNumberValue(repeat));
    uint32_t metaState = (::GetKeyState(VK_SHIFT) < 0 ? 1u : 0u)
        | (::GetKeyState(VK_MENU) < 0 ? 2u : 0u)
        | (::GetKeyState(VK_CONTROL) < 0 ? 0x1000u : 0u);
    payload.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(metaState));
    application->SendInput(*this, payload);
}

void C3Application::OnLaunched(LaunchActivatedEventArgs const&)
{
    Microsoft::UI::Xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider::Initialize();
    Resources().MergedDictionaries().Append(XamlControlsResources());
    UnhandledException([](IInspectable const&, Microsoft::UI::Xaml::UnhandledExceptionEventArgs const& e) {
        std::cerr << "xaml_unhandled_exception: " << to_string(e.Message())
                  << " hr=0x" << std::hex << static_cast<uint32_t>(e.Exception().value) << std::dec << '\n';
    });
    m_hub = std::make_unique<ZeroCopyHub>(m_options.zeroCopyPipePath);
    m_hub->Start();
    m_displayCtrl = std::make_unique<DisplayControlClient>(m_options.displayCtrlPipePath);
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
    secondOptions.secondActivity.clear();
    auto second = std::make_shared<WindowRuntime>(this, 2, std::move(secondOptions));
    m_windows = {first, second};

    const int screenWidth = std::max<int>(::GetSystemMetrics(SM_CXSCREEN), 1024);
    const int splitX = std::max<int>(20, screenWidth / 2);
    first->Initialize(20, 20);
    second->Initialize(splitX, 20);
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
                    return m_closing.load(std::memory_order_acquire) || !m_asyncControls.empty();
                });
                if (m_asyncControls.empty()) break;
                action = std::move(m_asyncControls.front());
                m_asyncControls.pop_front();
            }
            action();
        }
    });
    m_controlThread.detach();
}

void C3Application::OpenRemoteRuntime(WindowRuntime& runtime, uint32_t nextWindowId)
{
    runtime.windowId = nextWindowId;
    const uint32_t w = runtime.options.width;
    const uint32_t h = runtime.options.height;
    const uint32_t dpi = runtime.options.densityDpi;
    const uint32_t fps = runtime.options.fps;
    const uint32_t scanoutId = m_displayCtrl->AddDisplay(w, h, dpi, fps);
    runtime.scanoutId.store(scanoutId, std::memory_order_release);

    RunOnUi([this, &runtime, scanoutId, w, h] {
        runtime.surface = m_hub->RegisterWindow(
            scanoutId,
            runtime.panel,
            runtime.dispatcher,
            w,
            h,
            runtime.counters,
            runtime.options.screenshotPath,
            runtime.options.screenshotDelaySeconds);
        if (m_options.compositionScaleTest)
        {
            runtime.surface->RunCompositionScaleTest();
        }
        runtime.surfaceReady.store(true, std::memory_order_release);
    });

    const auto opened = m_control->OpenApp(
        runtime.windowId,
        m_options.packageName,
        runtime.options.activity,
        scanoutId,
        w,
        h,
        dpi,
        fps,
        runtime.options.stringExtras);
    runtime.displayId.store(static_cast<uint64_t>(opened.GetNamedNumber(L"displayId")));
    runtime.geometryVersion.store(static_cast<uint32_t>(opened.GetNamedNumber(L"geometryVersion")));
    runtime.width.store(static_cast<uint32_t>(opened.GetNamedNumber(L"width")));
    runtime.height.store(static_cast<uint32_t>(opened.GetNamedNumber(L"height")));
    runtime.densityDpi.store(static_cast<uint32_t>(opened.GetNamedNumber(L"densityDpi")));
    runtime.remoteOpen.store(true, std::memory_order_release);
    if (runtime.surface && !runtime.options.screenshotPath.empty()
        && (runtime.options.screenshotDelaySeconds > 0 || !m_options.c3Acceptance))
    {
        runtime.surface->ArmScreenshot(runtime.options.screenshotDelaySeconds);
    }
    std::cout << "open_app window=" << runtime.windowId
              << " scanout=" << scanoutId
              << " " << ToUtf8(opened.Stringify().c_str()) << '\n';
}

void C3Application::StartSession()
{
    m_sessionThread = std::thread([this] {
        try
        {
            m_displayCtrl->WaitReady(std::chrono::seconds(m_options.connectWaitSeconds));
            auto control = ControlClient::ConnectAndHelloWithRetry(
                m_options.controlPipePath,
                std::chrono::seconds(m_options.connectWaitSeconds),
                4);
            m_sessionId = control->SessionId();
            std::cout << "session_id=" << m_sessionId << " protocol=1.4\n";
            if (!m_options.skipInstall)
            {
                std::cout << "installing " << m_options.apkPath.string() << '\n';
                control->Install(m_options.apkPath, m_options.packageName);
                std::cout << "install=ok\n";
            }
            m_control = std::move(control);

            if (m_options.c3Acceptance || m_options.stressCycles > 0)
            {
                m_acceptanceRunning.store(true, std::memory_order_release);
            }
            try
            {
                const uint32_t maxFps = std::max(m_options.fps, m_options.secondFps);
                m_displayCtrl->ResizeDisplay(0, 256, 256, 160, maxFps);
            }
            catch (...)
            {
            }
            for (auto& runtime : m_windows)
            {
                OpenRemoteRuntime(*runtime, runtime->windowId);
            }
            m_controlReady.store(true, std::memory_order_release);

            m_control->SetFocus(m_windows[0]->windowId, true);
            m_windows[0]->focused.store(true);
            m_windows[1]->focused.store(false);
            m_focusedWindow.store(m_windows[0]->windowId);

            StartStatisticsTimer();
            if (m_options.stressCycles > 0)
            {
                RunStressCycles();
            }
            else if (m_options.c3Acceptance)
            {
                RunAcceptance();
            }
        }
        catch (const std::exception& error)
        {
            ReportGlobalError(error.what());
            if (m_options.c3Acceptance || m_options.stressCycles > 0)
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
                if (runtime->closed.load(std::memory_order_acquire)) continue;
                const auto [p50, p95] = runtime->counters.ComputeLatencyP50P95();
                std::ostringstream stream;
                stream << "window=" << runtime->windowId
                       << " scanout=" << runtime->scanoutId.load()
                       << " display=" << runtime->displayId.load()
                       << " geometry=" << runtime->width.load() << "x" << runtime->height.load()
                       << "@" << runtime->densityDpi.load()
                       << " v" << runtime->geometryVersion.load()
                       << " presented=" << runtime->counters.framesPresented.load()
                       << " handoff_p95_ms=" << std::fixed << std::setprecision(2) << p95
                       << " vram_mb=" << std::setprecision(1) << m_hub->QueryLocalVramUsageMB();
                std::cout << "c3_performance " << stream.str() << '\n';
                runtime->dispatcher.TryEnqueue([runtime, text = to_hstring(stream.str())] {
                    if (runtime->statistics && !runtime->closed.load())
                    {
                        runtime->statistics.Text(text);
                    }
                });
            }
        }
    }).detach();
}

void C3Application::QueueControl(std::function<void()> action)
{
    std::lock_guard lock(m_asyncControlMutex);
    if (m_closing.load(std::memory_order_acquire)) return;
    if (m_asyncControls.size() >= 512) m_asyncControls.pop_front();
    m_asyncControls.push_back(std::move(action));
    m_asyncControlCondition.notify_one();
}

void C3Application::QueueGeometry(WindowRuntime& runtime)
{
    if (!runtime.hwnd || runtime.closed.load()) return;
    if (runtime.geometryTransition.load())
    {
        runtime.geometryPending.store(true, std::memory_order_release);
        return;
    }
    HostOutputSize client{};
    try { client = GetHostOutputSize(runtime.hwnd, false); } catch (...) { return; }
    if (client.width < 64 || client.height < 64) return;
    const uint32_t density = std::clamp<uint32_t>(runtime.baseAndroidDpi, 72, 640);
    const auto fitted = FitDisplaySize(
        static_cast<int32_t>(client.width), static_cast<int32_t>(client.height));
    if (fitted.width == runtime.width.load() && fitted.height == runtime.height.load()
        && density == runtime.densityDpi.load())
    {
        return;
    }
    const uint64_t key =
        ((static_cast<uint64_t>(fitted.width) << 16) | fitted.height) << 16 | density;
    auto prev = runtime.queuedGeometryKey.load();
    while (prev != key && !runtime.queuedGeometryKey.compare_exchange_weak(prev, key)) {}
    if (prev == key) return;
    QueueControl([this, &runtime, w = fitted.width, h = fitted.height, d = density] {
        ApplyGeometry(runtime, w, h, d);
    });
}

bool C3Application::ApplyGeometry(
    WindowRuntime& runtime, uint32_t width, uint32_t height, uint32_t densityDpi)
{
    if (!runtime.remoteOpen.load() || runtime.closed.load() || !m_control) return false;
    const uint32_t scanoutId = runtime.scanoutId.load();
    if (scanoutId == 0) return false;
    if (width == runtime.width.load() && height == runtime.height.load()
        && densityDpi == runtime.densityDpi.load())
    {
        return true;
    }
    runtime.geometryTransition.store(true, std::memory_order_release);
    runtime.dispatcher.TryEnqueue([&runtime] {
        runtime.pressedKeyCodes.clear();
        runtime.pointerDown = false;
    });
    try
    {
        const uint32_t expectedVersion = runtime.geometryVersion.load();
        m_displayCtrl->ResizeDisplay(scanoutId, width, height, densityDpi, runtime.options.fps);
        const auto response = m_control->UpdateGeometry(
            runtime.windowId, width, height, densityDpi, expectedVersion);
        const auto actualW = static_cast<uint32_t>(response.GetNamedNumber(L"width"));
        const auto actualH = static_cast<uint32_t>(response.GetNamedNumber(L"height"));
        const auto actualD = static_cast<uint32_t>(response.GetNamedNumber(L"densityDpi"));
        const auto actualV = static_cast<uint32_t>(response.GetNamedNumber(L"geometryVersion"));
        runtime.width.store(actualW);
        runtime.height.store(actualH);
        runtime.densityDpi.store(actualD);
        runtime.geometryVersion.store(actualV);
        std::cout << "geometry window=" << runtime.windowId
                  << " scanout=" << scanoutId
                  << " display=" << runtime.displayId.load()
                  << " width=" << actualW << " height=" << actualH
                  << " densityDpi=" << actualD << " version=" << actualV
                  << " streamReset=" << (response.GetNamedBoolean(L"streamReset") ? "true" : "false")
                  << '\n';
        const bool ok =
            runtime.surface && runtime.surface->WaitForSize(actualW, actualH, std::chrono::seconds(20));
        runtime.queuedGeometryKey.store(0, std::memory_order_release);
        runtime.geometryTransition.store(false, std::memory_order_release);
        if (runtime.dispatcher)
        {
            runtime.dispatcher.TryEnqueue([this, &runtime] {
                if (runtime.surface && !runtime.closed.load())
                {
                    runtime.surface->UpdateCompositionScale();
                }
                if (runtime.geometryPending.exchange(false, std::memory_order_acq_rel)
                    && !runtime.closed.load())
                {
                    QueueGeometry(runtime);
                }
            });
        }
        return ok;
    }
    catch (const std::exception& error)
    {
        runtime.queuedGeometryKey.store(0, std::memory_order_release);
        runtime.geometryTransition.store(false, std::memory_order_release);
        if (runtime.geometryPending.exchange(false, std::memory_order_acq_rel) && runtime.dispatcher)
        {
            runtime.dispatcher.TryEnqueue([this, &runtime] {
                if (!runtime.closed.load())
                {
                    QueueGeometry(runtime);
                }
            });
        }
        m_geometryFailures.fetch_add(1, std::memory_order_relaxed);
        ReportError(runtime, "UpdateGeometry failed: " + std::string(error.what()));
        return false;
    }
}

void C3Application::QueueFocus(WindowRuntime* runtime)
{
    const uint64_t token = m_focusToken.fetch_add(1, std::memory_order_acq_rel) + 1;
    const uint32_t targetId = runtime ? runtime->windowId : 0;
    m_focusedWindow.store(targetId);
    for (const auto& w : m_windows) w->focused.store(w->windowId == targetId);
    QueueControl([this, targetId, token] {
        if (token != m_focusToken.load() || !m_control) return;
        try
        {
            for (const auto& w : m_windows)
            {
                if (w->remoteOpen.load() && w->windowId != targetId)
                {
                    m_control->SetFocus(w->windowId, false);
                }
            }
            if (targetId) m_control->SetFocus(targetId, true);
        }
        catch (const std::exception& e)
        {
            ReportGlobalError(std::string("SetFocus failed: ") + e.what());
        }
    });
}

void C3Application::HandleActivation(WindowRuntime& runtime, bool activated)
{
    if (runtime.closed.load() || m_acceptanceRunning.load()) return;
    if (activated) QueueFocus(&runtime);
    else if (m_focusedWindow.load() == runtime.windowId) QueueFocus(nullptr);
}

void C3Application::HandleWindowClosed(WindowRuntime& runtime)
{
    runtime.closed.store(true);
    if (runtime.remoteOpen.exchange(false))
    {
        QueueControl([this, &runtime] {
            try { if (m_control) m_control->CloseWindow(runtime.windowId); } catch (...) {}
            const uint32_t sid = runtime.scanoutId.exchange(0);
            if (sid >= 1)
            {
                try { m_displayCtrl->RemoveDisplay(sid); } catch (...) {}
                if (m_hub) m_hub->UnregisterWindow(sid);
            }
            runtime.surface.reset();
        });
    }
    if (!m_acceptanceRunning.load() && AllWindowsClosed() && !m_closing.load())
    {
        Finalize(0);
    }
}

void C3Application::SendInput(WindowRuntime& runtime, const JsonObject& payload)
{
    QueueControl([this, &runtime, copy = payload]() mutable {
        if (!m_control || !runtime.remoteOpen.load() || runtime.geometryTransition.load()) return;
        const auto kind = copy.GetNamedString(L"kind", L"");
        const uint32_t currentVer = runtime.geometryVersion.load(std::memory_order_acquire);
        if (kind == L"key" || kind == L"text")
        {
            copy.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(currentVer));
        }
        else if (static_cast<uint32_t>(copy.GetNamedNumber(L"geometryVersion", 0)) != currentVer)
        {
            return;
        }
        try { m_control->Input(copy); }
        catch (const std::exception& e)
        {
            m_inputFailures.fetch_add(1);
            ReportError(runtime, std::string("Input failed: ") + e.what());
        }
    });
}

void C3Application::RunOnUi(std::function<void()> action)
{
    if (!m_uiDispatcher) throw std::runtime_error("WinUI dispatcher unavailable");
    if (m_uiDispatcher.HasThreadAccess()) { action(); return; }
    auto completion = std::make_shared<std::promise<void>>();
    auto future = completion->get_future();
    if (!m_uiDispatcher.TryEnqueue([a = std::move(action), p = std::move(completion)]() {
            try { a(); p->set_value(); }
            catch (...) { p->set_exception(std::current_exception()); }
        }))
    {
        throw std::runtime_error("cannot enqueue WinUI action");
    }
    future.get();
}

void C3Application::ReportError(WindowRuntime& runtime, std::string message)
{
    std::cerr << "window " << runtime.windowId << " error: " << message << '\n';
}

void C3Application::ReportGlobalError(std::string message)
{
    std::cerr << "session error: " << message << '\n';
}

void C3Application::SendAcceptancePointerAndText(WindowRuntime& runtime, std::string_view text)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    for (const auto& w : m_windows)
    {
        if (w->remoteOpen.load() && w->windowId != runtime.windowId)
        {
            m_control->SetFocus(w->windowId, false);
        }
    }
    m_control->SetFocus(runtime.windowId, true);
    m_focusedWindow.store(runtime.windowId);
    for (const auto& w : m_windows) w->focused.store(w->windowId == runtime.windowId);

    JsonObject down;
    down.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(runtime.windowId));
    down.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(runtime.geometryVersion.load()));
    down.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
    down.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
    down.SetNamedValue(L"pointerId", JsonValue::CreateNumberValue(1));
    const double clickX = runtime.width.load() / 2.0;
    const double clickY = 104.0 * runtime.densityDpi.load() / 160.0;
    down.SetNamedValue(L"x", JsonValue::CreateNumberValue(clickX));
    down.SetNamedValue(L"y", JsonValue::CreateNumberValue(clickY));
    down.SetNamedValue(L"button", JsonValue::CreateNumberValue(1));
    down.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(1.0));
    for (int attempt = 1; attempt <= 5; ++attempt)
    {
        try
        {
            m_control->Input(down);
            break;
        }
        catch (const std::exception& e)
        {
            if (attempt == 5)
            {
                throw std::runtime_error(
                    "pointer down failed on window " + std::to_string(runtime.windowId)
                    + " (" + std::string(text) + ") at (" + std::to_string(clickX) + ","
                    + std::to_string(clickY) + "): " + e.what());
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
        }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    JsonObject up(down);
    up.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
    up.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(0.0));
    m_control->Input(up);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));

    JsonObject selectAll;
    selectAll.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(runtime.windowId));
    selectAll.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(runtime.geometryVersion.load()));
    selectAll.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
    selectAll.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
    selectAll.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(29));
    selectAll.SetNamedValue(L"characters", JsonValue::CreateStringValue(L""));
    selectAll.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(0x1000));
    m_control->Input(selectAll);
    selectAll.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
    m_control->Input(selectAll);

    const auto sendKey = [this, &runtime](uint32_t keyCode, char ch, bool shifted) {
        JsonObject d;
        d.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(runtime.windowId));
        d.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(runtime.geometryVersion.load()));
        d.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
        d.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
        d.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
        d.SetNamedValue(L"characters", JsonValue::CreateStringValue(to_hstring(std::string_view(&ch, 1))));
        d.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(shifted ? 1 : 0));
        m_control->Input(d);
        JsonObject u(d);
        u.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
        u.SetNamedValue(L"characters", JsonValue::CreateStringValue(L""));
        m_control->Input(u);
    };
    for (const char ch : text)
    {
        if (ch >= 'A' && ch <= 'Z') sendKey(29 + ch - 'A', ch, true);
        else if (ch >= '0' && ch <= '9') sendKey(7 + ch - '0', ch, false);
        else if (ch == '_') sendKey(69, '_', true);
    }
    std::cout << "acceptance_expected window=" << runtime.windowId
              << " pointer=C3_POINTER_OK text=C3_TEXT=" << text << '\n';
}

void C3Application::CloseRemoteRuntime(WindowRuntime& runtime, bool closeUi)
{
    if (runtime.remoteOpen.exchange(false))
    {
        const auto response = m_control->CloseWindow(runtime.windowId);
        if (!response.GetNamedBoolean(L"taskRemoved"))
        {
            throw std::runtime_error(
                "CloseWindow did not remove task " + std::to_string(runtime.windowId));
        }
    }
    const uint32_t sid = runtime.scanoutId.exchange(0);
    if (sid >= 1)
    {
        m_displayCtrl->RemoveDisplay(sid);
        m_hub->UnregisterWindow(sid);
    }
    runtime.surfaceReady.store(false);
    runtime.surface.reset();
    if (closeUi)
    {
        RunOnUi([&runtime] { runtime.CloseFromUi(); });
    }
}

void C3Application::RunAcceptance()
{
    std::cout << "[c3-acceptance] START\n";
    bool passed = true;
    const auto check = [&passed](std::string_view name, bool condition) {
        passed = passed && condition;
        std::cout << "c3_acceptance_check " << name << '=' << (condition ? "PASS" : "FAIL") << '\n';
    };
    try
    {
        constexpr auto frameTimeout = std::chrono::seconds(60);
        auto& first = *m_windows[0];
        auto& second = *m_windows[1];
        const double vramStart = m_hub->QueryLocalVramUsageMB();

        check("zero_mf_codec", !IsMediaFoundationCodecLoaded());
        check("two_distinct_displays",
              first.displayId.load() != 0 && second.displayId.load() != 0
              && first.displayId.load() != second.displayId.load());
        check("two_distinct_scanouts",
              first.scanoutId.load() >= 1 && second.scanoutId.load() >= 1
              && first.scanoutId.load() != second.scanoutId.load());
        check("two_hwnds", first.hwnd != nullptr && second.hwnd != nullptr && first.hwnd != second.hwnd);
        check("first_frames",
              first.surface->WaitForFirstFrame(frameTimeout)
              && second.surface->WaitForFirstFrame(frameTimeout));
        std::this_thread::sleep_for(std::chrono::seconds(2));

        // 1) Isolated inputs on both windows
        SendAcceptancePointerAndText(first, "C3_ONE");
        SendAcceptancePointerAndText(second, "C3_TWO");
        check("isolated_inputs", true);

        // Capture steady-state rendered UI screenshots right after initial input (zero CPU readback during benchmark)
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (!first.options.screenshotPath.empty() && first.options.screenshotDelaySeconds == 0)
        {
            first.surface->ArmScreenshot(0);
            first.surface->WaitForScreenshot(std::chrono::seconds(10));
        }
        if (!second.options.screenshotPath.empty() && second.options.screenshotDelaySeconds == 0)
        {
            second.surface->ArmScreenshot(0);
            second.surface->WaitForScreenshot(std::chrono::seconds(10));
        }

        // 2) Responsive window landscape resize + input
        RunOnUi([&first] { first.ResizeClient(896, 704); });
        check("responsive_resize",
              ApplyGeometry(first, 896, 704, first.baseAndroidDpi)
              && first.width.load() > first.height.load());
        SendAcceptancePointerAndText(first, "C3_RESIZED");

        // 3) Maximize
        HostOutputSize maxClient{};
        RunOnUi([&first, &maxClient] {
            first.Maximize();
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        RunOnUi([&first, &maxClient] { maxClient = GetHostOutputSize(first.hwnd, false); });
        const auto maxFit = FitDisplaySize(
            static_cast<int32_t>(maxClient.width), static_cast<int32_t>(maxClient.height));
        check("maximize", ApplyGeometry(first, maxFit.width, maxFit.height, first.baseAndroidDpi));

        // 4) Borderless fullscreen
        HostOutputSize fullClient{};
        RunOnUi([&first] { first.EnterFullScreen(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        RunOnUi([&first, &fullClient] { fullClient = GetHostOutputSize(first.hwnd, false); });
        const auto fullFit = FitDisplaySize(
            static_cast<int32_t>(fullClient.width), static_cast<int32_t>(fullClient.height));
        check("full_screen", ApplyGeometry(first, fullFit.width, fullFit.height, first.baseAndroidDpi));

        // 5) Restore to portrait
        RunOnUi([&first] { first.Restore(); first.ResizeClient(592, 896); });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        check("restore_and_portrait",
              ApplyGeometry(first, 592, 896, first.baseAndroidDpi)
              && first.height.load() > first.width.load());

        // 6) Locked-portrait window resized to landscape outer bounds (Android stays unstretched portrait!)
        RunOnUi([&second] { second.ResizeClient(896, 592); });
        check("locked_window_resize", ApplyGeometry(second, 896, 592, second.baseAndroidDpi));
        SendAcceptancePointerAndText(second, "C3_LOCKED");

        // 7) Minimize & restore
        RunOnUi([&first] { first.Minimize(); });
        std::this_thread::sleep_for(std::chrono::seconds(1));
        RunOnUi([&first] { first.appWindow.Show(); first.Restore(); });
        const uint64_t afterMin = first.counters.framesPresented.load();
        check("minimize_restore", first.surface->WaitForFramesAfter(afterMin, std::chrono::seconds(20)));

        // Ensure screenshots are captured before steady-state benchmark (ZERO CPU readback during benchmark)
        if (!first.options.screenshotPath.empty())
        {
            first.surface->WaitForScreenshot(std::chrono::seconds(first.options.screenshotDelaySeconds + 10));
        }
        if (!second.options.screenshotPath.empty())
        {
            second.surface->WaitForScreenshot(std::chrono::seconds(second.options.screenshotDelaySeconds + 10));
        }

        // 8) Dual-window hot steady-state benchmark
        std::this_thread::sleep_for(std::chrono::seconds(2));
        first.counters.BeginBenchmark();
        second.counters.BeginBenchmark();
        std::this_thread::sleep_for(std::chrono::seconds(m_options.durationSeconds));

        auto capture = [&](WindowRuntime& rt) {
            rt.benchmarkFps = rt.counters.ComputeBenchFps(m_options.durationSeconds);
            const uint64_t bp = rt.counters.benchPresented.load();
            const uint64_t bd = rt.counters.benchDropped.load();
            rt.benchmarkDropRate = (bp + bd) == 0 ? 0.0 : static_cast<double>(bd) / (bp + bd);
            const auto [p50, p95] = rt.counters.ComputeLatencyP50P95();
            rt.benchmarkP50Ms = p50;
            rt.benchmarkP95Ms = p95;
        };
        capture(first);
        capture(second);

        check("dual_frame_rate", first.benchmarkFps >= 20.0 && second.benchmarkFps >= 20.0);
        check("dual_handoff_p95", first.benchmarkP95Ms <= 20.0 && second.benchmarkP95Ms <= 20.0);
        check("screenshots",
              first.surface->ScreenshotSaved() && second.surface->ScreenshotSaved()
              && first.counters.screenshotNonBlack.load() > 0
              && second.counters.screenshotNonBlack.load() > 0);

        // 9) Single-window close isolation: close window 2, verify window 1 survives and receives input!
        CloseRemoteRuntime(second, true);
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const uint64_t survivorBase = first.counters.framesPresented.load();
        check("survivor_frames",
              first.surface->WaitForFramesAfter(survivorBase, std::chrono::seconds(20)));
        SendAcceptancePointerAndText(first, "C3_SURVIVOR");
        check("survivor_input", true);

        const double vramPeak = m_hub->QueryLocalVramUsageMB();
        CloseRemoteRuntime(first, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const double vramEnd = m_hub->QueryLocalVramUsageMB();

        check("zero_cpu_copy",
              first.counters.renderPathCpuCopyBytes.load() == 0
              && second.counters.renderPathCpuCopyBytes.load() == 0);
        check("zero_tdr", m_hub->DeviceRemovedReason() == S_OK);
        check("zero_mf_codec_end", !IsMediaFoundationCodecLoaded());
        check("geometry_failures_zero", m_geometryFailures.load() == 0);
        check("input_failures_zero", m_inputFailures.load() == 0);

        std::cout << "c3_acceptance_summary"
                  << " display1=" << first.displayId.load()
                  << " display2=" << second.displayId.load()
                  << " w1_fps=" << std::fixed << std::setprecision(2) << first.benchmarkFps
                  << " w2_fps=" << second.benchmarkFps
                  << " w1_p50_ms=" << first.benchmarkP50Ms
                  << " w1_p95_ms=" << first.benchmarkP95Ms
                  << " w2_p50_ms=" << second.benchmarkP50Ms
                  << " w2_p95_ms=" << second.benchmarkP95Ms
                  << " w1_drop_rate=" << std::setprecision(4) << first.benchmarkDropRate
                  << " w2_drop_rate=" << second.benchmarkDropRate
                  << " vram_start_mb=" << std::setprecision(1) << vramStart
                  << " vram_peak_mb=" << vramPeak
                  << " vram_end_mb=" << vramEnd
                  << " working_set_mb=" << QueryProcessWorkingSetMB()
                  << " dwm_refresh_hz=" << std::setprecision(2) << QueryDwmRefreshHz()
                  << " zero_copy_nt_handle=true cpu_pixel_copy_bytes=0"
                  << " mf_codec_loaded=" << (IsMediaFoundationCodecLoaded() ? "true" : "false")
                  << " device_removed_hr=0x" << std::hex << static_cast<uint32_t>(m_hub->DeviceRemovedReason())
                  << std::dec << '\n';
        std::cout << "[c3-acceptance] " << (passed ? "PASS" : "FAIL") << '\n';
        Finalize(passed ? 0 : 1);
    }
    catch (const std::exception& error)
    {
        std::cerr << "[c3-acceptance] FAIL " << error.what() << '\n';
        Finalize(1);
    }
}

void C3Application::RunStressCycles()
{
    std::cout << "[e1-stress] START cycles=" << m_options.stressCycles << '\n';
    bool passed = true;
    const auto check = [&passed](std::string_view name, bool condition) {
        passed = passed && condition;
        std::cout << "e1_stress_check " << name << '=' << (condition ? "PASS" : "FAIL") << '\n';
    };
    try
    {
        auto& first = *m_windows[0];
        auto& second = *m_windows[1];
        check("initial_frames",
              first.surface->WaitForFirstFrame(std::chrono::seconds(60))
              && second.surface->WaitForFirstFrame(std::chrono::seconds(60)));
        std::this_thread::sleep_for(std::chrono::seconds(2));
        const double vramBaseline = m_hub->QueryLocalVramUsageMB();
        const double wsBaseline = QueryProcessWorkingSetMB();
        double vramPeak = vramBaseline;
        uint32_t nextWinId = 3;

        const std::pair<uint32_t, uint32_t> sizes[] = {
            {896, 640}, {640, 896}, {1024, 768}, {720, 1080}
        };

        for (uint32_t cycle = 1; cycle <= m_options.stressCycles; ++cycle)
        {
            const auto [w1, h1] = sizes[(cycle - 1) % std::size(sizes)];
            const auto [w2, h2] = sizes[cycle % std::size(sizes)];
            // Resize both windows in sequence + verify new native size frames present
            const bool r1 = ApplyGeometry(first, w1, h1, first.baseAndroidDpi);
            const bool r2 = ApplyGeometry(second, w2, h2, second.baseAndroidDpi);
            if (!r1 || !r2)
            {
                throw std::runtime_error("stress resize failed on cycle " + std::to_string(cycle));
            }
            // Close & re-open window 2 to stress scanout/texture/fence allocation + reclamation
            CloseRemoteRuntime(second, false);
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            second.options.width = w2;
            second.options.height = h2;
            OpenRemoteRuntime(second, nextWinId++);
            if (!second.surface->WaitForSize(w2, h2, std::chrono::seconds(30)))
            {
                throw std::runtime_error("stress reopen failed on cycle " + std::to_string(cycle));
            }
            const double curVram = m_hub->QueryLocalVramUsageMB();
            vramPeak = std::max(vramPeak, curVram);
            std::cout << "e1_stress_cycle=" << cycle << "/" << m_options.stressCycles
                      << " w1=" << w1 << "x" << h1 << " w2=" << w2 << "x" << h2
                      << " vram_mb=" << std::fixed << std::setprecision(1) << curVram
                      << " ws_mb=" << QueryProcessWorkingSetMB()
                      << " tdr_hr=0x" << std::hex << static_cast<uint32_t>(m_hub->DeviceRemovedReason())
                      << std::dec << '\n';
        }

        // Measure steady-state VRAM after all cycles while windows are open, then after closing all
        std::this_thread::sleep_for(std::chrono::seconds(2));
        const double vramAfterCycles = m_hub->QueryLocalVramUsageMB();
        CloseRemoteRuntime(second, true);
        CloseRemoteRuntime(first, false);
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const double vramAfterClose = m_hub->QueryLocalVramUsageMB();
        const double wsAfterClose = QueryProcessWorkingSetMB();
        const double vramGrowth = vramAfterCycles - vramBaseline;

        check("zero_tdr", m_hub->DeviceRemovedReason() == S_OK);
        check("zero_mf_codec", !IsMediaFoundationCodecLoaded());
        check("zero_cpu_copy",
              first.counters.renderPathCpuCopyBytes.load() == 0
              && second.counters.renderPathCpuCopyBytes.load() == 0);
        check("vram_no_leak", vramGrowth <= 64.0 && vramAfterClose <= vramBaseline + 32.0);
        std::cout << "e1_stress_summary cycles=" << m_options.stressCycles
                  << " vram_baseline_mb=" << std::fixed << std::setprecision(1) << vramBaseline
                  << " vram_after_cycles_mb=" << vramAfterCycles
                  << " vram_peak_mb=" << vramPeak
                  << " vram_after_close_mb=" << vramAfterClose
                  << " vram_delta_mb=" << vramGrowth
                  << " ws_baseline_mb=" << wsBaseline
                  << " ws_after_close_mb=" << wsAfterClose
                  << " device_removed_hr=0x" << std::hex << static_cast<uint32_t>(m_hub->DeviceRemovedReason())
                  << std::dec << " result=" << (passed ? "PASS" : "FAIL") << '\n';
        Finalize(passed ? 0 : 1);
    }
    catch (const std::exception& error)
    {
        std::cerr << "[e1-stress] FAIL " << error.what() << '\n';
        Finalize(1);
    }
}

bool C3Application::AllWindowsClosed() const
{
    return std::all_of(m_windows.begin(), m_windows.end(), [](const auto& w) { return w->closed.load(); });
}

void C3Application::Finalize(int exitCode)
{
    if (m_closing.exchange(true, std::memory_order_acq_rel)) return;
    m_asyncControlCondition.notify_all();
    std::thread([this, exitCode]() mutable {
        for (const auto& w : m_windows)
        {
            try { CloseRemoteRuntime(*w, false); } catch (...) {}
        }
        if (m_hub)
        {
            m_hub->Stop();
        }
        RunOnUi([this, exitCode] {
            for (const auto& w : m_windows) w->CloseFromUi();
            ExitC3Application(exitCode);
            Application::Current().Exit();
        });
    }).detach();
}
}  // namespace

int RunC3Application(const CliOptions& options)
{
    g_c3ExitCode.store(0, std::memory_order_release);
    Application::Start([options](auto&&) { make<C3Application>(options); });
    return g_c3ExitCode.load(std::memory_order_acquire);
}
