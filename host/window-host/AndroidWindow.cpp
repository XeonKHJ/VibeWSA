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
            pointerDown = false;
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
        if (imeComposing)
        {
            return;
        }
        SendKey(args.Key(), false, args.KeyStatus().RepeatCount);
    });

    root.KeyDown([this](IInspectable const&, KeyRoutedEventArgs const& args) {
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
        SendKey(args.Key(), true, args.KeyStatus().RepeatCount);
        args.Handled(true);
    });
    root.KeyUp([this](IInspectable const&, KeyRoutedEventArgs const& args) {
        if (imeComposing)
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
            const double x = std::clamp<double>(
                point.Position().X, 0.0, std::max(0.0, root.ActualWidth() - 4.0));
            const double y = std::clamp<double>(
                point.Position().Y, 0.0, std::max(0.0, root.ActualHeight() - 4.0));
            imeBox.Margin(Thickness{x, y, 0, 0});
            imeBox.Focus(FocusState::Programmatic);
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

void AndroidWindow::ResizeClient(uint32_t targetWidth, uint32_t targetHeight)
{
    const auto outer = appWindow.Size();
    const auto client = appWindow.ClientSize();
    const int32_t borderWidth = std::max<int32_t>(0, outer.Width - client.Width);
    const int32_t borderHeight = std::max<int32_t>(0, outer.Height - client.Height);
    appWindow.Resize(SizeInt32{
        static_cast<int32_t>(targetWidth) + borderWidth,
        static_cast<int32_t>(targetHeight) + borderHeight});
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
    appWindow.SetPresenter(AppWindowPresenterKind::Overlapped);
    if (const auto presenter = appWindow.Presenter().try_as<OverlappedPresenter>())
    {
        presenter.Minimize();
    }
}

void AndroidWindow::CloseFromUi()
{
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

void AndroidWindow::FlushImeBox()
{
    if (!imeBox || clearingImeBox)
    {
        return;
    }
    const auto text = imeBox.Text();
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
