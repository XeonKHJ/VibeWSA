#include "pch.h"
#include "AndroidWindow.h"
#include "WindowHostApp.h"
#include "../core/BridgeProtocol.h"
#include "../core/TextUtil.h"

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
using Windows::Graphics::PointInt32;
using Windows::Graphics::RectInt32;
using Windows::Graphics::SizeInt32;

uint32_t AndroidKeyCodeFromVirtualKey(Windows::System::VirtualKey key)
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

bool IsControlOrShortcutVirtualKey(Windows::System::VirtualKey key)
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

namespace
{
bool IsModifierOnlyVirtualKey(Windows::System::VirtualKey key)
{
    using Windows::System::VirtualKey;
    switch (key)
    {
    case VirtualKey::Shift:
    case VirtualKey::LeftShift:
    case VirtualKey::RightShift:
    case VirtualKey::Control:
    case VirtualKey::LeftControl:
    case VirtualKey::RightControl:
    case VirtualKey::Menu:
    case VirtualKey::LeftMenu:
    case VirtualKey::RightMenu:
    case VirtualKey::LeftWindows:
    case VirtualKey::RightWindows:
    case VirtualKey::CapitalLock:
        return true;
    default:
        return false;
    }
}

uint32_t CurrentModifierMetaState()
{
    return (::GetKeyState(VK_SHIFT) < 0 ? 1u : 0u)
        | (::GetKeyState(VK_MENU) < 0 ? 2u : 0u)
        | (::GetKeyState(VK_CONTROL) < 0 ? 0x1000u : 0u);
}
}  // namespace

AndroidWindow::AndroidWindow(WindowHostApp* owner, uint32_t id, WindowConfig cfg)
    : app(owner), windowId(id), config(std::move(cfg))
{
}

void AndroidWindow::Initialize(std::optional<PointInt32> initialPosition)
{
    window = Window();
    check_hresult(window.as<IWindowNative>()->get_WindowHandle(&hwnd));
    dispatcher = window.DispatcherQueue();
    appWindow = window.AppWindow();
    window.Title(config.title.empty()
        ? hstring(L"WSA Android window " + std::to_wstring(windowId) + L" - WHP Zero-Copy")
        : hstring(config.title));
    window.ExtendsContentIntoTitleBar(false);

    root = Grid();
    root.Background(SolidColorBrush(Windows::UI::ColorHelper::FromArgb(255, 18, 18, 18)));
    root.IsTabStop(true);
    root.ManipulationMode(ManipulationModes::None);

    panel = SwapChainPanel();
    panel.IsTabStop(false);
    panel.ManipulationMode(ManipulationModes::None);

    imeBox = TextBox();
    imeBox.Width(2.0);
    imeBox.Height(24.0);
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

    if (config.autoDensity)
    {
        config.densityDpi = QueryWindowAndroidDpi(hwnd);
        if (windowId == 1)
        {
            std::cout << "auto_android_dpi=" << config.densityDpi << '\n';
        }
    }
    if (config.autoFps)
    {
        config.fps = QueryMonitorMaxRefreshHz(hwnd);
        if (windowId == 1)
        {
            std::cout << "auto_max_refresh_hz=" << config.fps << '\n';
        }
    }
    baseAndroidDpi = config.densityDpi;
    if (config.useModePreset)
    {
        const auto preset = ComputeModePresetPixels(config.windowMode, config.densityDpi);
        config.width = preset.width;
        config.height = preset.height;
    }

    ResizeClient(config.width, config.height);
    if (initialPosition.has_value())
    {
        appWindow.Move(*initialPosition);
    }

    const auto fitted = FitDisplaySize(
        static_cast<int32_t>(config.width), static_cast<int32_t>(config.height));
    config.width = fitted.width;
    config.height = fitted.height;
    width.store(config.width, std::memory_order_release);
    height.store(config.height, std::memory_order_release);
    densityDpi.store(config.densityDpi, std::memory_order_release);
    geometryVersion.store(1, std::memory_order_release);

    if (const auto presenter = appWindow.Presenter().try_as<OverlappedPresenter>())
    {
        presenter.IsResizable(true);
        presenter.IsMaximizable(true);
    }

    ConfigureEvents();
    window.Activate();
}

void AndroidWindow::ConfigureEvents()
{
    window.Activated([this](IInspectable const&, WindowActivatedEventArgs const& args) {
        const bool activated = args.WindowActivationState() != WindowActivationState::Deactivated;
        if (!activated)
        {
            CancelActiveTouches();
            pointerDown = false;
            ResetImeCompositionState(true);
        }
        else
        {
            FocusImeBox();
        }
        app->HandleActivation(*this, activated);
    });
    window.Closed([this](IInspectable const&, WindowEventArgs const&) {
        app->HandleWindowClosed(*this);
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
        if (config.autoDensity && hwnd)
        {
            baseAndroidDpi = QueryWindowAndroidDpi(hwnd);
        }
        if (surface)
        {
            surface->UpdateCompositionScale();
        }
        RequestGeometry();
    });
    root.Loaded([this](IInspectable const&, RoutedEventArgs const&) {
        if (const auto xamlRoot = root.XamlRoot())
        {
            xamlRoot.Changed([this](XamlRoot const&, XamlRootChangedEventArgs const&) {
                RequestGeometry();
            });
        }
        app->NotifyWindowLoaded();
    });

    imeBox.LostFocus([this](IInspectable const&, RoutedEventArgs const&) {
        ResetImeCompositionState(true);
    });
    imeBox.TextCompositionStarted([this](TextBox const&, TextCompositionStartedEventArgs const&) {
        imeComposing = true;
        ++imeFlushGen;
        if (imeFlushTimer)
        {
            imeFlushTimer.Stop();
        }
    });
    imeBox.TextCompositionChanged(
        [this](TextBox const&, TextCompositionChangedEventArgs const& args) {
            const bool wasComposing = imeComposing;
            imeComposing = (args.Length() > 0);
            if (imeComposing)
            {
                lastImeCompositionText = imeBox.Text().c_str();
                ++imeFlushGen;
                if (imeFlushTimer)
                {
                    imeFlushTimer.Stop();
                }
            }
            else if (wasComposing)
            {
                // Some TSF IMEs clear composition length to 0 without firing TextCompositionEnded.
                ScheduleImeFlush(true);
            }
        });
    imeBox.TextCompositionEnded([this](TextBox const&, TextCompositionEndedEventArgs const&) {
        imeComposing = false;
        // Never read or clear imeBox.Text synchronously inside TextCompositionEnded:
        // WinUI 3 RichEdit / Windows 11 TSF (e.g. Microsoft Pinyin) may still hold the
        // pre-edit string (such as "ni'hao") until TSF finishes posting the final committed
        // Chinese text ("你好") on the next message turn.
        ScheduleImeFlush(true);
    });
    // CRITICAL: WinUI 3 TextBox::TextChanged is render-synchronized and can be completely
    // suppressed when imeBox is hidden/occluded behind SwapChainPanel (Opacity=0).
    // TextChanging (IsContentChanging=true) fires synchronously on every RichEdit buffer
    // mutation for both direct English keys and finalized TSF IME commits.
    imeBox.TextChanging([this](TextBox const&, TextBoxTextChangingEventArgs const& args) {
        if (args.IsContentChanging() && !imeComposing && !clearingImeBox)
        {
            ScheduleImeFlush(false);
        }
    });
    imeBox.TextChanged([this](IInspectable const&, TextChangedEventArgs const&) {
        if (!imeComposing && !clearingImeBox)
        {
            ScheduleImeFlush(false);
        }
    });
    imeBox.PreviewKeyDown([this](IInspectable const&, KeyRoutedEventArgs const& args) {
        const auto vk = static_cast<uint32_t>(args.Key());
        if (vk == VK_PROCESSKEY)
        {
            return;
        }
        // Self-heal if a TSF/IME composition terminated without delivering TextCompositionEnded:
        // real non-modifier, non-VK_PROCESSKEY keystrokes are never intercepted by an active IME.
        if (imeComposing && !IsModifierOnlyVirtualKey(args.Key()))
        {
            ResetImeCompositionState(false);
            FlushImeBox();
        }
        if (imeComposing)
        {
            return;
        }
        if (((::GetKeyState(VK_MENU) < 0) && args.Key() == Windows::System::VirtualKey::Left)
            || args.Key() == Windows::System::VirtualKey::GoBack)
        {
            SendBackKey();
            args.Handled(true);
            return;
        }
        const bool useImeText = app->NegotiatedMinor() >= 5;
        if (!useImeText || IsControlOrShortcutVirtualKey(args.Key()))
        {
            SendKey(args.Key(), true, args.KeyStatus().RepeatCount);
            args.Handled(true);
        }
    });
    imeBox.PreviewKeyUp([this](IInspectable const&, KeyRoutedEventArgs const& args) {
        if (imeComposing || static_cast<uint32_t>(args.Key()) == VK_PROCESSKEY)
        {
            return;
        }
        SendKey(args.Key(), false, args.KeyStatus().RepeatCount);
    });

    root.KeyDown([this](IInspectable const&, KeyRoutedEventArgs const& args) {
        if (imeComposing || static_cast<uint32_t>(args.Key()) == VK_PROCESSKEY)
        {
            return;
        }
        const bool useImeText = app->NegotiatedMinor() >= 5;
        if (useImeText && imeBox && root.XamlRoot())
        {
            const auto focusedEl = FocusManager::GetFocusedElement(root.XamlRoot());
            if (focusedEl == imeBox && !IsControlOrShortcutVirtualKey(args.Key()))
            {
                // Avoid sending spurious Space/digit keys that just committed an IME candidate.
                return;
            }
        }
        if (((::GetKeyState(VK_MENU) < 0) && args.Key() == Windows::System::VirtualKey::Left)
            || args.Key() == Windows::System::VirtualKey::GoBack)
        {
            SendBackKey();
            args.Handled(true);
            return;
        }
        SendKey(args.Key(), true, args.KeyStatus().RepeatCount);
        args.Handled(true);
    });
    root.KeyUp([this](IInspectable const&, KeyRoutedEventArgs const& args) {
        if (imeComposing || static_cast<uint32_t>(args.Key()) == VK_PROCESSKEY)
        {
            return;
        }
        SendKey(args.Key(), false, args.KeyStatus().RepeatCount);
        args.Handled(true);
    });
    root.PointerWheelChanged([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
        SendScroll(sender, args);
        args.Handled(true);
    });
    root.PointerPressed([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
        const auto deviceType = args.Pointer().PointerDeviceType();
        const auto point = args.GetCurrentPoint(root);
        const auto props = point.Properties();
        if (deviceType == PointerDeviceType::Mouse
            && (props.IsRightButtonPressed() || props.IsXButton1Pressed()))
        {
            SendBackKey();
            args.Handled(true);
            return;
        }
        if (imeBox)
        {
            if (imeComposing)
            {
                ResetImeCompositionState(true);
            }
            const double x = std::clamp<double>(
                point.Position().X, 0.0, std::max(0.0, root.ActualWidth() - 4.0));
            const double y = std::clamp<double>(
                point.Position().Y, 0.0, std::max(0.0, root.ActualHeight() - 4.0));
            imeBox.Margin(Thickness{x, y, 0, 0});
            imeBox.Focus(FocusState::Programmatic);
        }
        if ((deviceType == PointerDeviceType::Touch || deviceType == PointerDeviceType::Pen)
            && app->NegotiatedMinor() >= 7)
        {
            root.CapturePointer(args.Pointer());
            HandleTouchPointer(sender, args, L"down");
            args.Handled(true);
            return;
        }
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
        const auto deviceType = args.Pointer().PointerDeviceType();
        if ((deviceType == PointerDeviceType::Touch || deviceType == PointerDeviceType::Pen)
            && app->NegotiatedMinor() >= 7)
        {
            if (!touchContacts.empty() && args.Pointer().IsInContact())
            {
                HandleTouchPointer(sender, args, L"move");
                args.Handled(true);
            }
            return;
        }
        if (pointerDown && args.Pointer().IsInContact())
        {
            SendPointer(sender, args, L"move");
            args.Handled(true);
        }
    });
    root.PointerReleased([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
        const auto deviceType = args.Pointer().PointerDeviceType();
        if ((deviceType == PointerDeviceType::Touch || deviceType == PointerDeviceType::Pen)
            && app->NegotiatedMinor() >= 7)
        {
            if (!touchContacts.empty())
            {
                HandleTouchPointer(sender, args, L"up");
            }
            root.ReleasePointerCapture(args.Pointer());
            args.Handled(true);
            return;
        }
        if (pointerDown)
        {
            SendPointer(sender, args, L"up");
            pointerDown = false;
        }
        root.ReleasePointerCapture(args.Pointer());
        args.Handled(true);
    });
    root.PointerCanceled([this](IInspectable const& sender, PointerRoutedEventArgs const& args) {
        const auto deviceType = args.Pointer().PointerDeviceType();
        if ((deviceType == PointerDeviceType::Touch || deviceType == PointerDeviceType::Pen)
            && app->NegotiatedMinor() >= 7)
        {
            CancelActiveTouches();
            root.ReleasePointerCapture(args.Pointer());
            args.Handled(true);
            return;
        }
        if (pointerDown)
        {
            SendPointer(sender, args, L"cancel");
            pointerDown = false;
        }
        root.ReleasePointerCapture(args.Pointer());
        args.Handled(true);
    });
    root.PointerCaptureLost([this](IInspectable const&, PointerRoutedEventArgs const& args) {
        const auto deviceType = args.Pointer().PointerDeviceType();
        if ((deviceType == PointerDeviceType::Touch || deviceType == PointerDeviceType::Pen)
            && !touchContacts.empty())
        {
            CancelActiveTouches();
        }
    });
}

void AndroidWindow::RequestGeometry()
{
    if (!app || app->IsClosing() || app->IsAcceptanceRunning()
        || closed.load(std::memory_order_acquire)
        || !geometryEventsArmed.load(std::memory_order_acquire)
        || !app->IsControlReady()
        || !surfaceReady.load(std::memory_order_acquire))
    {
        return;
    }
    const auto token = geometryRequestToken.fetch_add(1, std::memory_order_acq_rel) + 1;
    std::weak_ptr<AndroidWindow> weak = weak_from_this();
    std::thread([weak, token] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        auto self = weak.lock();
        if (!self || token != self->geometryRequestToken.load(std::memory_order_acquire)
            || self->closed.load(std::memory_order_acquire))
        {
            return;
        }
        self->dispatcher.TryEnqueue([weak, token] {
            auto inner = weak.lock();
            if (inner && token == inner->geometryRequestToken.load(std::memory_order_acquire)
                && !inner->closed.load(std::memory_order_acquire))
            {
                inner->app->QueueGeometry(*inner);
            }
        });
    }).detach();
}

HostOutputSize AndroidWindow::ComputeModePresetPixels(
    std::string_view mode, uint32_t targetAndroidDpi) const
{
    const uint32_t dpi = std::clamp<uint32_t>(targetAndroidDpi, 120u, 640u);
    // Tablet preset: 1120dp x 760dp (sw = 760dp >= 600dp -> opens directly in 2-pane landscape).
    // Phone preset:  412dp x 840dp  (sw = 412dp < 600dp  -> compact single-pane portrait).
    const double dpW = (mode == "phone") ? 412.0 : 1120.0;
    const double dpH = (mode == "phone") ? 840.0 : 760.0;
    uint32_t pxW = static_cast<uint32_t>(std::lround(dpW * static_cast<double>(dpi) / 160.0));
    uint32_t pxH = static_cast<uint32_t>(std::lround(dpH * static_cast<double>(dpi) / 160.0));

    const auto mon = hwnd
        ? ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)
        : ::MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (mon && ::GetMonitorInfoW(mon, &mi))
    {
        int32_t frameW = cachedBorderWidth;
        int32_t frameH = cachedBorderHeight;
        if (appWindow && hwnd && !::IsIconic(hwnd) && !::IsZoomed(hwnd)
            && appWindow.Presenter().Kind() == AppWindowPresenterKind::Overlapped)
        {
            const auto outer = appWindow.Size();
            const auto client = appWindow.ClientSize();
            if (client.Width >= 64 && client.Height >= 64
                && outer.Width >= client.Width && outer.Height >= client.Height)
            {
                frameW = outer.Width - client.Width;
                frameH = outer.Height - client.Height;
                cachedBorderWidth = frameW;
                cachedBorderHeight = frameH;
            }
        }
        if (frameW <= 0 || frameH <= 0)
        {
            RECT rc{0, 0, 0, 0};
            const DWORD style = hwnd
                ? (static_cast<DWORD>(::GetWindowLongW(hwnd, GWL_STYLE)) & ~(WS_MINIMIZE | WS_MAXIMIZE))
                : WS_OVERLAPPEDWINDOW;
            const DWORD exStyle = hwnd ? static_cast<DWORD>(::GetWindowLongW(hwnd, GWL_EXSTYLE)) : 0;
            const UINT winDpi = (hwnd && ::GetDpiForWindow(hwnd) > 0)
                ? ::GetDpiForWindow(hwnd)
                : USER_DEFAULT_SCREEN_DPI;
            if (::AdjustWindowRectExForDpi(&rc, style, FALSE, exStyle, winDpi))
            {
                frameW = std::max<int32_t>(0, rc.right - rc.left);
                frameH = std::max<int32_t>(0, rc.bottom - rc.top);
            }
            else
            {
                frameW = 16;
                frameH = 48;
            }
        }
        const int32_t margin = 16;
        const int32_t workW =
            std::max<int32_t>(320, (mi.rcWork.right - mi.rcWork.left) - (frameW + margin));
        const int32_t workH =
            std::max<int32_t>(320, (mi.rcWork.bottom - mi.rcWork.top) - (frameH + margin));
        pxW = std::min<uint32_t>(pxW, static_cast<uint32_t>(workW));
        pxH = std::min<uint32_t>(pxH, static_cast<uint32_t>(workH));
    }
    const auto fitted = FitDisplaySize(static_cast<int32_t>(pxW), static_cast<int32_t>(pxH));
    return HostOutputSize{fitted.width, fitted.height};
}

void AndroidWindow::ResizeClient(uint32_t targetWidth, uint32_t targetHeight)
{
    int32_t borderWidth = cachedBorderWidth;
    int32_t borderHeight = cachedBorderHeight;
    const bool isMinimized = (hwnd && ::IsIconic(hwnd));
    const bool isMaximized = (hwnd && ::IsZoomed(hwnd));

    if (!isMinimized && !isMaximized && appWindow
        && appWindow.Presenter().Kind() == AppWindowPresenterKind::Overlapped)
    {
        const auto outer = appWindow.Size();
        const auto client = appWindow.ClientSize();
        if (client.Width > 0 && client.Height > 0
            && outer.Width >= client.Width && outer.Height >= client.Height)
        {
            borderWidth = outer.Width - client.Width;
            borderHeight = outer.Height - client.Height;
            cachedBorderWidth = borderWidth;
            cachedBorderHeight = borderHeight;
        }
    }
    if (borderWidth <= 0 && borderHeight <= 0)
    {
        RECT rc{0, 0, 0, 0};
        const DWORD style = hwnd
            ? (static_cast<DWORD>(::GetWindowLongW(hwnd, GWL_STYLE)) & ~(WS_MINIMIZE | WS_MAXIMIZE))
            : WS_OVERLAPPEDWINDOW;
        const DWORD exStyle = hwnd ? static_cast<DWORD>(::GetWindowLongW(hwnd, GWL_EXSTYLE)) : 0;
        const UINT winDpi = (hwnd && ::GetDpiForWindow(hwnd) > 0)
            ? ::GetDpiForWindow(hwnd)
            : USER_DEFAULT_SCREEN_DPI;
        if (::AdjustWindowRectExForDpi(&rc, style, FALSE, exStyle, winDpi))
        {
            borderWidth = std::max<int32_t>(0, rc.right - rc.left);
            borderHeight = std::max<int32_t>(0, rc.bottom - rc.top);
        }
    }

    const int32_t outerW = static_cast<int32_t>(targetWidth) + borderWidth;
    const int32_t outerH = static_cast<int32_t>(targetHeight) + borderHeight;
    haveSavedOuterRect = false;

    if (isMinimized && hwnd)
    {
        // Update Win32 restored normal placement while keeping the window politely minimized
        // so restoring from taskbar (SW_RESTORE) opens at the exact new preset dimensions.
        WINDOWPLACEMENT wp{};
        wp.length = sizeof(wp);
        if (::GetWindowPlacement(hwnd, &wp))
        {
            wp.rcNormalPosition.right = wp.rcNormalPosition.left + outerW;
            wp.rcNormalPosition.bottom = wp.rcNormalPosition.top + outerH;
            ::SetWindowPlacement(hwnd, &wp);
        }
        return;
    }

    appWindow.Resize(SizeInt32{outerW, outerH});
}

void AndroidWindow::SaveOuterRect()
{
    const auto pos = appWindow.Position();
    const auto sz = appWindow.Size();
    savedOuterRect = RectInt32{pos.X, pos.Y, sz.Width, sz.Height};
    haveSavedOuterRect = true;
}

void AndroidWindow::Maximize()
{
    SaveOuterRect();
    if (const auto presenter = appWindow.Presenter().try_as<OverlappedPresenter>())
    {
        presenter.Maximize();
    }
}

void AndroidWindow::EnterFullScreen()
{
    if (appWindow.Presenter().Kind() != AppWindowPresenterKind::FullScreen && !haveSavedOuterRect)
    {
        SaveOuterRect();
    }
    appWindow.SetPresenter(AppWindowPresenterKind::FullScreen);
}

void AndroidWindow::Restore()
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

void AndroidWindow::Minimize()
{
    CancelActiveTouches();
    appWindow.SetPresenter(AppWindowPresenterKind::Overlapped);
    if (const auto presenter = appWindow.Presenter().try_as<OverlappedPresenter>())
    {
        presenter.Minimize();
    }
}

void AndroidWindow::CloseFromUi()
{
    if (imeFlushTimer)
    {
        imeFlushTimer.Stop();
    }
    if (!closed.exchange(true, std::memory_order_acq_rel))
    {
        if (window)
        {
            window.Close();
        }
    }
}

void AndroidWindow::FocusImeBox()
{
    if (imeBox && !closed.load(std::memory_order_acquire))
    {
        imeBox.Focus(FocusState::Programmatic);
    }
}

void AndroidWindow::ResetInputState()
{
    CancelActiveTouches();
    pointerDown = false;
    pressedKeyCodes.clear();
}

void AndroidWindow::UpdateStatusText(const std::string& text)
{
    if (dispatcher && !closed.load(std::memory_order_acquire))
    {
        auto weak = weak_from_this();
        dispatcher.TryEnqueue([weak, value = winrt::to_hstring(text)] {
            if (auto self = weak.lock())
            {
                if (self->statistics && !self->closed.load(std::memory_order_acquire))
                {
                    self->statistics.Text(value);
                }
            }
        });
    }
}

void AndroidWindow::SendPointer(
    IInspectable const&, PointerRoutedEventArgs const& args, hstring phase)
{
    if (!app->IsControlReady()
        || !focused.load(std::memory_order_acquire)
        || geometryTransition.load(std::memory_order_acquire))
    {
        return;
    }
    const auto point = args.GetCurrentPoint(root);
    const double actualWidth = std::max(root.ActualWidth(), 1.0);
    const double actualHeight = std::max(root.ActualHeight(), 1.0);
    const uint32_t curW = width.load(std::memory_order_acquire);
    const uint32_t curH = height.load(std::memory_order_acquire);
    const double maxX = std::max(0.0, static_cast<double>(curW) - 1.0);
    const double maxY = std::max(0.0, static_cast<double>(curH) - 1.0);
    const double mappedX = std::clamp(point.Position().X / actualWidth * curW, 0.0, maxX);
    const double mappedY = std::clamp(point.Position().Y / actualHeight * curH, 0.0, maxY);

    if (phase == L"move" && app->NegotiatedMinor() >= 6)
    {
        FastInputPacket pkt{};
        pkt.windowId = windowId;
        pkt.geometryVersion = geometryVersion.load(std::memory_order_acquire);
        pkt.kind = kFastInputPointerMove;
        pkt.x = static_cast<float>(mappedX);
        pkt.y = static_cast<float>(mappedY);
        pkt.vScroll = point.Properties().Pressure();
        pkt.metaState = CurrentModifierMetaState();
        app->SendFastInput(*this, pkt, true);
        return;
    }

    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(
        L"geometryVersion", JsonValue::CreateNumberValue(geometryVersion.load(std::memory_order_acquire)));
    payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
    payload.SetNamedValue(L"action", JsonValue::CreateStringValue(phase));
    payload.SetNamedValue(L"pointerId", JsonValue::CreateNumberValue(args.Pointer().PointerId()));
    if (phase == L"move")
    {
        payload.SetNamedValue(L"coalesced", JsonValue::CreateBooleanValue(true));
    }
    payload.SetNamedValue(L"x", JsonValue::CreateNumberValue(mappedX));
    payload.SetNamedValue(L"y", JsonValue::CreateNumberValue(mappedY));
    payload.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(point.Properties().Pressure()));
    payload.SetNamedValue(
        L"button", JsonValue::CreateNumberValue(point.Properties().IsLeftButtonPressed() ? 1 : 0));
    app->SendInput(*this, payload, phase == L"move");
}

void AndroidWindow::HandleTouchPointer(
    IInspectable const&, PointerRoutedEventArgs const& args, hstring phase)
{
    if (!app->IsControlReady()
        || !focused.load(std::memory_order_acquire)
        || geometryTransition.load(std::memory_order_acquire)
        || app->NegotiatedMinor() < 7)
    {
        return;
    }

    const auto point = args.GetCurrentPoint(root);
    const auto props = point.Properties();
    const auto deviceType = args.Pointer().PointerDeviceType();
    const uint32_t winPointerId = args.Pointer().PointerId();

    const double actualWidth = std::max(root.ActualWidth(), 1.0);
    const double actualHeight = std::max(root.ActualHeight(), 1.0);
    const uint32_t curW = width.load(std::memory_order_acquire);
    const uint32_t curH = height.load(std::memory_order_acquire);
    const double scaleX = static_cast<double>(curW) / actualWidth;
    const double scaleY = static_cast<double>(curH) / actualHeight;
    const double maxX = std::max(0.0, static_cast<double>(curW) - 1.0);
    const double maxY = std::max(0.0, static_cast<double>(curH) - 1.0);
    const double mappedX = std::clamp(point.Position().X * scaleX, 0.0, maxX);
    const double mappedY = std::clamp(point.Position().Y * scaleY, 0.0, maxY);

    const auto rect = props.ContactRect();
    const float contactW = static_cast<float>(std::max(0.0, rect.Width * scaleX));
    const float contactH = static_cast<float>(std::max(0.0, rect.Height * scaleY));
    const float touchMajor = std::max(contactW, contactH);
    const float touchMinor = std::min(contactW, contactH);

    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float xTiltRad = props.XTilt() * kDegToRad;
    const float yTiltRad = props.YTilt() * kDegToRad;
    const float tiltRad = std::min(
        1.57079632679f, std::hypot(xTiltRad, yTiltRad));
    const float orientRad = (tiltRad > 1e-4f) ? std::atan2(xTiltRad, -yTiltRad) : 0.0f;

    const bool isPen = (deviceType == PointerDeviceType::Pen);
    const bool isEraser = isPen && props.IsEraser();
    const uint8_t toolCode = isEraser ? 4u : (isPen ? 2u : 1u);
    const std::wstring toolType = isEraser ? L"eraser" : (isPen ? L"stylus" : L"finger");
    const float rawPressure = props.Pressure();
    const float pressure =
        (phase == L"up" || phase == L"cancel")
            ? 0.0f
            : (rawPressure > 0.0f ? std::clamp(rawPressure, 0.0f, 1.0f) : 1.0f);

    auto findContact = [this, winPointerId]() -> size_t {
        for (size_t i = 0; i < touchContacts.size(); ++i)
        {
            if (touchContacts[i].pointerId == winPointerId)
            {
                return i;
            }
        }
        return touchContacts.size();
    };

    if (phase == L"down")
    {
        if (touchContacts.size() >= kMaxTouchPointers)
        {
            return;
        }
        size_t idx = findContact();
        if (idx == touchContacts.size())
        {
            if (touchContacts.empty())
            {
                nextTouchAndroidId = 0;
                activeTouchSource = isPen ? L"stylus" : L"touchscreen";
            }
            ActiveTouchContact c;
            c.pointerId = winPointerId;
            c.androidId = nextTouchAndroidId++;
            c.toolCode = toolCode;
            c.toolType = toolType;
            c.x = mappedX;
            c.y = mappedY;
            c.pressure = pressure;
            c.touchMajor = touchMajor;
            c.touchMinor = touchMinor;
            c.orientation = orientRad;
            c.tilt = tiltRad;
            touchContacts.push_back(std::move(c));
            idx = touchContacts.size() - 1;
        }
        if (touchContacts.size() == 1)
        {
            SendTouchSnapshot(L"down", 0, false);
        }
        else
        {
            SendTouchSnapshot(L"pointer_down", static_cast<uint32_t>(idx), false);
        }
        return;
    }

    const size_t idx = findContact();
    if (idx == touchContacts.size())
    {
        return;
    }
    auto& c = touchContacts[idx];
    c.x = mappedX;
    c.y = mappedY;
    c.pressure = pressure;
    c.touchMajor = touchMajor;
    c.touchMinor = touchMinor;
    c.orientation = orientRad;
    c.tilt = tiltRad;
    c.toolCode = toolCode;
    c.toolType = toolType;

    if (phase == L"move")
    {
        SendTouchSnapshot(L"move", 0, true);
    }
    else if (phase == L"up")
    {
        if (touchContacts.size() > 1)
        {
            SendTouchSnapshot(L"pointer_up", static_cast<uint32_t>(idx), false);
            touchContacts.erase(touchContacts.begin() + static_cast<ptrdiff_t>(idx));
        }
        else
        {
            SendTouchSnapshot(L"up", 0, false);
            touchContacts.clear();
        }
    }
}

void AndroidWindow::CancelActiveTouches()
{
    if (touchContacts.empty())
    {
        return;
    }
    if (app && app->IsControlReady() && focused.load(std::memory_order_acquire)
        && !geometryTransition.load(std::memory_order_acquire) && app->NegotiatedMinor() >= 7)
    {
        for (auto& c : touchContacts)
        {
            c.pressure = 0.0f;
        }
        SendTouchSnapshot(L"cancel", 0, false);
    }
    touchContacts.clear();
}

void AndroidWindow::SendTouchSnapshot(hstring action, uint32_t actionIndex, bool coalescableMove)
{
    if (touchContacts.empty())
    {
        return;
    }
    const uint32_t ver = geometryVersion.load(std::memory_order_acquire);
    const uint32_t meta = CurrentModifierMetaState();
    if (action == L"move" && app->NegotiatedMinor() >= 7)
    {
        FastTouchMovePacket pkt{};
        pkt.header.windowId = windowId;
        pkt.header.geometryVersion = ver;
        pkt.header.kind = kFastInputTouchMove;
        pkt.header.source = (activeTouchSource == L"stylus") ? 1u : 0u;
        pkt.header.pointerCount = static_cast<uint8_t>(
            std::min<size_t>(touchContacts.size(), kMaxTouchPointers));
        pkt.header.metaState = meta;
        for (size_t i = 0; i < pkt.header.pointerCount; ++i)
        {
            const auto& c = touchContacts[i];
            pkt.pointers[i].pointerId = c.androidId;
            pkt.pointers[i].toolType = c.toolCode;
            pkt.pointers[i].x = static_cast<float>(c.x);
            pkt.pointers[i].y = static_cast<float>(c.y);
            pkt.pointers[i].pressure = c.pressure;
            pkt.pointers[i].touchMajor = c.touchMajor;
            pkt.pointers[i].touchMinor = c.touchMinor;
            pkt.pointers[i].tilt = c.tilt;
        }
        app->SendFastTouchMove(*this, pkt, coalescableMove);
        return;
    }

    Windows::Data::Json::JsonArray arr;
    for (const auto& c : touchContacts)
    {
        JsonObject p;
        p.SetNamedValue(L"id", JsonValue::CreateNumberValue(c.androidId));
        p.SetNamedValue(L"toolType", JsonValue::CreateStringValue(c.toolType));
        p.SetNamedValue(L"x", JsonValue::CreateNumberValue(c.x));
        p.SetNamedValue(L"y", JsonValue::CreateNumberValue(c.y));
        p.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(c.pressure));
        p.SetNamedValue(L"touchMajor", JsonValue::CreateNumberValue(c.touchMajor));
        p.SetNamedValue(L"touchMinor", JsonValue::CreateNumberValue(c.touchMinor));
        p.SetNamedValue(L"orientation", JsonValue::CreateNumberValue(c.orientation));
        p.SetNamedValue(L"tilt", JsonValue::CreateNumberValue(c.tilt));
        arr.Append(p);
    }

    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(ver));
    payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"touch"));
    payload.SetNamedValue(L"action", JsonValue::CreateStringValue(action));
    payload.SetNamedValue(L"actionIndex", JsonValue::CreateNumberValue(actionIndex));
    payload.SetNamedValue(L"source", JsonValue::CreateStringValue(activeTouchSource));
    payload.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(meta));
    payload.SetNamedValue(L"pointers", arr);
    app->SendInput(*this, payload, coalescableMove);
}

void AndroidWindow::ResetImeCompositionState(bool clearUncommittedText)
{
    const bool wasComposing = imeComposing;
    imeComposing = false;
    lastImeCompositionText.clear();
    if (!wasComposing)
    {
        // Flush any already-committed text before resetting generation so fast typing before
        // focus loss never drops the trailing character.
        FlushImeBox();
        return;
    }
    ++imeFlushGen;
    if (imeFlushTimer)
    {
        imeFlushTimer.Stop();
    }
    if (clearUncommittedText && imeBox && !clearingImeBox)
    {
        clearingImeBox = true;
        imeBox.Text(L"");
        clearingImeBox = false;
    }
}

void AndroidWindow::ScheduleImeFlush(bool afterCompositionEnd)
{
    if (!imeBox || !dispatcher || closed.load(std::memory_order_acquire))
    {
        return;
    }
    const uint64_t gen = ++imeFlushGen;
    if (imeFlushTimer)
    {
        imeFlushTimer.Stop();
    }

    const std::wstring curText = imeBox.Text().c_str();
    const bool stillPreEdit =
        afterCompositionEnd && !curText.empty() && !lastImeCompositionText.empty()
        && curText == lastImeCompositionText;

    if (stillPreEdit)
    {
        // Out-of-process Windows 11 TSF (TextInputHost / Microsoft Pinyin) may fire
        // TextCompositionEnded slightly before delivering the finalized TextChanged("你好").
        // Wait briefly for the committed replacement; if TextChanged arrives sooner it bumps
        // imeFlushGen, cancels this timer, and flushes the committed text immediately.
        if (!imeFlushTimer)
        {
            imeFlushTimer = dispatcher.CreateTimer();
            imeFlushTimer.IsRepeating(false);
            imeFlushTimer.Interval(std::chrono::milliseconds(45));
            auto weak = weak_from_this();
            imeFlushTimer.Tick([weak](DispatcherQueueTimer const& timer, IInspectable const&) {
                timer.Stop();
                if (auto self = weak.lock())
                {
                    if (!self->closed.load(std::memory_order_acquire)
                        && !self->imeComposing
                        && !self->clearingImeBox)
                    {
                        self->FlushImeBox();
                    }
                }
            });
        }
        imeFlushTimer.Start();
        return;
    }

    // Use Normal priority (NEVER Low): in WinUI 3 with an active SwapChainPanel + TextBox caret,
    // DispatcherQueuePriority::Low can be starved indefinitely, trapping plain English characters
    // in imeBox until a later Chinese IME composition triggers the Normal-priority timer.
    auto weak = weak_from_this();
    dispatcher.TryEnqueue(DispatcherQueuePriority::Normal, [weak, gen] {
        if (auto self = weak.lock())
        {
            if (!self->closed.load(std::memory_order_acquire)
                && !self->imeComposing
                && !self->clearingImeBox
                && self->imeFlushGen == gen)
            {
                self->FlushImeBox();
            }
        }
    });
}

void AndroidWindow::FlushImeBox()
{
    if (!imeBox || clearingImeBox || imeComposing)
    {
        return;
    }
    const auto text = imeBox.Text();
    lastImeCompositionText.clear();
    if (text.empty())
    {
        return;
    }
    clearingImeBox = true;
    imeBox.Text(L"");
    clearingImeBox = false;
    SendText(text);
}

void AndroidWindow::SendText(hstring const& text)
{
    if (text.empty()
        || !app->IsControlReady()
        || !focused.load(std::memory_order_acquire)
        || geometryTransition.load(std::memory_order_acquire)
        || app->NegotiatedMinor() < 5)
    {
        return;
    }
    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(
        L"geometryVersion", JsonValue::CreateNumberValue(geometryVersion.load(std::memory_order_acquire)));
    payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"text"));
    payload.SetNamedValue(L"text", JsonValue::CreateStringValue(text));
    app->SendInput(*this, payload, false);
}

void AndroidWindow::SendScroll(IInspectable const&, PointerRoutedEventArgs const& args)
{
    if (!app->IsControlReady()
        || !focused.load(std::memory_order_acquire)
        || geometryTransition.load(std::memory_order_acquire)
        || app->NegotiatedMinor() < 5)
    {
        return;
    }
    const auto point = args.GetCurrentPoint(root);
    const auto props = point.Properties();
    const int32_t delta = props.MouseWheelDelta();
    if (delta == 0)
    {
        return;
    }
    const double ticks = std::clamp(static_cast<double>(delta) / 120.0, -25.0, 25.0);
    const double actualWidth = std::max(root.ActualWidth(), 1.0);
    const double actualHeight = std::max(root.ActualHeight(), 1.0);
    const uint32_t curW = width.load(std::memory_order_acquire);
    const uint32_t curH = height.load(std::memory_order_acquire);
    const double maxX = std::max(0.0, static_cast<double>(curW) - 1.0);
    const double maxY = std::max(0.0, static_cast<double>(curH) - 1.0);
    const double mappedX = std::clamp(point.Position().X / actualWidth * curW, 0.0, maxX);
    const double mappedY = std::clamp(point.Position().Y / actualHeight * curH, 0.0, maxY);
    const double vScroll = props.IsHorizontalMouseWheel() ? 0.0 : ticks;
    const double hScroll = props.IsHorizontalMouseWheel() ? ticks : 0.0;
    const uint32_t metaState = CurrentModifierMetaState();

    if (app->NegotiatedMinor() >= 6)
    {
        FastInputPacket pkt{};
        pkt.windowId = windowId;
        pkt.geometryVersion = geometryVersion.load(std::memory_order_acquire);
        pkt.kind = kFastInputScroll;
        pkt.x = static_cast<float>(mappedX);
        pkt.y = static_cast<float>(mappedY);
        pkt.vScroll = static_cast<float>(vScroll);
        pkt.hScroll = static_cast<float>(hScroll);
        pkt.metaState = metaState;
        app->SendFastInput(*this, pkt, false);
        return;
    }

    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(
        L"geometryVersion", JsonValue::CreateNumberValue(geometryVersion.load(std::memory_order_acquire)));
    payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"scroll"));
    payload.SetNamedValue(L"x", JsonValue::CreateNumberValue(mappedX));
    payload.SetNamedValue(L"y", JsonValue::CreateNumberValue(mappedY));
    payload.SetNamedValue(L"vScroll", JsonValue::CreateNumberValue(vScroll));
    payload.SetNamedValue(L"hScroll", JsonValue::CreateNumberValue(hScroll));
    payload.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(metaState));
    app->SendInput(*this, payload, false);
}

void AndroidWindow::SendBackKey()
{
    if (!app->IsControlReady()
        || !focused.load(std::memory_order_acquire)
        || geometryTransition.load(std::memory_order_acquire))
    {
        return;
    }
    JsonObject down;
    down.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    down.SetNamedValue(
        L"geometryVersion", JsonValue::CreateNumberValue(geometryVersion.load(std::memory_order_acquire)));
    down.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
    down.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
    down.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(4));
    JsonObject up(down);
    up.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
    app->SendInput(*this, down, false);
    app->SendInput(*this, up, false);
}

void AndroidWindow::SendKey(Windows::System::VirtualKey key, bool down, uint32_t repeat)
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
    if (!app->IsControlReady()
        || !focused.load(std::memory_order_acquire)
        || geometryTransition.load(std::memory_order_acquire))
    {
        return;
    }
    const auto physicalKey = static_cast<uint32_t>(key);
    uint32_t keyCode = 0;
    if (down)
    {
        keyCode = AndroidKeyCodeFromVirtualKey(key);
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
        L"geometryVersion", JsonValue::CreateNumberValue(geometryVersion.load(std::memory_order_acquire)));
    payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
    payload.SetNamedValue(L"action", JsonValue::CreateStringValue(down ? L"down" : L"up"));
    payload.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
    payload.SetNamedValue(L"windowsVirtualKey", JsonValue::CreateNumberValue(physicalKey));
    payload.SetNamedValue(L"repeatCount", JsonValue::CreateNumberValue(repeat));
    payload.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(CurrentModifierMetaState()));
    app->SendInput(*this, payload, false);
}
