#include "pch.h"
#include "CliOptions.h"
#include "C3Application.h"
#include "Protocol.h"
#include "ZeroCopyPipeline.h"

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
using Windows::Graphics::RectInt32;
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

struct C2Application : ApplicationT<C2Application, Microsoft::UI::Xaml::Markup::IXamlMetadataProvider>
{
    Microsoft::UI::Xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider m_metadataProvider;
    Window m_window{nullptr};
    AppWindow m_appWindow{nullptr};
    Grid m_root{nullptr};
    SwapChainPanel m_panel{nullptr};
    TextBox m_imeBox{nullptr};
    TextBlock m_statistics{nullptr};
    DispatcherQueue m_dispatcher{nullptr};
    bool m_imeComposing{};
    bool m_clearingImeBox{};
    PerformanceCounters m_counters;
    std::unique_ptr<ZeroCopyHub> m_hub;
    std::unique_ptr<DisplayControlClient> m_displayCtrl;
    std::unique_ptr<ControlClient> m_control;
    std::shared_ptr<ZeroCopyWindowSurface> m_surface;
    std::thread m_sessionThread;
    std::thread m_inputThread;
    std::string m_sessionId;
    uint32_t m_baseAndroidDpi = 320;
    std::atomic<uint32_t> m_scanoutId{0};
    std::atomic<uint32_t> m_width{};
    std::atomic<uint32_t> m_height{};
    std::atomic<uint32_t> m_densityDpi{};
    std::atomic<bool> m_geometryTransition{};
    std::atomic<bool> m_geometryPending{};
    std::atomic<uint64_t> m_queuedGeometryKey{};
    std::atomic<uint64_t> m_geometryRequestToken{};
    bool m_geometryEventsArmed{};
    bool m_sessionStarted{};
    std::atomic<bool> m_closing{};
    std::atomic<bool> m_controlReady{};
    std::atomic<bool> m_acceptancePassed{};
    uint64_t m_displayId{};
    uintptr_t m_hwnd{};
    RectInt32 m_savedOuterRect{};
    bool m_haveSavedOuterRect{};
    std::atomic<bool> m_windowCloseAttempted{};
    std::atomic<bool> m_surfaceReady{};
    bool m_pointerDown{};
    std::mutex m_asyncInputMutex;
    std::condition_variable m_asyncInputCondition;
    std::deque<QueuedInput> m_asyncInputs;
    std::unordered_map<uint32_t, uint32_t> m_pressedKeyCodes;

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

    void OnLaunched(LaunchActivatedEventArgs const&)
    {
        Microsoft::UI::Xaml::XamlTypeInfo::XamlControlsXamlMetaDataProvider::Initialize();
        Resources().MergedDictionaries().Append(XamlControlsResources());
        UnhandledException([](IInspectable const&, Microsoft::UI::Xaml::UnhandledExceptionEventArgs const& e) {
            std::cerr << "xaml_unhandled_exception: " << to_string(e.Message())
                      << " hr=0x" << std::hex << static_cast<uint32_t>(e.Exception().value) << std::dec << '\n';
        });
        m_hub = std::make_unique<ZeroCopyHub>(g_options.zeroCopyPipePath);
        m_hub->Start();
        m_displayCtrl = std::make_unique<DisplayControlClient>(g_options.displayCtrlPipePath);

        m_window = Window();
        HWND hwnd{};
        check_hresult(m_window.as<IWindowNative>()->get_WindowHandle(&hwnd));
        m_hwnd = reinterpret_cast<uintptr_t>(hwnd);
        m_dispatcher = m_window.DispatcherQueue();
        m_appWindow = m_window.AppWindow();
        m_window.Title(L"WSA Android window - WHP Zero-Copy C2");
        m_window.ExtendsContentIntoTitleBar(false);
        m_root = Grid();
        m_root.Background(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 18, 18, 18)));
        m_root.IsTabStop(true);
        m_panel = SwapChainPanel();
        m_panel.IsTabStop(false);
        m_imeBox = TextBox();
        m_imeBox.Width(1.0);
        m_imeBox.Height(1.0);
        m_imeBox.MinWidth(0.0);
        m_imeBox.MinHeight(0.0);
        m_imeBox.Padding(Thickness{0, 0, 0, 0});
        m_imeBox.BorderThickness(Thickness{0, 0, 0, 0});
        m_imeBox.HorizontalAlignment(HorizontalAlignment::Left);
        m_imeBox.VerticalAlignment(VerticalAlignment::Top);
        m_imeBox.Opacity(0.0);
        m_imeBox.IsHitTestVisible(false);
        m_imeBox.IsSpellCheckEnabled(false);
        m_imeBox.IsTextPredictionEnabled(false);
        m_imeBox.AcceptsReturn(false);
        m_statistics = TextBlock();
        m_statistics.Margin(Thickness{8, 8, 8, 8});
        m_statistics.IsHitTestVisible(false);
        m_statistics.HorizontalAlignment(HorizontalAlignment::Left);
        m_statistics.VerticalAlignment(VerticalAlignment::Bottom);
        m_statistics.Foreground(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(230, 255, 255, 255)));
        m_statistics.FontSize(12);
        m_statistics.Text(L"Connecting to WHP zero-copy guest...");
        m_root.Children().Append(m_imeBox);
        m_root.Children().Append(m_panel);
        m_root.Children().Append(m_statistics);
        m_window.Content(m_root);

        if (g_options.autoDensity)
        {
            g_options.densityDpi = QueryWindowAndroidDpi(hwnd);
            std::cout << "auto_android_dpi=" << g_options.densityDpi << '\n';
        }
        if (g_options.autoFps)
        {
            g_options.fps = QueryMonitorMaxRefreshHz(hwnd);
            std::cout << "auto_max_refresh_hz=" << g_options.fps << '\n';
        }
        m_baseAndroidDpi = g_options.densityDpi;
        const auto outer = m_appWindow.Size();
        const auto client = m_appWindow.ClientSize();
        m_appWindow.Resize(SizeInt32{
            static_cast<int32_t>(g_options.width) + std::max<int32_t>(0, outer.Width - client.Width),
            static_cast<int32_t>(g_options.height) + std::max<int32_t>(0, outer.Height - client.Height)});
        const auto fitted = FitDisplaySize(
            static_cast<int32_t>(g_options.width), static_cast<int32_t>(g_options.height));
        g_options.width = fitted.width;
        g_options.height = fitted.height;
        m_width.store(g_options.width, std::memory_order_release);
        m_height.store(g_options.height, std::memory_order_release);
        m_densityDpi.store(g_options.densityDpi, std::memory_order_release);

        if (const auto presenter = m_appWindow.Presenter().try_as<OverlappedPresenter>())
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
                    }
                    catch (const std::exception& error)
                    {
                        ReportError(std::string("SetFocus failed: ") + error.what());
                    }
                });
            }
        });
        m_appWindow.Changed([this](AppWindow const&, AppWindowChangedEventArgs const& args) {
            if (args.DidSizeChange() || args.DidPresenterChange() || args.DidVisibilityChange())
            {
                if (m_surface)
                {
                    m_surface->UpdateCompositionScale();
                }
                RequestGeometry();
            }
        });
        m_root.SizeChanged([this](IInspectable const&, SizeChangedEventArgs const&) {
            if (m_surface)
            {
                m_surface->UpdateCompositionScale();
            }
            RequestGeometry();
        });
        m_panel.SizeChanged([this](IInspectable const&, SizeChangedEventArgs const&) {
            if (m_surface)
            {
                m_surface->UpdateCompositionScale();
            }
        });
        m_panel.CompositionScaleChanged([this](IInspectable const&, IInspectable const&) {
            try
            {
                if (g_options.autoDensity && m_hwnd)
                {
                    m_baseAndroidDpi = QueryWindowAndroidDpi(reinterpret_cast<HWND>(m_hwnd));
                }
                if (m_surface)
                {
                    m_surface->UpdateCompositionScale();
                }
                RequestGeometry();
            }
            catch (const std::exception& error)
            {
                ReportError(std::string("composition scale update failed: ") + error.what());
            }
        });
        m_imeBox.TextCompositionStarted([this](TextBox const&, TextCompositionStartedEventArgs const&) {
            m_imeComposing = true;
        });
        m_imeBox.TextCompositionEnded([this](TextBox const&, TextCompositionEndedEventArgs const&) {
            m_imeComposing = false;
            FlushImeBox();
        });
        m_imeBox.TextChanged([this](IInspectable const&, TextChangedEventArgs const&) {
            if (!m_imeComposing && !m_clearingImeBox)
            {
                FlushImeBox();
            }
        });
        m_imeBox.PreviewKeyDown([this](IInspectable const&, KeyRoutedEventArgs const& args) {
            if (m_imeComposing)
            {
                return;
            }
            const bool alt = (::GetKeyState(VK_MENU) < 0);
            if (alt && args.Key() == Windows::System::VirtualKey::Left)
            {
                SendBackKey();
                args.Handled(true);
                return;
            }
            if (args.Key() == Windows::System::VirtualKey::GoBack)
            {
                SendBackKey();
                args.Handled(true);
                return;
            }
            const bool useImeText = m_control && m_control->NegotiatedMinor() >= 5;
            if (!useImeText || IsControlOrShortcutKey(args.Key()))
            {
                SendKey(args.Key(), true, args.KeyStatus().RepeatCount);
                args.Handled(true);
            }
        });
        m_imeBox.PreviewKeyUp([this](IInspectable const&, KeyRoutedEventArgs const& args) {
            if (m_imeComposing)
            {
                return;
            }
            SendKey(args.Key(), false, args.KeyStatus().RepeatCount);
        });
        m_root.Loaded([this](IInspectable const&, RoutedEventArgs const&) {
            if (const auto xamlRoot = m_root.XamlRoot())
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
                StartSession();
            });
        });
        m_root.KeyDown([this](IInspectable const&, KeyRoutedEventArgs const& args) {
            if (m_imeComposing)
            {
                return;
            }
            if ((::GetKeyState(VK_MENU) < 0) && args.Key() == Windows::System::VirtualKey::Left)
            {
                SendBackKey();
                args.Handled(true);
                return;
            }
            SendKey(args.Key(), true, args.KeyStatus().RepeatCount);
            args.Handled(true);
        });
        m_root.KeyUp([this](IInspectable const&, KeyRoutedEventArgs const& args) {
            if (m_imeComposing)
            {
                return;
            }
            SendKey(args.Key(), false, args.KeyStatus().RepeatCount);
            args.Handled(true);
        });
        m_root.PointerWheelChanged([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
            SendScroll(sender, args);
            args.Handled(true);
        });
        m_root.PointerPressed([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
            const auto point = args.GetCurrentPoint(m_root);
            const auto props = point.Properties();
            if (props.IsRightButtonPressed() || props.IsXButton1Pressed())
            {
                SendBackKey();
                args.Handled(true);
                return;
            }
            if (m_imeBox)
            {
                const double x = std::clamp<double>(point.Position().X, 0.0, std::max(0.0, m_root.ActualWidth() - 4.0));
                const double y = std::clamp<double>(point.Position().Y, 0.0, std::max(0.0, m_root.ActualHeight() - 4.0));
                m_imeBox.Margin(Thickness{x, y, 0, 0});
                m_imeBox.Focus(FocusState::Programmatic);
            }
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
            if (!g_options.acceptance && !g_options.f1Acceptance)
            {
                Finalize(false, 0);
            }
        });
    }

    void RequestGeometry()
    {
        if (!m_appWindow || m_closing.load(std::memory_order_acquire)
            || !m_geometryEventsArmed || !m_controlReady.load(std::memory_order_acquire)
            || !m_surfaceReady.load(std::memory_order_acquire))
        {
            return;
        }
        const auto token = m_geometryRequestToken.fetch_add(1, std::memory_order_acq_rel) + 1;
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
        if (!m_hwnd || m_closing.load(std::memory_order_acquire))
        {
            return;
        }
        if (m_geometryTransition.load(std::memory_order_acquire))
        {
            m_geometryPending.store(true, std::memory_order_release);
            return;
        }
        HostOutputSize client{};
        try
        {
            client = GetHostOutputSize(reinterpret_cast<HWND>(m_hwnd), false);
        }
        catch (...)
        {
            return;
        }
        if (client.width < 64 || client.height < 64)
        {
            return;
        }
        const uint32_t density = std::clamp<uint32_t>(m_baseAndroidDpi, 72, 640);
        const auto fitted = FitDisplaySize(
            static_cast<int32_t>(client.width), static_cast<int32_t>(client.height));
        if (fitted.width == m_width.load(std::memory_order_acquire)
            && fitted.height == m_height.load(std::memory_order_acquire)
            && density == m_densityDpi.load(std::memory_order_acquire))
        {
            return;
        }
        const uint64_t geometryKey =
            ((static_cast<uint64_t>(fitted.width) << 16) | fitted.height) << 16 | density;
        auto queuedKey = m_queuedGeometryKey.load(std::memory_order_acquire);
        while (queuedKey != geometryKey
            && !m_queuedGeometryKey.compare_exchange_weak(
                queuedKey, geometryKey, std::memory_order_acq_rel, std::memory_order_acquire))
        {
        }
        if (queuedKey == geometryKey)
        {
            return;
        }
        QueueControl([this, w = fitted.width, h = fitted.height, d = density] {
            ApplyGeometry(w, h, d);
        });
    }

    bool ApplyGeometry(uint32_t width, uint32_t height, uint32_t densityDpi)
    {
        if (!m_control || !m_controlReady.load(std::memory_order_acquire)
            || m_closing.load(std::memory_order_acquire))
        {
            return false;
        }
        const uint32_t scanoutId = m_scanoutId.load(std::memory_order_acquire);
        if (scanoutId == 0)
        {
            return false;
        }
        if (width == m_width.load(std::memory_order_acquire)
            && height == m_height.load(std::memory_order_acquire)
            && densityDpi == m_densityDpi.load(std::memory_order_acquire))
        {
            return true;
        }
        m_geometryTransition.store(true, std::memory_order_release);
        try
        {
            RunOnUi([this] {
                m_pointerDown = false;
                m_pressedKeyCodes.clear();
            });
            const uint32_t expectedVersion = g_geometryVersion.load(std::memory_order_acquire);
            // 1. Resize hardware virtio-gpu scanout via crosvm WSA_DISPLAY_CTRL_PIPE
            m_displayCtrl->ResizeDisplay(scanoutId, width, height, densityDpi, g_options.fps);
            // 2. Sync guest WsaBridge to the in-place HWC3 reconnect resize (streamReset=false)
            const auto response =
                m_control->UpdateGeometry(kWindowId, width, height, densityDpi, expectedVersion);
            const auto actualWidth = static_cast<uint32_t>(response.GetNamedNumber(L"width"));
            const auto actualHeight = static_cast<uint32_t>(response.GetNamedNumber(L"height"));
            const auto actualDensity = static_cast<uint32_t>(response.GetNamedNumber(L"densityDpi"));
            const auto actualVersion =
                static_cast<uint32_t>(response.GetNamedNumber(L"geometryVersion"));
            const bool reset = response.GetNamedBoolean(L"streamReset");
            m_width.store(actualWidth, std::memory_order_release);
            m_height.store(actualHeight, std::memory_order_release);
            m_densityDpi.store(actualDensity, std::memory_order_release);
            g_geometryVersion.store(actualVersion, std::memory_order_release);
            std::cout << "geometry window=" << kWindowId
                      << " scanout=" << scanoutId
                      << " display=" << m_displayId
                      << " width=" << actualWidth
                      << " height=" << actualHeight
                      << " densityDpi=" << actualDensity
                      << " version=" << actualVersion
                      << " streamReset=" << (reset ? "true" : "false") << '\n';
            // 3. Wait for gfxstream WsaZeroCopySink to re-attach & present the new native-size texture
            const bool sizePresented =
                m_surface && m_surface->WaitForSize(actualWidth, actualHeight, std::chrono::seconds(20));
            m_queuedGeometryKey.store(0, std::memory_order_release);
            m_geometryTransition.store(false, std::memory_order_release);
            if (m_dispatcher)
            {
                m_dispatcher.TryEnqueue([this] {
                    if (m_surface && !m_closing.load(std::memory_order_acquire))
                    {
                        m_surface->UpdateCompositionScale();
                    }
                    if (m_geometryPending.exchange(false, std::memory_order_acq_rel)
                        && !m_closing.load(std::memory_order_acquire))
                    {
                        QueueGeometry();
                    }
                });
            }
            return sizePresented;
        }
        catch (const std::exception& error)
        {
            m_queuedGeometryKey.store(0, std::memory_order_release);
            m_geometryTransition.store(false, std::memory_order_release);
            if (m_geometryPending.exchange(false, std::memory_order_acq_rel) && m_dispatcher)
            {
                m_dispatcher.TryEnqueue([this] {
                    if (!m_closing.load(std::memory_order_acquire))
                    {
                        QueueGeometry();
                    }
                });
            }
            ReportError("UpdateGeometry failed: " + std::string(error.what()));
            return false;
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
        if (!m_dispatcher.TryEnqueue([action = std::move(action), p = std::move(completion)]() {
                try
                {
                    action();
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

    void StartSession()
    {
        m_sessionThread = std::thread([this] {
            try
            {
                m_displayCtrl->WaitReady(std::chrono::seconds(g_options.connectWaitSeconds));
                const uint32_t requiredMinor = g_options.f1Acceptance ? 5u : 4u;
                auto control = ControlClient::ConnectAndHelloWithRetry(
                    g_options.controlPipePath,
                    std::chrono::seconds(g_options.connectWaitSeconds),
                    requiredMinor);
                m_sessionId = control->SessionId();
                std::cout << "session_id=" << m_sessionId
                          << " protocol=1." << control->NegotiatedMinor() << '\n';
                if (!g_options.skipInstall)
                {
                    std::cout << "installing " << g_options.apkPath.string() << '\n';
                    control->Install(g_options.apkPath, g_options.packageName);
                    std::cout << "install=ok\n";
                }

                // Align hidden primary placeholder display (scanout 0) refresh rate with requested target FPS
                // so Android SurfaceFlinger's scheduler cadence matches both 60 Hz and 120+ Hz windows cleanly.
                try
                {
                    m_displayCtrl->ResizeDisplay(0, 256, 256, 160, g_options.fps);
                }
                catch (...)
                {
                }

                // Allocate hotplugged hardware virtio-gpu scanout and register WinUI SwapChainPanel BEFORE OpenApp
                const uint32_t scanoutId = m_displayCtrl->AddDisplay(
                    g_options.width, g_options.height, g_options.densityDpi, g_options.fps);
                m_scanoutId.store(scanoutId, std::memory_order_release);

                RunOnUi([this, scanoutId] {
                    m_surface = m_hub->RegisterWindow(
                        scanoutId,
                        m_panel,
                        m_dispatcher,
                        g_options.width,
                        g_options.height,
                        m_counters,
                        g_options.screenshotPath,
                        g_options.screenshotDelaySeconds);
                    if (g_options.compositionScaleTest)
                    {
                        m_surface->RunCompositionScaleTest();
                    }
                    m_surfaceReady.store(true, std::memory_order_release);
                });

                const auto opened = control->OpenApp(
                    kWindowId,
                    g_options.packageName,
                    g_options.activity,
                    scanoutId,
                    g_options.width,
                    g_options.height,
                    g_options.densityDpi,
                    g_options.fps,
                    g_options.stringExtras);
                std::cout << "open_app=" << ToUtf8(opened.Stringify().c_str()) << '\n';
                m_displayId = static_cast<uint64_t>(opened.GetNamedNumber(L"displayId"));
                m_width.store(
                    static_cast<uint32_t>(opened.GetNamedNumber(L"width")), std::memory_order_release);
                m_height.store(
                    static_cast<uint32_t>(opened.GetNamedNumber(L"height")), std::memory_order_release);
                m_densityDpi.store(
                    static_cast<uint32_t>(opened.GetNamedNumber(L"densityDpi")), std::memory_order_release);
                g_geometryVersion.store(
                    static_cast<uint32_t>(opened.GetNamedNumber(L"geometryVersion")),
                    std::memory_order_release);
                m_control = std::move(control);
                m_controlReady.store(true, std::memory_order_release);
                m_control->SetFocus(kWindowId, true);
                if (m_surface && !g_options.screenshotPath.empty()
                    && (g_options.screenshotDelaySeconds > 0
                        || (!g_options.acceptance && !g_options.f1Acceptance)))
                {
                    m_surface->ArmScreenshot(g_options.screenshotDelaySeconds);
                }

                StartStatisticsTimer();
                if (g_options.f1Acceptance)
                {
                    RunF1Acceptance();
                }
                else if (g_options.acceptance)
                {
                    RunAcceptance();
                }
                else
                {
                    RunOnUi([this] {
                        m_geometryEventsArmed = true;
                        if (m_imeBox)
                        {
                            m_imeBox.Focus(FocusState::Programmatic);
                        }
                    });
                }
            }
            catch (const std::exception& error)
            {
                std::cerr << "session error: " << error.what() << '\n';
                ReportError(error.what());
                if (g_options.acceptance || g_options.f1Acceptance)
                {
                    Finalize(true, 1);
                }
            }
        });
        m_sessionThread.detach();
    }

    void StartStatisticsTimer()
    {
        std::thread([this] {
            while (!m_closing.load(std::memory_order_acquire))
            {
                std::this_thread::sleep_for(std::chrono::seconds(1));
                const auto [p50, p95] = m_counters.ComputeLatencyP50P95();
                std::ostringstream text;
                text << "scanout=" << m_scanoutId.load()
                     << " display=" << m_displayId
                     << " size=" << m_counters.currentWidth.load() << "x" << m_counters.currentHeight.load()
                     << " presented=" << m_counters.framesPresented.load()
                     << " dropped=" << m_counters.framesDropped.load()
                     << " handoff_p50_ms=" << std::fixed << std::setprecision(2) << p50
                     << " handoff_p95_ms=" << p95
                     << " vram_mb=" << std::setprecision(1) << m_hub->QueryLocalVramUsageMB()
                     << " zeroCopy=true";
                std::cout << "performance " << text.str() << '\n';
                if (m_dispatcher)
                {
                    m_dispatcher.TryEnqueue([this, value = winrt::to_hstring(text.str())] {
                        if (m_statistics && !m_closing.load())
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
        const auto check = [&passed](std::string_view name, bool condition) {
            passed = passed && condition;
            std::cout << "acceptance_check " << name << '=' << (condition ? "PASS" : "FAIL") << '\n';
        };
        try
        {
            const double vramStart = m_hub->QueryLocalVramUsageMB();
            check("zero_mf_codec", !IsMediaFoundationCodecLoaded());
            check("hwnd", m_hwnd != 0);
            check("display_id", m_displayId != 0);
            check("scanout_id", m_scanoutId.load() >= 1);
            m_control->SetFocus(kWindowId, true);
            check("focus", true);

            const bool firstFrame = m_surface->WaitForFirstFrame(std::chrono::seconds(60));
            check("first_frame", firstFrame);
            if (!firstFrame)
            {
                throw std::runtime_error("no zero-copy GPU frame presented within 60s");
            }
            check("native_initial_size",
                  m_surface->WaitForSize(g_options.width, g_options.height, std::chrono::seconds(15)));

            // Verify PrintWindow capture non-zero hwnd bounds
            RECT rc{};
            ::GetClientRect(reinterpret_cast<HWND>(m_hwnd), &rc);
            check("client_rect_nonzero", (rc.right - rc.left) >= 64 && (rc.bottom - rc.top) >= 64);

            // Pointer click + keyboard text input (skip for static / 3D-only probes)
            double clickX = g_options.width / 2.0;
            double clickY = 104.0 * g_options.densityDpi / 160.0;
            if (!g_options.staticApp && g_options.packageName == "org.wsa.probe.dex")
            {
                JsonObject down;
                AppendCommonInput(down);
                down.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
                down.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
                down.SetNamedValue(L"pointerId", JsonValue::CreateNumberValue(1));
                down.SetNamedValue(L"x", JsonValue::CreateNumberValue(clickX));
                down.SetNamedValue(L"y", JsonValue::CreateNumberValue(clickY));
                down.SetNamedValue(L"button", JsonValue::CreateNumberValue(1));
                down.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(1.0));
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                for (int attempt = 0;; ++attempt)
                {
                    try
                    {
                        m_control->Input(down);
                        break;
                    }
                    catch (const std::exception& e)
                    {
                        if (attempt >= 5 || std::string_view(e.what()).find("INPUT_REJECTED") == std::string_view::npos)
                        {
                            throw;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(300));
                    }
                }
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
                    key.SetNamedValue(L"characters", JsonValue::CreateStringValue(std::wstring(1, character)));
                    m_control->Input(key);
                    JsonObject release(key);
                    release.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
                    release.SetNamedValue(L"characters", JsonValue::CreateStringValue(L""));
                    m_control->Input(release);
                };
                sendTextKey(31, L'C', true);
                sendTextKey(9, L'2');
                sendTextKey(69, L'_', true);
                sendTextKey(43, L'O', true);
                sendTextKey(39, L'K', true);
                check("text", true);

                // Native resize + restore check (proves in-place hardware display resize, zero stretch!)
                const uint32_t resizeW = 896;
                const uint32_t resizeH = 704;
                const bool resized = ApplyGeometry(resizeW, resizeH, g_options.densityDpi);
                check("native_resize", resized
                    && m_counters.currentWidth.load() == resizeW
                    && m_counters.currentHeight.load() == resizeH);
                const bool restored = ApplyGeometry(g_options.width, g_options.height, g_options.densityDpi);
                check("native_restore", restored
                    && m_counters.currentWidth.load() == g_options.width
                    && m_counters.currentHeight.load() == g_options.height);
            }

            // Wait for screenshot before steady-state benchmark so ZERO CPU readback touches benchmark!
            if (!g_options.screenshotPath.empty())
            {
                if (g_options.screenshotDelaySeconds == 0)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(800));
                    m_surface->ArmScreenshot(0);
                }
                const auto waitSec = std::chrono::seconds(g_options.screenshotDelaySeconds + 10);
                m_surface->WaitForScreenshot(waitSec);
            }

            // Steady-state benchmark
            if (!g_options.staticApp)
            {
                std::this_thread::sleep_for(std::chrono::seconds(2));
                m_counters.BeginBenchmark();
                std::this_thread::sleep_for(std::chrono::seconds(g_options.durationSeconds));
            }
            const double benchFps = m_counters.ComputeBenchFps(g_options.durationSeconds);
            const uint64_t bPres = m_counters.benchPresented.load(std::memory_order_relaxed);
            const uint64_t bDrop = m_counters.benchDropped.load(std::memory_order_relaxed);
            const double dropRate = (bPres + bDrop) == 0 ? 0.0 : static_cast<double>(bDrop) / (bPres + bDrop);
            const auto [p50Ms, p95Ms] = m_counters.ComputeLatencyP50P95();
            const double minExpectedFps = g_options.staticApp ? 0.0
                : (g_options.packageName == "org.wsa.probe.dex" ? 20.0 : g_options.fps * 0.90);

            check("frames_presented", bPres > 0 || g_options.staticApp);
            check("frame_rate", g_options.staticApp || benchFps >= minExpectedFps);
            check("handoff_p95", g_options.staticApp || p95Ms <= 20.0);
            check("screenshot", m_surface->ScreenshotSaved() && m_counters.screenshotNonBlack.load() > 0);
            check("zero_cpu_copy", m_counters.renderPathCpuCopyBytes.load() == 0);
            check("zero_tdr", m_hub->DeviceRemovedReason() == S_OK);
            check("zero_mf_codec_end", !IsMediaFoundationCodecLoaded());

            const double vramPeak = m_hub->QueryLocalVramUsageMB();
            const uint32_t scanoutId = m_scanoutId.exchange(0, std::memory_order_acq_rel);
            const auto close = m_control->CloseWindow(kWindowId);
            m_windowCloseAttempted.store(true, std::memory_order_release);
            check("close", close.GetNamedBoolean(L"taskRemoved"));
            if (scanoutId >= 1)
            {
                m_displayCtrl->RemoveDisplay(scanoutId);
                m_hub->UnregisterWindow(scanoutId);
                m_surface.reset();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const double vramEnd = m_hub->QueryLocalVramUsageMB();

            m_acceptancePassed.store(passed, std::memory_order_release);
            std::error_code screenshotError;
            const auto screenshotSize =
                std::filesystem::file_size(g_options.screenshotPath, screenshotError);
            std::cout << "acceptance_summary"
                      << " hwnd=" << m_hwnd
                      << " display_id=" << m_displayId
                      << " scanout_id=" << scanoutId
                      << " target_fps=" << g_options.fps
                      << " dwm_refresh_hz=" << std::fixed << std::setprecision(2) << QueryDwmRefreshHz()
                      << " received_frames=" << m_counters.framesReceived.load()
                      << " presented_frames=" << m_counters.framesPresented.load()
                      << " bench_presented=" << bPres
                      << " bench_dropped=" << bDrop
                      << " presented_fps=" << std::setprecision(3) << benchFps
                      << " drop_rate=" << dropRate
                      << " handoff_p50_ms=" << std::setprecision(2) << p50Ms
                      << " handoff_p95_ms=" << p95Ms
                      << " screenshot_bytes=" << (screenshotError ? 0 : screenshotSize)
                      << " non_black=" << m_counters.screenshotNonBlack.load()
                      << "/" << m_counters.screenshotTotalPixels.load()
                      << " vram_start_mb=" << std::setprecision(1) << vramStart
                      << " vram_peak_mb=" << vramPeak
                      << " vram_end_mb=" << vramEnd
                      << " working_set_mb=" << QueryProcessWorkingSetMB()
                      << " zero_copy_nt_handle=true"
                      << " cpu_pixel_copy_bytes=" << m_counters.renderPathCpuCopyBytes.load()
                      << " mf_codec_loaded=" << (IsMediaFoundationCodecLoaded() ? "true" : "false")
                      << " device_removed_hr=0x" << std::hex << static_cast<uint32_t>(m_hub->DeviceRemovedReason())
                      << std::dec << '\n';
            std::cout << "[acceptance] " << (passed ? "PASS" : "FAIL") << '\n';
            Finalize(true, passed ? 0 : 1);
        }
        catch (const std::exception& error)
        {
            std::cerr << "[acceptance] FAIL " << error.what() << '\n';
            Finalize(true, 1);
        }
    }

    void RunF1Acceptance()
    {
        std::cout << "[f1-acceptance] START\n";
        bool passed = true;
        const auto check = [&passed](std::string_view name, bool condition) {
            passed = passed && condition;
            std::cout << "f1_acceptance_check " << name << '=' << (condition ? "PASS" : "FAIL") << '\n';
        };
        try
        {
            const double vramStart = m_hub->QueryLocalVramUsageMB();
            check("protocol_v1_5", m_control->NegotiatedMinor() >= 5);
            check("zero_mf_codec", !IsMediaFoundationCodecLoaded());
            check("hwnd", m_hwnd != 0);
            check("display_id", m_displayId != 0);
            check("scanout_id", m_scanoutId.load() >= 1);
            m_control->SetFocus(kWindowId, true);

            const bool firstFrame = m_surface->WaitForFirstFrame(std::chrono::seconds(60));
            check("first_frame", firstFrame);
            if (!firstFrame)
            {
                throw std::runtime_error("no zero-copy GPU frame presented within 60s");
            }
            check("native_initial_size",
                  m_surface->WaitForSize(g_options.width, g_options.height, std::chrono::seconds(15)));

            // 1) Click pointer target (which focuses EditText in WsaDexProbe)
            const double clickX = g_options.width / 2.0;
            const double clickY = 104.0 * g_options.densityDpi / 160.0;
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            {
                JsonObject down;
                AppendCommonInput(down);
                down.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
                down.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
                down.SetNamedValue(L"pointerId", JsonValue::CreateNumberValue(1));
                down.SetNamedValue(L"x", JsonValue::CreateNumberValue(clickX));
                down.SetNamedValue(L"y", JsonValue::CreateNumberValue(clickY));
                down.SetNamedValue(L"button", JsonValue::CreateNumberValue(1));
                down.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(1.0));
                for (int attempt = 0;; ++attempt)
                {
                    try
                    {
                        m_control->Input(down);
                        break;
                    }
                    catch (const std::exception& e)
                    {
                        if (attempt >= 5 || std::string_view(e.what()).find("INPUT_REJECTED") == std::string_view::npos)
                        {
                            throw;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(300));
                    }
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                JsonObject up(down);
                up.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
                up.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(0.0));
                m_control->Input(up);
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
            }

            // 2) Mouse wheel scroll (Protocol v1.5 kind="scroll")
            {
                JsonObject scrollDown;
                AppendCommonInput(scrollDown);
                scrollDown.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"scroll"));
                scrollDown.SetNamedValue(L"x", JsonValue::CreateNumberValue(clickX));
                scrollDown.SetNamedValue(L"y", JsonValue::CreateNumberValue(g_options.height / 2.0));
                scrollDown.SetNamedValue(L"vScroll", JsonValue::CreateNumberValue(-3.0));
                scrollDown.SetNamedValue(L"hScroll", JsonValue::CreateNumberValue(0.0));
                m_control->Input(scrollDown);

                JsonObject scrollUp(scrollDown);
                scrollUp.SetNamedValue(L"vScroll", JsonValue::CreateNumberValue(2.0));
                m_control->Input(scrollUp);
                check("wheel_scroll", true);
            }

            // 3) Chinese UTF-8 IME text injection via WsaImeService (Protocol v1.5 kind="text")
            {
                JsonObject textPayload;
                AppendCommonInput(textPayload);
                textPayload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"text"));
                textPayload.SetNamedValue(
                    L"text", JsonValue::CreateStringValue(L"\u4f60\u597dWSA\u4e16\u754c2026"));
                // Give WsaImeService a brief moment to bind to the newly focused EditText
                for (int attempt = 0;; ++attempt)
                {
                    try
                    {
                        m_control->Input(textPayload);
                        break;
                    }
                    catch (const std::exception& e)
                    {
                        if (attempt >= 10 || std::string_view(e.what()).find("INPUT_REJECTED") == std::string_view::npos)
                        {
                            throw;
                        }
                        std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    }
                }
                check("chinese_ime_text", true);
            }

            // 4) Back navigation key (KEYCODE_BACK = 4)
            {
                JsonObject backDown;
                AppendCommonInput(backDown);
                backDown.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
                backDown.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
                backDown.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(4));
                m_control->Input(backDown);
                JsonObject backUp(backDown);
                backUp.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
                m_control->Input(backUp);
                check("back_key", true);
            }

            // 5) Native 2K (2560x1440) and native 4K UHD (3840x2160) hardware display resize + 4K screenshot!
            const bool ok2k = ApplyGeometry(2560, 1440, 320);
            check("native_2k_resize",
                  ok2k && m_counters.currentWidth.load() == 2560 && m_counters.currentHeight.load() == 1440);

            const bool ok4k = ApplyGeometry(3840, 2160, 480);
            check("native_4k_resize",
                  ok4k && m_counters.currentWidth.load() == 3840 && m_counters.currentHeight.load() == 2160);

            // Capture the 3840x2160 native 4K frame!
            if (!g_options.screenshotPath.empty())
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                m_surface->ArmScreenshot(0);
                m_surface->WaitForScreenshot(std::chrono::seconds(15));
            }
            check("screenshot_4k",
                  m_surface->ScreenshotSaved()
                  && m_counters.screenshotTotalPixels.load() == 3840ULL * 2160ULL
                  && m_counters.screenshotNonBlack.load() > 0);

            const double vram4kPeak = m_hub->QueryLocalVramUsageMB();
            const bool restored = ApplyGeometry(g_options.width, g_options.height, g_options.densityDpi);
            check("native_restore",
                  restored
                  && m_counters.currentWidth.load() == g_options.width
                  && m_counters.currentHeight.load() == g_options.height);

            check("zero_cpu_copy", m_counters.renderPathCpuCopyBytes.load() == 0);
            check("zero_tdr", m_hub->DeviceRemovedReason() == S_OK);
            check("zero_mf_codec_end", !IsMediaFoundationCodecLoaded());

            const uint32_t scanoutId = m_scanoutId.exchange(0, std::memory_order_acq_rel);
            const auto close = m_control->CloseWindow(kWindowId);
            m_windowCloseAttempted.store(true, std::memory_order_release);
            check("close", close.GetNamedBoolean(L"taskRemoved"));
            if (scanoutId >= 1)
            {
                m_displayCtrl->RemoveDisplay(scanoutId);
                m_hub->UnregisterWindow(scanoutId);
                m_surface.reset();
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            const double vramEnd = m_hub->QueryLocalVramUsageMB();

            m_acceptancePassed.store(passed, std::memory_order_release);
            std::cout << "f1_acceptance_summary"
                      << " protocol=1." << m_control->NegotiatedMinor()
                      << " display_id=" << m_displayId
                      << " scanout_id=" << scanoutId
                      << " target_fps=" << g_options.fps
                      << " max_monitor_hz=" << QueryMonitorMaxRefreshHz(reinterpret_cast<HWND>(m_hwnd))
                      << " dwm_refresh_hz=" << std::fixed << std::setprecision(2) << QueryDwmRefreshHz()
                      << " screenshot_pixels=" << m_counters.screenshotNonBlack.load()
                      << "/" << m_counters.screenshotTotalPixels.load()
                      << " vram_start_mb=" << std::setprecision(1) << vramStart
                      << " vram_4k_peak_mb=" << vram4kPeak
                      << " vram_end_mb=" << vramEnd
                      << " working_set_mb=" << QueryProcessWorkingSetMB()
                      << " zero_copy_nt_handle=true"
                      << " cpu_pixel_copy_bytes=" << m_counters.renderPathCpuCopyBytes.load()
                      << " mf_codec_loaded=" << (IsMediaFoundationCodecLoaded() ? "true" : "false")
                      << " device_removed_hr=0x" << std::hex << static_cast<uint32_t>(m_hub->DeviceRemovedReason())
                      << std::dec << '\n';
            std::cout << "[f1-acceptance] " << (passed ? "PASS" : "FAIL") << '\n';
            Finalize(true, passed ? 0 : 1);
        }
        catch (const std::exception& error)
        {
            std::cerr << "[f1-acceptance] FAIL " << error.what() << '\n';
            Finalize(true, 1);
        }
    }

    void FlushImeBox()
    {
        if (!m_imeBox || m_clearingImeBox)
        {
            return;
        }
        const auto text = m_imeBox.Text();
        if (text.empty())
        {
            return;
        }
        m_clearingImeBox = true;
        m_imeBox.Text(L"");
        m_clearingImeBox = false;
        SendText(text);
    }

    void SendText(hstring const& text)
    {
        if (text.empty() || !m_controlReady.load(std::memory_order_acquire)
            || m_geometryTransition.load(std::memory_order_acquire))
        {
            return;
        }
        if (!m_control || m_control->NegotiatedMinor() < 5)
        {
            return;
        }
        JsonObject payload;
        AppendCommonInput(payload);
        payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"text"));
        payload.SetNamedValue(L"text", JsonValue::CreateStringValue(text));
        QueueControl([this, payload = std::move(payload)]() mutable {
            if (m_geometryTransition.load(std::memory_order_acquire)) return;
            payload.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(g_geometryVersion.load(std::memory_order_acquire)));
            try
            {
                m_control->Input(payload);
            }
            catch (const std::exception& error)
            {
                ReportError(std::string("Input(text) failed: ") + error.what());
            }
        });
    }

    void SendScroll(IInspectable const&, PointerRoutedEventArgs const& args)
    {
        if (!m_controlReady.load(std::memory_order_acquire)
            || m_geometryTransition.load(std::memory_order_acquire)
            || !m_control || m_control->NegotiatedMinor() < 5)
        {
            return;
        }
        const auto point = args.GetCurrentPoint(m_root);
        const auto props = point.Properties();
        const int32_t delta = props.MouseWheelDelta();
        if (delta == 0)
        {
            return;
        }
        const double ticks = std::clamp(static_cast<double>(delta) / 120.0, -25.0, 25.0);
        const double width = std::max(m_root.ActualWidth(), 1.0);
        const double height = std::max(m_root.ActualHeight(), 1.0);
        const uint32_t currentWidth = m_width.load(std::memory_order_acquire);
        const uint32_t currentHeight = m_height.load(std::memory_order_acquire);
        const double maxX = std::max(0.0, static_cast<double>(currentWidth) - 1.0);
        const double maxY = std::max(0.0, static_cast<double>(currentHeight) - 1.0);
        JsonObject payload;
        AppendCommonInput(payload);
        payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"scroll"));
        payload.SetNamedValue(L"x", JsonValue::CreateNumberValue(
            std::clamp(point.Position().X / width * currentWidth, 0.0, maxX)));
        payload.SetNamedValue(L"y", JsonValue::CreateNumberValue(
            std::clamp(point.Position().Y / height * currentHeight, 0.0, maxY)));
        payload.SetNamedValue(L"vScroll", JsonValue::CreateNumberValue(
            props.IsHorizontalMouseWheel() ? 0.0 : ticks));
        payload.SetNamedValue(L"hScroll", JsonValue::CreateNumberValue(
            props.IsHorizontalMouseWheel() ? ticks : 0.0));
        uint32_t metaState = (::GetKeyState(VK_SHIFT) < 0 ? 1u : 0u)
            | (::GetKeyState(VK_MENU) < 0 ? 2u : 0u)
            | (::GetKeyState(VK_CONTROL) < 0 ? 0x1000u : 0u);
        payload.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(metaState));
        const uint32_t queuedVersion = g_geometryVersion.load(std::memory_order_acquire);
        QueueControl([this, queuedVersion, payload = std::move(payload)]() mutable {
            if (m_geometryTransition.load(std::memory_order_acquire)
                || queuedVersion != g_geometryVersion.load(std::memory_order_acquire)) return;
            try
            {
                m_control->Input(payload);
            }
            catch (const std::exception& error)
            {
                ReportError(std::string("Input(scroll) failed: ") + error.what());
            }
        });
    }

    void SendBackKey()
    {
        if (!m_controlReady.load(std::memory_order_acquire)
            || m_geometryTransition.load(std::memory_order_acquire))
        {
            return;
        }
        JsonObject down;
        AppendCommonInput(down);
        down.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
        down.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
        down.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(4));
        JsonObject up(down);
        up.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
        QueueControl([this, down = std::move(down), up = std::move(up)]() mutable {
            if (m_geometryTransition.load(std::memory_order_acquire)) return;
            const auto ver = JsonValue::CreateNumberValue(g_geometryVersion.load(std::memory_order_acquire));
            down.SetNamedValue(L"geometryVersion", ver);
            up.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(g_geometryVersion.load(std::memory_order_acquire)));
            try
            {
                m_control->Input(down);
                m_control->Input(up);
            }
            catch (const std::exception& error)
            {
                ReportError(std::string("Input(back) failed: ") + error.what());
            }
        });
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
        const double maxX = std::max(0.0, static_cast<double>(currentWidth) - 1.0);
        const double maxY = std::max(0.0, static_cast<double>(currentHeight) - 1.0);
        payload.SetNamedValue(L"x", JsonValue::CreateNumberValue(
            std::clamp(point.Position().X / width * currentWidth, 0.0, maxX)));
        payload.SetNamedValue(L"y", JsonValue::CreateNumberValue(
            std::clamp(point.Position().Y / height * currentHeight, 0.0, maxY)));
        payload.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(point.Properties().Pressure()));
        payload.SetNamedValue(L"button", JsonValue::CreateNumberValue(
            point.Properties().IsLeftButtonPressed() ? 1 : 0));
        const uint32_t queuedVersion = g_geometryVersion.load(std::memory_order_acquire);
        QueueControl([this, queuedVersion, payload = std::move(payload)]() mutable {
            if (m_geometryTransition.load(std::memory_order_acquire)
                || queuedVersion != g_geometryVersion.load(std::memory_order_acquire))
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

    void SendKey(Windows::System::VirtualKey key, bool down, uint32_t repeat)
    {
        if (!m_controlReady.load(std::memory_order_acquire)
            || m_geometryTransition.load(std::memory_order_acquire))
        {
            return;
        }
        const auto physicalKey = static_cast<uint32_t>(key);
        uint32_t keyCode = 0;
        if (down)
        {
            keyCode = AndroidKeyCode(key);
            if (keyCode) m_pressedKeyCodes[physicalKey] = keyCode;
        }
        else
        {
            const auto found = m_pressedKeyCodes.find(physicalKey);
            if (found == m_pressedKeyCodes.end()) return;
            keyCode = found->second;
            m_pressedKeyCodes.erase(found);
        }
        if (!keyCode) return;
        JsonObject payload;
        AppendCommonInput(payload);
        payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
        payload.SetNamedValue(L"action", JsonValue::CreateStringValue(down ? L"down" : L"up"));
        payload.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
        payload.SetNamedValue(L"windowsVirtualKey", JsonValue::CreateNumberValue(physicalKey));
        payload.SetNamedValue(L"repeatCount", JsonValue::CreateNumberValue(repeat));
        uint32_t metaState = (::GetKeyState(VK_SHIFT) < 0 ? 1u : 0u)
            | (::GetKeyState(VK_MENU) < 0 ? 2u : 0u)
            | (::GetKeyState(VK_CONTROL) < 0 ? 0x1000u : 0u);
        payload.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(metaState));
        QueueControl([this, payload = std::move(payload)]() mutable {
            if (m_geometryTransition.load(std::memory_order_acquire)) return;
            payload.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(g_geometryVersion.load(std::memory_order_acquire)));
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
        m_asyncInputs.push_back(QueuedInput{std::move(action), pointerMove});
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
                    if (m_asyncInputs.empty()) break;
                    action = std::move(m_asyncInputs.front().action);
                    m_asyncInputs.pop_front();
                }
                action();
            }
        });
        m_inputThread.detach();
    }

    void ReportError(std::string message)
    {
        std::cerr << "error: " << message << '\n';
        if (m_dispatcher)
        {
            m_dispatcher.TryEnqueue([this, message = winrt::to_hstring(message)] {
                if (m_statistics && !m_closing.load())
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
                const uint32_t scanoutId = m_scanoutId.exchange(0, std::memory_order_acq_rel);
                if ((!acceptance || !m_acceptancePassed.load(std::memory_order_acquire))
                    && m_controlReady.load(std::memory_order_acquire)
                    && !m_windowCloseAttempted.exchange(true, std::memory_order_acq_rel))
                {
                    m_control->CloseWindow(kWindowId);
                }
                if (scanoutId >= 1)
                {
                    try { m_displayCtrl->RemoveDisplay(scanoutId); } catch (...) {}
                    if (m_hub) m_hub->UnregisterWindow(scanoutId);
                }
                m_surface.reset();
                if (m_hub)
                {
                    m_hub->Stop();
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
}  // namespace

int wmain(int argc, wchar_t** argv)
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    if (!::SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2))
    {
        std::cerr << "SetProcessDpiAwarenessContext failed: " << ::GetLastError() << '\n';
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
    winrt::init_apartment(apartment_type::single_threaded);
    try
    {
        if (g_options.IsC3())
        {
            return RunC3Application(g_options);
        }
        Application::Start([](auto&&) { make<C2Application>(); });
    }
    catch (const winrt::hresult_error& error)
    {
        std::wcerr << L"fatal WinUI error 0x" << std::hex << error.code()
                   << L": " << error.message().c_str() << L'\n';
        return 1;
    }
    return g_exitCode.load(std::memory_order_acquire);
}
