#include "pch.h"
#include "SettingsWindow.h"
#include "../core/PackagePaths.h"
#include "../core/TextUtil.h"

#include <winrt/Microsoft.UI.Xaml.Automation.h>
#include <winrt/Microsoft.UI.Xaml.Media.Imaging.h>

using namespace winrt;
using namespace Microsoft::UI::Dispatching;
using namespace Microsoft::UI::Windowing;
using namespace Microsoft::UI::Xaml;
using namespace Microsoft::UI::Xaml::Automation;
using namespace Microsoft::UI::Xaml::Controls;
using namespace Microsoft::UI::Xaml::Media;
using namespace Microsoft::UI::Xaml::Media::Imaging;
using Windows::Data::Json::JsonArray;
using Windows::Data::Json::JsonObject;
using Windows::Data::Json::JsonValue;
using Windows::Foundation::IInspectable;
using Windows::Graphics::SizeInt32;
using Windows::UI::ColorHelper;

namespace
{
SolidColorBrush MakeBrush(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255)
{
    return SolidColorBrush(ColorHelper::FromArgb(a, r, g, b));
}

std::wstring FormatFixed(double val, int precision = 1)
{
    std::wostringstream ss;
    ss << std::fixed << std::setprecision(precision) << val;
    return ss.str();
}

std::wstring FormatBytesMiB(uint64_t bytes)
{
    return FormatFixed(static_cast<double>(bytes) / (1024.0 * 1024.0), 1) + L" MiB";
}

void ResizeSettingsWindowDips(Window const& win, int dipsW, int dipsH) noexcept
{
    auto appWin = win.AppWindow();
    if (!appWin) return;
    HWND hwnd = nullptr;
    if (auto native = win.try_as<::IWindowNative>())
    {
        native->get_WindowHandle(&hwnd);
    }
    const UINT dpi = (hwnd && ::GetDpiForWindow(hwnd) > 0) ? ::GetDpiForWindow(hwnd) : 96u;
    const double scale = static_cast<double>(dpi) / 96.0;
    int pxW = std::max(640, static_cast<int>(std::lround(dipsW * scale)));
    int pxH = std::max(480, static_cast<int>(std::lround(dipsH * scale)));

    if (hwnd)
    {
        const HMONITOR mon = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (mon && ::GetMonitorInfoW(mon, &mi))
        {
            const int maxW = std::max(640, static_cast<int>((mi.rcWork.right - mi.rcWork.left) * 0.92));
            const int maxH = std::max(480, static_cast<int>((mi.rcWork.bottom - mi.rcWork.top) * 0.88));
            pxW = std::min(pxW, maxW);
            pxH = std::min(pxH, maxH);
        }
    }
    appWin.ResizeClient(SizeInt32{pxW, pxH});
}

Border MakeBadge(const std::wstring& text, Windows::UI::Color bg, Windows::UI::Color fg)
{
    Border b;
    b.Background(SolidColorBrush(bg));
    b.CornerRadius(CornerRadius{4, 4, 4, 4});
    b.Padding(Thickness{8, 3, 8, 3});
    b.VerticalAlignment(VerticalAlignment::Center);
    TextBlock t;
    t.Text(text);
    t.FontSize(12);
    t.FontWeight(Windows::UI::Text::FontWeight{600});
    t.Foreground(SolidColorBrush(fg));
    b.Child(t);
    return b;
}

std::pair<Border, StackPanel> MakeCard(const std::wstring& title, const std::wstring& subtitle = L"")
{
    Border card;
    card.Background(MakeBrush(30, 34, 45));
    card.BorderBrush(MakeBrush(49, 57, 74));
    card.BorderThickness(Thickness{1, 1, 1, 1});
    card.CornerRadius(CornerRadius{8, 8, 8, 8});
    card.Padding(Thickness{15, 11, 15, 11});

    StackPanel body;
    body.Spacing(7);

    TextBlock heading;
    heading.Text(title);
    heading.FontSize(16);
    heading.FontWeight(Windows::UI::Text::FontWeight{600});
    heading.Foreground(MakeBrush(243, 244, 246));
    body.Children().Append(heading);

    if (!subtitle.empty())
    {
        TextBlock sub;
        sub.Text(subtitle);
        sub.FontSize(12.5);
        sub.Foreground(MakeBrush(156, 163, 175));
        sub.TextWrapping(TextWrapping::Wrap);
        body.Children().Append(sub);
    }

    card.Child(body);
    return {card, body};
}

TextBlock MakePageHeader(const std::wstring& title)
{
    TextBlock t;
    t.Text(title);
    t.FontSize(22);
    t.FontWeight(Windows::UI::Text::FontWeight{600});
    t.Foreground(MakeBrush(249, 250, 251));
    t.Margin(Thickness{0, 0, 0, 4});
    return t;
}

TextBlock MakeMutedLine(const std::wstring& text)
{
    TextBlock t;
    t.Text(text);
    t.FontSize(13);
    t.Foreground(MakeBrush(209, 213, 219));
    t.TextWrapping(TextWrapping::Wrap);
    return t;
}

bool SaveBgraPngFile(
    const std::filesystem::path& outPath, uint32_t width, uint32_t height, const uint8_t* bgra)
{
    if (width == 0 || height == 0 || !bgra) return false;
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
    if (FAILED(frame->SetSize(width, height))) return false;
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&fmt))) return false;
    const UINT stride = width * 4u;
    const UINT total = stride * height;
    if (FAILED(frame->WritePixels(height, stride, total, const_cast<BYTE*>(bgra)))
        || FAILED(frame->Commit()) || FAILED(encoder->Commit()))
    {
        return false;
    }
    return true;
}

std::wstring QuoteWinArg(const std::wstring& s)
{
    if (s.empty()) return L"\"\"";
    if (s.find_first_of(L" \t\"") == std::wstring::npos) return s;
    return L"\"" + s + L"\"";
}

std::string NormalizeTab(std::string t)
{
    for (char& c : t)
    {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (t == "addons" || t == "apps" || t == "performance" || t == "system")
    {
        return t;
    }
    return "addons";
}

winrt::fire_and_forget RenderElementToPngAsync(
    UIElement element,
    std::filesystem::path outPath,
    std::shared_ptr<std::promise<JsonObject>> done)
{
    JsonObject res;
    try
    {
        RenderTargetBitmap rtb;
        co_await rtb.RenderAsync(element);
        const auto pixBuf = co_await rtb.GetPixelsAsync();
        const uint32_t w = static_cast<uint32_t>(rtb.PixelWidth());
        const uint32_t h = static_cast<uint32_t>(rtb.PixelHeight());
        if (SaveBgraPngFile(outPath, w, h, pixBuf.data()))
        {
            res.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
            res.SetNamedValue(L"outPath", JsonValue::CreateStringValue(winrt::hstring(outPath.wstring())));
            res.SetNamedValue(L"width", JsonValue::CreateNumberValue(w));
            res.SetNamedValue(L"height", JsonValue::CreateNumberValue(h));
            std::error_code ec;
            res.SetNamedValue(
                L"bytes",
                JsonValue::CreateNumberValue(
                    static_cast<double>(std::filesystem::file_size(outPath, ec))));
        }
        else
        {
            res.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
            res.SetNamedValue(L"error", JsonValue::CreateStringValue(L"failed saving PNG"));
        }
    }
    catch (const winrt::hresult_error& e)
    {
        res.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
        res.SetNamedValue(L"error", JsonValue::CreateStringValue(e.message()));
    }
    catch (const std::exception& e)
    {
        res.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
        res.SetNamedValue(L"error", JsonValue::CreateStringValue(winrt::to_hstring(e.what())));
    }
    done->set_value(res);
}

winrt::fire_and_forget ShowConsentDialogAsync(
    XamlRoot xamlRoot,
    std::wstring title,
    std::wstring contentText,
    std::wstring primaryBtnText,
    std::function<void()> onAccepted)
{
    try
    {
        ContentDialog dlg;
        dlg.XamlRoot(xamlRoot);
        dlg.RequestedTheme(ElementTheme::Dark);
        dlg.Title(box_value(title));

        TextBlock body;
        body.Text(contentText);
        body.TextWrapping(TextWrapping::Wrap);
        body.FontSize(13.5);
        dlg.Content(body);
        dlg.PrimaryButtonText(primaryBtnText);
        dlg.CloseButtonText(L"Cancel");
        dlg.DefaultButton(ContentDialogButton::Primary);

        const auto result = co_await dlg.ShowAsync();
        if (result == ContentDialogResult::Primary && onAccepted)
        {
            onAccepted();
        }
    }
    catch (...)
    {
    }
}
}  // namespace

SettingsWindow::SettingsWindow(Dependencies deps) : m_deps(std::move(deps)) {}

SettingsWindow::~SettingsWindow() = default;

JsonObject SettingsWindow::CallDaemon(const JsonObject& req, std::chrono::seconds timeout) const
{
    DaemonRpcClient client(m_deps.daemonPipePath);
    return client.Call(req, timeout);
}

std::filesystem::path SettingsWindow::ResolveCtlExePath() const
{
    std::error_code ec;
    // Inside MSIX, launch sibling wsa-ctl.exe inside InstalledLocation directly (regular file,
    // inherits full package identity, avoids IO_REPARSE_TAG_APPEXECLINK access errors).
    if (wsa::pkg::IsRunningPackaged())
    {
        const auto inst = wsa::pkg::PackagedInstalledLocation();
        if (!inst.empty())
        {
            const auto packagedCtl = inst / L"wsa-ctl.exe";
            if (std::filesystem::is_regular_file(packagedCtl, ec))
            {
                return packagedCtl;
            }
        }
    }
    const auto stable = wsa::pkg::ResolveStableExePath(L"wsa-ctl.exe");
    if (!stable.empty() && ::GetFileAttributesW(stable.c_str()) != INVALID_FILE_ATTRIBUTES)
    {
        return stable;
    }
    wchar_t selfBuf[MAX_PATH]{};
    ::GetModuleFileNameW(nullptr, selfBuf, static_cast<DWORD>(std::size(selfBuf)));
    const auto selfDir = std::filesystem::path(selfBuf).parent_path();
    const auto sibling = selfDir / L"wsa-ctl.exe";
    if (std::filesystem::is_regular_file(sibling, ec)) return sibling;
    const auto repoCtl =
        selfDir / L".." / L".." / L".." / L".." / L"ctl" / L"bin" / L"Release" / L"x64" / L"wsa-ctl.exe";
    if (std::filesystem::is_regular_file(repoCtl, ec))
    {
        return std::filesystem::weakly_canonical(repoCtl, ec);
    }
    return sibling;
}

void SettingsWindow::ShowOrActivate(const std::string& initialTab)
{
    const std::string norm = NormalizeTab(initialTab);
    if (m_open.load(std::memory_order_acquire) && m_window)
    {
        SelectTab(norm);
        m_window.Activate();
        return;
    }
    {
        std::lock_guard lk(m_stateMutex);
        m_currentTab = norm;
    }
    BuildWindowUi();
    m_open.store(true, std::memory_order_release);
    m_window.Activate();
    SelectTab(norm);
}

void SettingsWindow::Close()
{
    if (m_window)
    {
        try
        {
            m_window.Close();
        }
        catch (...)
        {
        }
    }
}

void SettingsWindow::SetBannerText(const std::wstring& msg, bool isError)
{
    auto weakSelf = weak_from_this();
    if (!m_deps.dispatcher) return;
    m_deps.dispatcher.TryEnqueue([weakSelf, msg, isError] {
        auto self = weakSelf.lock();
        if (!self || !self->m_open.load(std::memory_order_acquire) || !self->m_statusBanner) return;
        self->m_statusBanner.Text(msg);
        self->m_statusBanner.Foreground(isError ? MakeBrush(248, 113, 113) : MakeBrush(147, 197, 253));
    });
}

void SettingsWindow::BuildWindowUi()
{
    Window win;
    win.Title(L"WSA Settings Center (WHP Zero-Copy)");
    ResizeSettingsWindowDips(win, 1080, 800);

    Grid root;
    root.RequestedTheme(ElementTheme::Dark);
    root.Background(MakeBrush(20, 23, 31));

    NavigationView nav;
    nav.RequestedTheme(ElementTheme::Dark);
    nav.PaneDisplayMode(NavigationViewPaneDisplayMode::Left);
    nav.IsBackButtonVisible(NavigationViewBackButtonVisible::Collapsed);
    nav.IsSettingsVisible(false);
    nav.IsPaneToggleButtonVisible(false);
    nav.OpenPaneLength(228);
    nav.PaneTitle(L"WSA Settings");
    AutomationProperties::SetName(nav, L"WSA Settings Navigation");

    auto makeNavItem = [](const wchar_t* label, Symbol sym, const wchar_t* tag) {
        NavigationViewItem item;
        item.Content(box_value(label));
        item.Icon(SymbolIcon(sym));
        item.Tag(box_value(tag));
        AutomationProperties::SetName(item, label);
        return item;
    };

    m_navAddons = makeNavItem(L"Addons", Symbol::Download, L"addons");
    m_navApps = makeNavItem(L"Apps & GMS Policy", Symbol::AllApps, L"apps");
    m_navPerf = makeNavItem(L"Performance & Memory", Symbol::Setting, L"performance");
    m_navSystem = makeNavItem(L"Desktop & System", Symbol::Globe, L"system");

    nav.MenuItems().Append(m_navAddons);
    nav.MenuItems().Append(m_navApps);
    nav.MenuItems().Append(m_navPerf);
    nav.MenuItems().Append(m_navSystem);

    Grid contentGrid;
    RowDefinition rowMain;
    rowMain.Height(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
    RowDefinition rowStatus;
    rowStatus.Height(GridLengthHelper::Auto());
    contentGrid.RowDefinitions().Append(rowMain);
    contentGrid.RowDefinitions().Append(rowStatus);

    StackPanel pageHost;
    pageHost.Spacing(9);
    pageHost.Padding(Thickness{22, 14, 22, 16});

    ScrollViewer scroller;
    scroller.VerticalScrollBarVisibility(ScrollBarVisibility::Auto);
    scroller.HorizontalScrollBarVisibility(ScrollBarVisibility::Disabled);
    scroller.Content(pageHost);
    Grid::SetRow(scroller, 0);
    contentGrid.Children().Append(scroller);

    Border bannerBorder;
    bannerBorder.Background(MakeBrush(26, 30, 40));
    bannerBorder.BorderBrush(MakeBrush(45, 53, 70));
    bannerBorder.BorderThickness(Thickness{0, 1, 0, 0});
    bannerBorder.Padding(Thickness{20, 9, 20, 9});
    TextBlock statusBanner;
    statusBanner.Text(L"Ready — Windows 11 WHP Zero-Copy Subsystem");
    statusBanner.FontSize(12.5);
    statusBanner.Foreground(MakeBrush(147, 197, 253));
    statusBanner.TextWrapping(TextWrapping::Wrap);
    AutomationProperties::SetName(statusBanner, L"Settings Status Banner");
    bannerBorder.Child(statusBanner);
    Grid::SetRow(bannerBorder, 1);
    contentGrid.Children().Append(bannerBorder);

    nav.Content(contentGrid);
    root.Children().Append(nav);
    win.Content(root);

    auto weakSelf = weak_from_this();
    nav.SelectionChanged([weakSelf](NavigationView const&, NavigationViewSelectionChangedEventArgs const& args) {
        auto self = weakSelf.lock();
        if (!self || self->m_suppressControlEvents.load(std::memory_order_acquire)) return;
        if (auto item = args.SelectedItem().try_as<NavigationViewItem>())
        {
            const std::string tag = NormalizeTab(Narrow(unbox_value<hstring>(item.Tag()).c_str()));
            {
                std::lock_guard lk(self->m_stateMutex);
                self->m_currentTab = tag;
            }
            self->LoadTabAsync(tag);
        }
    });

    win.Closed([weakSelf, weakWin = winrt::make_weak(win)](IInspectable const&, WindowEventArgs const&) {
        auto self = weakSelf.lock();
        if (!self) return;
        if (auto closedWin = weakWin.get())
        {
            if (self->m_window && self->m_window != closedWin)
            {
                return;
            }
        }
        self->m_open.store(false, std::memory_order_release);
        self->m_window = nullptr;
        self->m_rootGrid = nullptr;
        self->m_nav = nullptr;
        self->m_navAddons = nullptr;
        self->m_navApps = nullptr;
        self->m_navPerf = nullptr;
        self->m_navSystem = nullptr;
        self->m_pageHost = nullptr;
        self->m_statusBanner = nullptr;
        if (self->m_deps.onClosed)
        {
            self->m_deps.onClosed();
        }
    });

    m_window = win;
    m_rootGrid = root;
    m_nav = nav;
    m_pageHost = pageHost;
    m_statusBanner = statusBanner;
}

void SettingsWindow::SelectTab(const std::string& tab)
{
    const std::string norm = NormalizeTab(tab);
    {
        std::lock_guard lk(m_stateMutex);
        m_currentTab = norm;
    }
    if (!m_nav) return;
    m_suppressControlEvents.store(true, std::memory_order_release);
    if (norm == "addons") m_nav.SelectedItem(m_navAddons);
    else if (norm == "apps") m_nav.SelectedItem(m_navApps);
    else if (norm == "performance") m_nav.SelectedItem(m_navPerf);
    else if (norm == "system") m_nav.SelectedItem(m_navSystem);
    m_suppressControlEvents.store(false, std::memory_order_release);
    LoadTabAsync(norm);
}

void SettingsWindow::LoadTabAsync(
    const std::string& tab, std::shared_ptr<std::promise<void>> completionSignal)
{
    const uint64_t gen = m_loadGeneration.fetch_add(1, std::memory_order_acq_rel) + 1;
    auto weakSelf = weak_from_this();

    std::thread([weakSelf, tab, gen, completionSignal] {
        winrt::init_apartment(apartment_type::multi_threaded);
        auto finish = [&]() {
            if (completionSignal)
            {
                try { completionSignal->set_value(); } catch (...) {}
            }
        };
        auto self = weakSelf.lock();
        if (!self || !self->m_open.load(std::memory_order_acquire))
        {
            finish();
            winrt::uninit_apartment();
            return;
        }
        try
        {
            auto callSafe = [&](const wchar_t* cmd, JsonObject extra = nullptr) -> JsonObject {
                JsonObject req = extra ? extra : JsonObject();
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(cmd));
                try
                {
                    return self->CallDaemon(req, std::chrono::seconds(20));
                }
                catch (const std::exception& e)
                {
                    JsonObject err;
                    err.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
                    err.SetNamedValue(L"error", JsonValue::CreateStringValue(winrt::to_hstring(e.what())));
                    return err;
                }
            };

            if (tab == "addons")
            {
                auto addonResp = callSafe(L"addon_list");
                self->m_deps.dispatcher.TryEnqueue([weakSelf, gen, addonResp, completionSignal] {
                    auto s = weakSelf.lock();
                    if (s && s->m_open.load(std::memory_order_acquire)
                        && s->m_loadGeneration.load(std::memory_order_acquire) == gen)
                    {
                        s->RenderAddonsTab(addonResp);
                    }
                    if (completionSignal)
                    {
                        try { completionSignal->set_value(); } catch (...) {}
                    }
                });
            }
            else if (tab == "apps")
            {
                auto appsResp = callSafe(L"list_apps");
                JsonObject gReq;
                gReq.SetNamedValue(L"includeApps", JsonValue::CreateBooleanValue(true));
                auto gmsResp = callSafe(L"gms_status", gReq);
                self->m_deps.dispatcher.TryEnqueue([weakSelf, gen, appsResp, gmsResp, completionSignal] {
                    auto s = weakSelf.lock();
                    if (s && s->m_open.load(std::memory_order_acquire)
                        && s->m_loadGeneration.load(std::memory_order_acquire) == gen)
                    {
                        s->RenderAppsTab(appsResp, gmsResp);
                    }
                    if (completionSignal)
                    {
                        try { completionSignal->set_value(); } catch (...) {}
                    }
                });
            }
            else if (tab == "performance")
            {
                auto settingsResp = callSafe(L"settings_get");
                auto memResp = callSafe(L"mem");
                auto gmsResp = callSafe(L"gms_status");
                self->m_deps.dispatcher.TryEnqueue(
                    [weakSelf, gen, settingsResp, memResp, gmsResp, completionSignal] {
                        auto s = weakSelf.lock();
                        if (s && s->m_open.load(std::memory_order_acquire)
                            && s->m_loadGeneration.load(std::memory_order_acquire) == gen)
                        {
                            s->RenderPerformanceTab(settingsResp, memResp, gmsResp);
                        }
                        if (completionSignal)
                        {
                            try { completionSignal->set_value(); } catch (...) {}
                        }
                    });
            }
            else
            {
                auto statusResp = callSafe(L"status");
                auto settingsResp = callSafe(L"settings_get");
                auto netResp = callSafe(L"net_status");
                auto audioResp = callSafe(L"audio_status");
                auto sharedResp = callSafe(L"shared_status");
                self->m_deps.dispatcher.TryEnqueue(
                    [weakSelf, gen, statusResp, settingsResp, netResp, audioResp, sharedResp, completionSignal] {
                        auto s = weakSelf.lock();
                        if (s && s->m_open.load(std::memory_order_acquire)
                            && s->m_loadGeneration.load(std::memory_order_acquire) == gen)
                        {
                            s->RenderSystemTab(statusResp, settingsResp, netResp, audioResp, sharedResp);
                        }
                        if (completionSignal)
                        {
                            try { completionSignal->set_value(); } catch (...) {}
                        }
                    });
            }
        }
        catch (const std::exception& e)
        {
            self->SetBannerText(L"Refresh failed: " + Widen(e.what()), true);
            finish();
        }
        winrt::uninit_apartment();
    }).detach();
}

void SettingsWindow::RenderAddonsTab(const JsonObject& addonResp)
{
    if (!m_pageHost) return;
    m_pageHost.Children().Clear();
    m_pageHost.Children().Append(MakePageHeader(L"Optional Addons (Pure-Windows Read-Only EROFS)"));

    const std::wstring addonsDir = addonResp.GetNamedString(L"addonsDir", L"").c_str();
    const uint64_t totalBytes = static_cast<uint64_t>(addonResp.GetNamedNumber(L"totalDiskBytes", 0));
    {
        std::lock_guard lk(m_stateMutex);
        m_lastAddonsDir = addonsDir;
    }

    // Parse activeAddons set + per-id records
    std::set<std::string> activeSet;
    if (addonResp.HasKey(L"activeAddons"))
    {
        const auto act = addonResp.GetNamedArray(L"activeAddons");
        for (uint32_t i = 0; i < act.Size(); ++i)
        {
            activeSet.insert(Narrow(act.GetStringAt(i).c_str()));
        }
    }
    struct AddonInfo
    {
        bool installed = false;
        bool enabled = false;
        bool active = false;
        std::wstring version;
        std::wstring sha256;
        uint64_t sizeBytes = 0;
        uint32_t fileCount = 0;
    };
    std::map<std::string, AddonInfo> byId;
    if (addonResp.HasKey(L"addons"))
    {
        const auto arr = addonResp.GetNamedArray(L"addons");
        for (uint32_t i = 0; i < arr.Size(); ++i)
        {
            const auto o = arr.GetObjectAt(i);
            const std::string id = Narrow(o.GetNamedString(L"id", L"").c_str());
            AddonInfo info;
            info.installed = o.GetNamedBoolean(L"installed", false);
            info.enabled = o.GetNamedBoolean(L"enabled", false);
            info.active = activeSet.count(id) > 0;
            info.version = o.GetNamedString(L"version", L"").c_str();
            info.sha256 = o.GetNamedString(L"imageSha256", L"").c_str();
            info.sizeBytes = static_cast<uint64_t>(o.GetNamedNumber(L"imageSizeBytes", 0));
            info.fileCount = static_cast<uint32_t>(o.GetNamedNumber(L"fileCount", 0));
            byId[id] = std::move(info);
        }
    }

    // Top Storage & Local Source Card
    auto [summaryCard, summaryBody] = MakeCard(
        L"Addon Storage & Source",
        L"Read-only EROFS images live under LocalState\\addons\\ and survive MSIX upgrades without modifying WindowsApps\\os.img.");

    Grid storageGrid;
    ColumnDefinition colBadge, colDir;
    colBadge.Width(GridLengthHelper::Auto());
    colDir.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
    storageGrid.ColumnDefinitions().Append(colBadge);
    storageGrid.ColumnDefinitions().Append(colDir);

    auto diskBadge = MakeBadge(
        L"Disk Usage: " + FormatBytesMiB(totalBytes),
        ColorHelper::FromArgb(255, 30, 58, 138),
        ColorHelper::FromArgb(255, 191, 219, 254));
    diskBadge.Margin(Thickness{0, 0, 12, 0});
    Grid::SetColumn(diskBadge, 0);
    storageGrid.Children().Append(diskBadge);

    TextBlock dirTxt = MakeMutedLine(L"Directory: " + (addonsDir.empty() ? L"(default)" : addonsDir));
    dirTxt.VerticalAlignment(VerticalAlignment::Center);
    dirTxt.TextWrapping(TextWrapping::WrapWholeWords);
    Grid::SetColumn(dirTxt, 1);
    storageGrid.Children().Append(dirTxt);
    summaryBody.Children().Append(storageGrid);

    Grid srcGrid;
    ColumnDefinition colIn;
    colIn.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
    ColumnDefinition colRef;
    colRef.Width(GridLengthHelper::Auto());
    srcGrid.ColumnDefinitions().Append(colIn);
    srcGrid.ColumnDefinitions().Append(colRef);

    TextBox sourceBox;
    sourceBox.PlaceholderText(
        L"Optional local Google Android 17 ZIP / system.img path (leave empty for official online download)");
    {
        std::lock_guard lk(m_stateMutex);
        sourceBox.Text(m_addonSourceText);
    }
    AutomationProperties::SetName(sourceBox, L"Addon Local Source Path");
    auto weakSelf = weak_from_this();
    sourceBox.TextChanged([weakSelf, sourceBox](IInspectable const&, TextChangedEventArgs const&) {
        if (auto s = weakSelf.lock())
        {
            std::lock_guard lk(s->m_stateMutex);
            s->m_addonSourceText = sourceBox.Text().c_str();
        }
    });
    Grid::SetColumn(sourceBox, 0);
    srcGrid.Children().Append(sourceBox);

    Button refreshBtn;
    refreshBtn.Content(box_value(L"Refresh"));
    refreshBtn.Margin(Thickness{10, 0, 0, 0});
    refreshBtn.Click([weakSelf](IInspectable const&, RoutedEventArgs const&) {
        if (auto s = weakSelf.lock()) s->LoadTabAsync("addons");
    });
    Grid::SetColumn(refreshBtn, 1);
    srcGrid.Children().Append(refreshBtn);
    summaryBody.Children().Append(srcGrid);

    TextBox proxyBox;
    proxyBox.PlaceholderText(
        L"Optional HTTP proxy for dl.google.com, e.g. http://localhost:1080 (empty = Windows system proxy)");
    {
        std::lock_guard lk(m_stateMutex);
        proxyBox.Text(m_addonProxyText);
    }
    AutomationProperties::SetName(proxyBox, L"Addon Optional Proxy");
    proxyBox.TextChanged([weakSelf, proxyBox](IInspectable const&, TextChangedEventArgs const&) {
        if (auto s = weakSelf.lock())
        {
            std::lock_guard lk(s->m_stateMutex);
            s->m_addonProxyText = proxyBox.Text().c_str();
        }
    });
    summaryBody.Children().Append(proxyBox);

    Grid progRow;
    ColumnDefinition pColBar, pColCancel;
    pColBar.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
    pColCancel.Width(GridLengthHelper::Auto());
    progRow.ColumnDefinitions().Append(pColBar);
    progRow.ColumnDefinitions().Append(pColCancel);

    ProgressBar progBar;
    progBar.Minimum(0);
    progBar.Maximum(100);
    progBar.Value(0);
    progBar.Height(8);
    progBar.VerticalAlignment(VerticalAlignment::Center);
    progBar.Visibility(m_addonOpInFlight.load(std::memory_order_acquire) ? Visibility::Visible : Visibility::Collapsed);
    Grid::SetColumn(progBar, 0);
    progRow.Children().Append(progBar);

    Button cancelBtn;
    cancelBtn.Content(box_value(L"Cancel"));
    cancelBtn.Margin(Thickness{10, 0, 0, 0});
    cancelBtn.Visibility(m_addonOpInFlight.load(std::memory_order_acquire) ? Visibility::Visible : Visibility::Collapsed);
    AutomationProperties::SetName(cancelBtn, L"Cancel Addon Operation");
    cancelBtn.Click([weakSelf](IInspectable const&, RoutedEventArgs const&) {
        if (auto s = weakSelf.lock()) s->CancelActiveAddonOp();
    });
    Grid::SetColumn(cancelBtn, 1);
    progRow.Children().Append(cancelBtn);
    summaryBody.Children().Append(progRow);

    TextBlock progLabel = MakeMutedLine(L"");
    progLabel.TextWrapping(TextWrapping::Wrap);
    progLabel.Visibility(m_addonOpInFlight.load(std::memory_order_acquire) ? Visibility::Visible : Visibility::Collapsed);
    summaryBody.Children().Append(progLabel);

    m_pageHost.Children().Append(summaryCard);

    auto appendAddonCard = [&](const std::string& id,
                               const std::wstring& title,
                               const std::wstring& desc,
                               const std::wstring& boundaryNote) {
        const auto it = byId.find(id);
        const AddonInfo info = (it != byId.end()) ? it->second : AddonInfo{};
        auto [card, body] = MakeCard(title, desc);

        StackPanel badgeRow;
        badgeRow.Orientation(Orientation::Horizontal);
        badgeRow.Spacing(10);
        if (info.active)
        {
            badgeRow.Children().Append(MakeBadge(
                L"Active in VM", ColorHelper::FromArgb(255, 20, 83, 45), ColorHelper::FromArgb(255, 134, 239, 172)));
        }
        else if (info.installed && info.enabled)
        {
            badgeRow.Children().Append(MakeBadge(
                L"Installed (Restart Pending)",
                ColorHelper::FromArgb(255, 30, 58, 138),
                ColorHelper::FromArgb(255, 147, 197, 253)));
        }
        else if (info.installed)
        {
            badgeRow.Children().Append(MakeBadge(
                L"Installed (Disabled)",
                ColorHelper::FromArgb(255, 120, 53, 15),
                ColorHelper::FromArgb(255, 252, 211, 77)));
        }
        else
        {
            badgeRow.Children().Append(MakeBadge(
                L"Not Installed",
                ColorHelper::FromArgb(255, 51, 65, 85),
                ColorHelper::FromArgb(255, 203, 213, 225)));
        }

        if (info.installed)
        {
            std::wstring meta = L"Version: " + info.version + L"   |   Size: "
                + FormatBytesMiB(info.sizeBytes) + L"   |   Files: " + std::to_wstring(info.fileCount);
            if (info.sha256.size() >= 12)
            {
                meta += L"   |   SHA-256: " + info.sha256.substr(0, 12) + L"...";
            }
            TextBlock metaTxt = MakeMutedLine(meta);
            metaTxt.VerticalAlignment(VerticalAlignment::Center);
            badgeRow.Children().Append(metaTxt);
        }
        body.Children().Append(badgeRow);

        if (!boundaryNote.empty())
        {
            TextBlock note;
            note.Text(boundaryNote);
            note.FontSize(12);
            note.Foreground(MakeBrush(251, 191, 36));
            note.TextWrapping(TextWrapping::Wrap);
            body.Children().Append(note);
        }

        StackPanel btnRow;
        btnRow.Orientation(Orientation::Horizontal);
        btnRow.Spacing(10);

        Button installBtn;
        installBtn.Content(box_value(info.installed ? L"Reinstall / Update" : L"Download & Install"));
        AutomationProperties::SetName(installBtn, winrt::hstring(L"Install " + Widen(id)));
        installBtn.Click([weakSelf, id, progBar, progLabel](IInspectable const&, RoutedEventArgs const&) {
            if (auto s = weakSelf.lock())
            {
                std::wstring src;
                {
                    std::lock_guard lk(s->m_stateMutex);
                    src = s->m_addonSourceText;
                }
                s->LaunchAddonActionWithConsent(id, "install", src, progBar, progLabel);
            }
        });
        btnRow.Children().Append(installBtn);

        if (info.installed)
        {
            Button toggleBtn;
            const std::string toggleOp = info.enabled ? "disable" : "enable";
            toggleBtn.Content(box_value(info.enabled ? L"Disable (Keep Disk)" : L"Enable & Restart"));
            AutomationProperties::SetName(toggleBtn, winrt::hstring(L"Toggle " + Widen(id)));
            toggleBtn.Click([weakSelf, id, toggleOp, progBar, progLabel](IInspectable const&, RoutedEventArgs const&) {
                if (auto s = weakSelf.lock())
                {
                    s->RunAddonCtlWorker(id, toggleOp, L"", progBar, progLabel);
                }
            });
            btnRow.Children().Append(toggleBtn);

            Button uninstBtn;
            uninstBtn.Content(box_value(L"Uninstall"));
            AutomationProperties::SetName(uninstBtn, winrt::hstring(L"Uninstall " + Widen(id)));
            uninstBtn.Click([weakSelf, id, progBar, progLabel](IInspectable const&, RoutedEventArgs const&) {
                if (auto s = weakSelf.lock())
                {
                    s->LaunchAddonActionWithConsent(id, "uninstall", L"", progBar, progLabel);
                }
            });
            btnRow.Children().Append(uninstBtn);
        }

        body.Children().Append(btnRow);
        m_pageHost.Children().Append(card);
    };

    appendAddonCard(
        "arm64",
        L"ARM64 Binary Translator (arm64-v8a / libndk_translation)",
        L"Enables running pure arm64-v8a Android apps and native JNI/Vulkan libraries via Android NativeBridge + GKI binfmt_misc on x86_64 WHP.",
        L"Source: Official Google Android 17 SDK system image (zero proprietary blobs stored in app package).");

    appendAddonCard(
        "gms",
        L"Google Play Store & Core GMS (Pico/Core + On-Demand Memory Governance)",
        L"Installs minimal Play Store, GmsCore, and GSF (~361 MiB) with automatic per-app detection, Stage 1 cgroup v2 freezer + zram0 swap (<100 ms warm resume), and Stage 2 auto-disable (0 RAM).",
        L"Compatibility boundary: Open-source self-signed VM does NOT pass Play Integrity MEETS_DEVICE_INTEGRITY / STRONG_INTEGRITY or Widevine L1.");
}

void SettingsWindow::LaunchAddonActionWithConsent(
    const std::string& addonId,
    const std::string& op,
    const std::wstring& localSource,
    ProgressBar progressBar,
    TextBlock progressLabel)
{
    if (!m_rootGrid || !m_rootGrid.XamlRoot()) return;
    if (m_addonOpInFlight.load(std::memory_order_acquire))
    {
        SetBannerText(L"An addon operation is already in progress...", true);
        return;
    }

    auto weakSelf = weak_from_this();
    if (op == "uninstall")
    {
        ShowConsentDialogAsync(
            m_rootGrid.XamlRoot(),
            L"Uninstall " + Widen(addonId) + L" Addon?",
            L"This removes " + Widen(addonId)
                + L"-addon.img from LocalState\\addons\\ and restarts WSA cleanly. Your Android apps and userdata.img remain untouched.",
            L"Uninstall & Restart",
            [weakSelf, addonId, progressBar, progressLabel] {
                if (auto s = weakSelf.lock())
                {
                    s->RunAddonCtlWorker(addonId, "uninstall", L"", progressBar, progressLabel);
                }
            });
        return;
    }

    const std::wstring title = (addonId == "gms")
        ? L"Install Google Play & Core GMS Addon?"
        : L"Install ARM64 Binary Translator Addon?";
    const std::wstring body = (addonId == "gms")
        ? L"This downloads (or extracts from your local source) official Google Android 17 SDK Google Play / GmsCore binaries under the Android SDK License Terms and packages them locally as read-only gms-addon.img.\n\n"
          L"Notice: Because this subsystem is an open-source self-signed virtualized environment, Play Integrity MEETS_DEVICE_INTEGRITY / MEETS_STRONG_INTEGRITY and Widevine L1 are NOT supported.\n\n"
          L"WSA will restart automatically once validation and image build succeed."
        : L"This downloads (or extracts from your local source) official Google Android 17 SDK x86_64 libndk_translation binaries under the Android SDK License Terms and builds read-only arm64-addon.img locally.\n\n"
          L"WSA will restart automatically once validation and image build succeed.";

    ShowConsentDialogAsync(
        m_rootGrid.XamlRoot(),
        title,
        body,
        L"Accept & Install",
        [weakSelf, addonId, localSource, progressBar, progressLabel] {
            if (auto s = weakSelf.lock())
            {
                s->RunAddonCtlWorker(addonId, "install", localSource, progressBar, progressLabel);
            }
        });
}

void SettingsWindow::CancelActiveAddonOp()
{
    m_addonCancelRequested.store(true, std::memory_order_release);
    std::lock_guard lk(m_addonProcMutex);
    if (m_activeAddonProc)
    {
        ::TerminateProcess(m_activeAddonProc, 2);
    }
    SetBannerText(L"Cancelling addon operation...", true);
}

void SettingsWindow::RunAddonCtlWorker(
    const std::string& addonId,
    const std::string& op,
    const std::wstring& localSource,
    ProgressBar progressBar,
    TextBlock progressLabel)
{
    if (m_addonOpInFlight.exchange(true, std::memory_order_acq_rel))
    {
        return;
    }
    m_addonCancelRequested.store(false, std::memory_order_release);
    if (progressBar)
    {
        progressBar.Visibility(Visibility::Visible);
        progressBar.IsIndeterminate(true);
        if (auto parentGrid = progressBar.Parent().try_as<Grid>())
        {
            for (auto const& ch : parentGrid.Children())
            {
                if (auto btn = ch.try_as<Button>()) btn.Visibility(Visibility::Visible);
            }
        }
    }
    if (progressLabel)
    {
        progressLabel.Visibility(Visibility::Visible);
        progressLabel.Text(L"Starting addon " + Widen(op) + L" " + Widen(addonId) + L"...");
    }
    SetBannerText(L"Starting addon " + Widen(op) + L" (" + Widen(addonId) + L")...");

    auto weakSelf = weak_from_this();
    std::filesystem::path addonsDir;
    std::wstring proxyText;
    {
        std::lock_guard lk(m_stateMutex);
        addonsDir = m_lastAddonsDir;
        proxyText = m_addonProxyText;
    }
    // Trim whitespace from optional proxy input
    while (!proxyText.empty() && (proxyText.front() == L' ' || proxyText.front() == L'\t')) proxyText.erase(proxyText.begin());
    while (!proxyText.empty() && (proxyText.back() == L' ' || proxyText.back() == L'\t')) proxyText.pop_back();

    std::thread([weakSelf, addonId, op, localSource, addonsDir, proxyText, progressBar, progressLabel] {
        winrt::init_apartment(apartment_type::multi_threaded);
        auto self = weakSelf.lock();
        if (!self)
        {
            winrt::uninit_apartment();
            return;
        }
        bool ok = false;
        std::wstring resultMsg;
        std::string capturedOutput;
        HANDLE hReadPipe = nullptr;
        HANDLE hWritePipe = nullptr;
        try
        {
            const auto ctlExe = self->ResolveCtlExePath();
            std::wostringstream cmd;
            cmd << QuoteWinArg(ctlExe.wstring());
            if (!self->m_deps.daemonPipePath.empty()
                && self->m_deps.daemonPipePath != DaemonRpcClient::DefaultPipePath())
            {
                cmd << L" --daemon-pipe " << QuoteWinArg(self->m_deps.daemonPipePath);
            }
            cmd << L" addon " << Widen(op) << L" " << Widen(addonId);
            if (!addonsDir.empty())
            {
                cmd << L" --addons-dir " << QuoteWinArg(addonsDir.wstring());
            }
            if (op == "install")
            {
                cmd << L" --accept-license";
                if (!localSource.empty())
                {
                    cmd << L" --source " << QuoteWinArg(localSource);
                }
            }
            cmd << L" --restart --reopen-settings addons";

            SECURITY_ATTRIBUTES sa{};
            sa.nLength = sizeof(sa);
            sa.bInheritHandle = TRUE;
            if (::CreatePipe(&hReadPipe, &hWritePipe, &sa, 65536))
            {
                ::SetHandleInformation(hReadPipe, HANDLE_FLAG_INHERIT, 0);
            }

            // Build optional environment override block if user supplied a download proxy.
            std::vector<wchar_t> envBlock;
            LPVOID envPtr = nullptr;
            DWORD creationFlags = CREATE_NO_WINDOW | DETACHED_PROCESS;
            if (!proxyText.empty())
            {
                creationFlags |= CREATE_UNICODE_ENVIRONMENT;
                if (LPWCH baseEnv = ::GetEnvironmentStringsW())
                {
                    for (const wchar_t* cur = baseEnv; *cur != L'\0'; cur += std::wcslen(cur) + 1)
                    {
                        std::wstring entry(cur);
                        const auto eq = entry.find(L'=');
                        std::wstring keyUpper = (eq == std::wstring::npos) ? entry : entry.substr(0, eq);
                        for (auto& c : keyUpper)
                        {
                            if (c >= L'a' && c <= L'z') c = static_cast<wchar_t>(c - L'a' + L'A');
                        }
                        if (keyUpper == L"HTTPS_PROXY" || keyUpper == L"HTTP_PROXY")
                        {
                            continue;
                        }
                        envBlock.insert(envBlock.end(), entry.begin(), entry.end());
                        envBlock.push_back(L'\0');
                    }
                    ::FreeEnvironmentStringsW(baseEnv);
                }
                const std::wstring p1 = L"HTTPS_PROXY=" + proxyText;
                const std::wstring p2 = L"HTTP_PROXY=" + proxyText;
                envBlock.insert(envBlock.end(), p1.begin(), p1.end());
                envBlock.push_back(L'\0');
                envBlock.insert(envBlock.end(), p2.begin(), p2.end());
                envBlock.push_back(L'\0');
                envBlock.push_back(L'\0');
                envPtr = envBlock.data();
            }

            std::wstring cmdLine = cmd.str();
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            if (hWritePipe)
            {
                si.dwFlags = STARTF_USESTDHANDLES;
                si.hStdOutput = hWritePipe;
                si.hStdError = hWritePipe;
                si.hStdInput = INVALID_HANDLE_VALUE;
            }
            PROCESS_INFORMATION pi{};
            if (!::CreateProcessW(
                    ctlExe.c_str(),
                    cmdLine.data(),
                    nullptr,
                    nullptr,
                    hWritePipe != nullptr ? TRUE : FALSE,
                    creationFlags,
                    envPtr,
                    ctlExe.parent_path().c_str(),
                    &si,
                    &pi))
            {
                throw std::runtime_error(
                    "CreateProcessW(wsa-ctl addon) failed err=" + std::to_string(::GetLastError()));
            }
            ::CloseHandle(pi.hThread);
            if (hWritePipe)
            {
                ::CloseHandle(hWritePipe);
                hWritePipe = nullptr;
            }
            {
                std::lock_guard lk(self->m_addonProcMutex);
                self->m_activeAddonProc = pi.hProcess;
            }

            auto drainPipe = [&]() {
                if (!hReadPipe) return;
                DWORD avail = 0;
                char buf[4096];
                while (::PeekNamedPipe(hReadPipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0)
                {
                    DWORD got = 0;
                    const DWORD want = std::min<DWORD>(avail, static_cast<DWORD>(sizeof(buf)));
                    if (!::ReadFile(hReadPipe, buf, want, &got, nullptr) || got == 0) break;
                    if (capturedOutput.size() < 16384)
                    {
                        capturedOutput.append(buf, got);
                    }
                }
            };

            // Poll AddonManager's actual progress file (`progress.json`, survives daemon restart!)
            const auto progressFile = addonsDir / L"progress.json";
            while (::WaitForSingleObject(pi.hProcess, 400) == WAIT_TIMEOUT)
            {
                drainPipe();
                if (!addonsDir.empty() && std::filesystem::is_regular_file(progressFile))
                {
                    try
                    {
                        std::ifstream pin(progressFile, std::ios::binary);
                        const std::string raw(
                            (std::istreambuf_iterator<char>(pin)), std::istreambuf_iterator<char>());
                        if (!raw.empty())
                        {
                            const auto pObj = JsonObject::Parse(winrt::to_hstring(raw));
                            const double pct = pObj.GetNamedNumber(L"percent", 0.0);
                            const std::wstring detail = pObj.GetNamedString(L"detail", L"").c_str();
                            self->m_deps.dispatcher.TryEnqueue([weakSelf, progressBar, progressLabel, pct, detail] {
                                auto s = weakSelf.lock();
                                if (!s || !s->m_open.load(std::memory_order_acquire)) return;
                                if (progressBar)
                                {
                                    progressBar.IsIndeterminate(pct <= 0.0);
                                    if (pct > 0.0) progressBar.Value(std::clamp(pct, 0.0, 100.0));
                                }
                                if (progressLabel && !detail.empty())
                                {
                                    progressLabel.Text(detail);
                                }
                                if (s->m_statusBanner && !detail.empty())
                                {
                                    s->m_statusBanner.Text(detail);
                                    s->m_statusBanner.Foreground(MakeBrush(147, 197, 253));
                                }
                            });
                        }
                    }
                    catch (...)
                    {
                    }
                }
            }
            drainPipe();

            DWORD exitCode = 1;
            ::GetExitCodeProcess(pi.hProcess, &exitCode);
            {
                std::lock_guard lk(self->m_addonProcMutex);
                self->m_activeAddonProc = nullptr;
            }
            ::CloseHandle(pi.hProcess);

            if (self->m_addonCancelRequested.load(std::memory_order_acquire))
            {
                ok = false;
                resultMsg = L"Addon " + Widen(op) + L" (" + Widen(addonId) + L") cancelled by user.";
                std::error_code ec;
                std::filesystem::remove(progressFile, ec);
                if (!addonsDir.empty() && std::filesystem::is_directory(addonsDir, ec))
                {
                    for (const auto& de : std::filesystem::directory_iterator(addonsDir, ec))
                    {
                        const auto nm = de.path().filename().wstring();
                        if (nm.rfind(L".work_", 0) == 0)
                        {
                            std::filesystem::remove_all(de.path(), ec);
                        }
                    }
                }
            }
            else
            {
                ok = (exitCode == 0);
                if (ok)
                {
                    resultMsg = L"Addon " + Widen(op) + L" (" + Widen(addonId) + L") completed successfully.";
                }
                else
                {
                    // Trim captured stderr/stdout to last meaningful line for immediate diagnosis
                    std::string errSnippet;
                    std::istringstream iss(capturedOutput);
                    std::string line;
                    while (std::getline(iss, line))
                    {
                        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
                        if (!line.empty()) errSnippet = line;
                    }
                    if (errSnippet.size() > 220) errSnippet = errSnippet.substr(0, 220) + "...";
                    resultMsg = L"Addon " + Widen(op) + L" (" + Widen(addonId) + L") failed (rc="
                        + std::to_wstring(exitCode) + L")"
                        + (errSnippet.empty() ? L"." : (L": " + Widen(errSnippet)));
                }
            }
        }
        catch (const std::exception& e)
        {
            ok = false;
            resultMsg = L"Addon error: " + Widen(e.what());
        }
        if (hWritePipe) ::CloseHandle(hWritePipe);
        if (hReadPipe) ::CloseHandle(hReadPipe);

        self->m_addonOpInFlight.store(false, std::memory_order_release);
        self->SetBannerText(resultMsg, !ok);
        self->LoadTabAsync("addons");
        winrt::uninit_apartment();
    }).detach();
}

void SettingsWindow::RenderAppsTab(const JsonObject& appsResp, const JsonObject& gmsResp)
{
    if (!m_pageHost) return;
    m_pageHost.Children().Clear();
    m_pageHost.Children().Append(MakePageHeader(L"Installed Apps & Per-App GMS Policy"));

    auto weakSelf = weak_from_this();

    // Card 1: Live GMS Governance Status
    const bool gmsInstalled = gmsResp.GetNamedBoolean(L"gmsInstalled", false);
    const std::string gmsState = Narrow(gmsResp.GetNamedString(L"gmsState", L"not_installed").c_str());
    const uint32_t refCount = static_cast<uint32_t>(gmsResp.GetNamedNumber(L"activeGmsRefCount", 0));
    const uint32_t procCount = static_cast<uint32_t>(gmsResp.GetNamedNumber(L"gmsProcCount", 0));
    const uint32_t frozenCount = static_cast<uint32_t>(gmsResp.GetNamedNumber(L"gmsFrozenCount", 0));
    const double rssMb = gmsResp.GetNamedNumber(L"gmsRssKb", 0.0) / 1024.0;
    const double swapMb = gmsResp.GetNamedNumber(L"gmsSwapKb", 0.0) / 1024.0;
    const double resumeMs = gmsResp.GetNamedNumber(L"lastResumeLatencyMs", 0.0);

    auto [gmsCard, gmsBody] = MakeCard(
        L"Google Mobile Services (GMS) Runtime Governor",
        L"Automatically wakes GMS only for apps that require it; freezes & swaps pages to zram0 during idle, then disables to 0 RAM.");

    StackPanel gmsTop;
    gmsTop.Orientation(Orientation::Horizontal);
    gmsTop.Spacing(10);
    if (gmsState == "active")
    {
        gmsTop.Children().Append(MakeBadge(
            L"GMS: Active", ColorHelper::FromArgb(255, 20, 83, 45), ColorHelper::FromArgb(255, 134, 239, 172)));
    }
    else if (gmsState == "frozen")
    {
        gmsTop.Children().Append(MakeBadge(
            L"GMS: Stage 1 Frozen (zram0)",
            ColorHelper::FromArgb(255, 30, 58, 138),
            ColorHelper::FromArgb(255, 147, 197, 253)));
    }
    else if (gmsState == "disabled")
    {
        gmsTop.Children().Append(MakeBadge(
            L"GMS: Stage 2 Disabled (0 RAM)",
            ColorHelper::FromArgb(255, 120, 53, 15),
            ColorHelper::FromArgb(255, 252, 211, 77)));
    }
    else
    {
        gmsTop.Children().Append(MakeBadge(
            L"GMS: Not Installed",
            ColorHelper::FromArgb(255, 51, 65, 85),
            ColorHelper::FromArgb(255, 203, 213, 225)));
    }

    std::wstring gmsStats = L"Active GMS Windows: " + std::to_wstring(refCount)
        + L"   |   Procs: " + std::to_wstring(procCount) + L" (Frozen: " + std::to_wstring(frozenCount) + L")"
        + L"   |   RSS: " + FormatFixed(rssMb, 1) + L" MiB   |   Swap: " + FormatFixed(swapMb, 1) + L" MiB";
    if (resumeMs > 0.0)
    {
        gmsStats += L"   |   Last Warm Resume: " + FormatFixed(resumeMs, 1) + L" ms";
    }
    TextBlock gmsStatsTxt = MakeMutedLine(gmsStats);
    gmsStatsTxt.VerticalAlignment(VerticalAlignment::Center);
    gmsTop.Children().Append(gmsStatsTxt);
    gmsBody.Children().Append(gmsTop);

    StackPanel gmsBtns;
    gmsBtns.Orientation(Orientation::Horizontal);
    gmsBtns.Spacing(8);
    auto addGmsBtn = [&](const wchar_t* label, const std::string& action) {
        Button b;
        b.Content(box_value(label));
        b.IsEnabled(gmsInstalled);
        b.Click([weakSelf, action](IInspectable const&, RoutedEventArgs const&) {
            auto s = weakSelf.lock();
            if (!s) return;
            s->SetBannerText(L"Running GMS action: " + Widen(action) + L"...");
            std::thread([weakSelf, action] {
                winrt::init_apartment(apartment_type::multi_threaded);
                if (auto s2 = weakSelf.lock())
                {
                    try
                    {
                        JsonObject req;
                        req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"gms_control"));
                        req.SetNamedValue(L"action", JsonValue::CreateStringValue(winrt::to_hstring(action)));
                        const auto r = s2->CallDaemon(req, std::chrono::seconds(35));
                        if (r.GetNamedBoolean(L"ok", false))
                        {
                            s2->SetBannerText(
                                L"GMS state -> " + std::wstring(r.GetNamedString(L"gmsState", L"").c_str()));
                        }
                        else
                        {
                            s2->SetBannerText(
                                L"GMS control failed: " + std::wstring(r.GetNamedString(L"error", L"").c_str()),
                                true);
                        }
                    }
                    catch (const std::exception& e)
                    {
                        s2->SetBannerText(L"GMS control error: " + Widen(e.what()), true);
                    }
                    s2->LoadTabAsync("apps");
                }
                winrt::uninit_apartment();
            }).detach();
        });
        gmsBtns.Children().Append(b);
    };
    addGmsBtn(L"Freeze Now", "freeze");
    addGmsBtn(L"Disable Now (0 RAM)", "disable");
    addGmsBtn(L"Auto Policy", "auto");
    Button refBtn;
    refBtn.Content(box_value(L"Refresh"));
    refBtn.Click([weakSelf](IInspectable const&, RoutedEventArgs const&) {
        if (auto s = weakSelf.lock()) s->LoadTabAsync("apps");
    });
    gmsBtns.Children().Append(refBtn);
    gmsBody.Children().Append(gmsBtns);
    m_pageHost.Children().Append(gmsCard);

    // Map per-package detection reasons from gmsResp.apps if available
    struct DetMeta
    {
        bool detected = false;
        std::wstring reason;
        std::string policy = "auto";
    };
    std::map<std::string, DetMeta> detByPkg;
    if (gmsResp.HasKey(L"apps"))
    {
        const auto darr = gmsResp.GetNamedArray(L"apps");
        for (uint32_t i = 0; i < darr.Size(); ++i)
        {
            const auto o = darr.GetObjectAt(i);
            const std::string p = Narrow(o.GetNamedString(L"packageName", L"").c_str());
            detByPkg[p] = {
                o.GetNamedBoolean(L"detectedRequiresGms", false),
                o.GetNamedString(L"detectReason", L"").c_str(),
                Narrow(o.GetNamedString(L"policy", L"auto").c_str())};
        }
    }

    // Card 2: Installed Android Applications
    auto [appsCard, appsBody] = MakeCard(
        L"Installed Android Applications",
        L"Choose per-app GMS activation policy (Auto / Always On / Always Off), launch zero-copy windows, or uninstall user apps.");

    if (appsResp.GetNamedBoolean(L"ok", false) && appsResp.HasKey(L"apps"))
    {
        const auto arr = appsResp.GetNamedArray(L"apps");
        for (uint32_t i = 0; i < arr.Size(); ++i)
        {
            const auto item = arr.GetObjectAt(i);
            const std::wstring label = item.GetNamedString(L"label", L"").c_str();
            const std::string pkg = Narrow(item.GetNamedString(L"packageName", L"").c_str());
            const std::wstring pkgW = Widen(pkg);
            const std::wstring act = item.GetNamedString(L"activity", L"").c_str();
            const std::wstring iconPng = item.GetNamedString(L"iconPngPath", L"").c_str();
            const bool isSystem = item.GetNamedBoolean(L"isSystem", false);
            bool detectedGms = item.GetNamedBoolean(L"detectedRequiresGms", false);
            std::string curPolicy = Narrow(item.GetNamedString(L"gmsPolicy", L"auto").c_str());
            std::wstring detectReason;
            if (const auto dit = detByPkg.find(pkg); dit != detByPkg.end())
            {
                detectedGms = dit->second.detected;
                detectReason = dit->second.reason;
                curPolicy = dit->second.policy;
            }

            Border rowBox;
            rowBox.Background(MakeBrush(24, 27, 36));
            rowBox.BorderBrush(MakeBrush(41, 48, 64));
            rowBox.BorderThickness(Thickness{1, 1, 1, 1});
            rowBox.CornerRadius(CornerRadius{6, 6, 6, 6});
            rowBox.Padding(Thickness{12, 10, 12, 10});

            Grid rowGrid;
            ColumnDefinition cIcon, cInfo, cCombo, cLaunch, cUninst;
            cIcon.Width(GridLengthHelper::Auto());
            cInfo.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
            cCombo.Width(GridLengthHelper::Auto());
            cLaunch.Width(GridLengthHelper::Auto());
            cUninst.Width(GridLengthHelper::Auto());
            rowGrid.ColumnDefinitions().Append(cIcon);
            rowGrid.ColumnDefinitions().Append(cInfo);
            rowGrid.ColumnDefinitions().Append(cCombo);
            rowGrid.ColumnDefinitions().Append(cLaunch);
            rowGrid.ColumnDefinitions().Append(cUninst);

            if (!iconPng.empty() && std::filesystem::is_regular_file(iconPng))
            {
                try
                {
                    Image img;
                    img.Width(28);
                    img.Height(28);
                    img.Margin(Thickness{0, 0, 12, 0});
                    img.VerticalAlignment(VerticalAlignment::Center);
                    const std::wstring uriStr =
                        L"file:///" + std::filesystem::path(iconPng).generic_wstring();
                    img.Source(BitmapImage(Windows::Foundation::Uri(uriStr)));
                    Grid::SetColumn(img, 0);
                    rowGrid.Children().Append(img);
                }
                catch (...)
                {
                }
            }

            StackPanel infoCol;
            infoCol.Spacing(2);
            infoCol.VerticalAlignment(VerticalAlignment::Center);
            TextBlock titleTxt;
            titleTxt.Text(label + (isSystem ? L"  [System]" : L"  [User]"));
            titleTxt.FontSize(14);
            titleTxt.FontWeight(Windows::UI::Text::FontWeight{600});
            titleTxt.Foreground(MakeBrush(243, 244, 246));
            infoCol.Children().Append(titleTxt);

            std::wstring sub = pkgW + L"  •  "
                + (detectedGms
                       ? (L"Auto-Detect: Requires GMS"
                          + (detectReason.empty() ? L"" : (L" (" + detectReason + L")")))
                       : L"Auto-Detect: No GMS");
            TextBlock subTxt;
            subTxt.Text(sub);
            subTxt.FontSize(11.5);
            subTxt.Foreground(detectedGms ? MakeBrush(147, 197, 253) : MakeBrush(156, 163, 175));
            infoCol.Children().Append(subTxt);
            Grid::SetColumn(infoCol, 1);
            rowGrid.Children().Append(infoCol);

            ComboBox polBox;
            polBox.Width(134);
            polBox.VerticalAlignment(VerticalAlignment::Center);
            polBox.Margin(Thickness{8, 0, 8, 0});
            polBox.Items().Append(box_value(L"Auto"));
            polBox.Items().Append(box_value(L"Always On"));
            polBox.Items().Append(box_value(L"Always Off"));
            AutomationProperties::SetName(polBox, winrt::hstring(L"GMS Policy for " + pkgW));
            m_suppressControlEvents.store(true, std::memory_order_release);
            if (curPolicy == "force_on") polBox.SelectedIndex(1);
            else if (curPolicy == "force_off") polBox.SelectedIndex(2);
            else polBox.SelectedIndex(0);
            m_suppressControlEvents.store(false, std::memory_order_release);

            polBox.SelectionChanged([weakSelf, pkg, polBox](IInspectable const&, SelectionChangedEventArgs const&) {
                auto s = weakSelf.lock();
                if (!s || s->m_suppressControlEvents.load(std::memory_order_acquire)) return;
                const int sel = polBox.SelectedIndex();
                const std::string nextPol = (sel == 1) ? "force_on" : (sel == 2 ? "force_off" : "auto");
                s->SetBannerText(L"Updating GMS policy for " + Widen(pkg) + L" -> " + Widen(nextPol) + L"...");
                std::thread([weakSelf, pkg, nextPol] {
                    winrt::init_apartment(apartment_type::multi_threaded);
                    if (auto s2 = weakSelf.lock())
                    {
                        try
                        {
                            JsonObject req;
                            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"gms_control"));
                            req.SetNamedValue(L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(pkg)));
                            req.SetNamedValue(L"policy", JsonValue::CreateStringValue(winrt::to_hstring(nextPol)));
                            const auto r = s2->CallDaemon(req, std::chrono::seconds(20));
                            if (r.GetNamedBoolean(L"ok", false))
                            {
                                s2->SetBannerText(
                                    L"Saved GMS policy: " + Widen(pkg) + L" -> " + Widen(nextPol));
                            }
                            else
                            {
                                s2->SetBannerText(
                                    L"Policy update failed: " + std::wstring(r.GetNamedString(L"error", L"").c_str()),
                                    true);
                            }
                        }
                        catch (const std::exception& e)
                        {
                            s2->SetBannerText(L"Policy error: " + Widen(e.what()), true);
                        }
                    }
                    winrt::uninit_apartment();
                }).detach();
            });
            Grid::SetColumn(polBox, 2);
            rowGrid.Children().Append(polBox);

            Button launchBtn;
            launchBtn.Content(box_value(L"Launch"));
            launchBtn.VerticalAlignment(VerticalAlignment::Center);
            launchBtn.Margin(Thickness{0, 0, 6, 0});
            launchBtn.Click([weakSelf, pkgW, act](IInspectable const&, RoutedEventArgs const&) {
                auto s = weakSelf.lock();
                if (!s) return;
                s->SetBannerText(L"Launching " + pkgW + L"...");
                std::thread([weakSelf, pkgW, act] {
                    winrt::init_apartment(apartment_type::multi_threaded);
                    if (auto s2 = weakSelf.lock())
                    {
                        try
                        {
                            JsonObject req;
                            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"launch"));
                            req.SetNamedValue(L"packageName", JsonValue::CreateStringValue(pkgW));
                            if (!act.empty())
                            {
                                req.SetNamedValue(L"activity", JsonValue::CreateStringValue(act));
                            }
                            req.SetNamedValue(L"autoDensity", JsonValue::CreateBooleanValue(true));
                            req.SetNamedValue(L"autoFps", JsonValue::CreateBooleanValue(true));
                            const auto r = s2->CallDaemon(req, std::chrono::seconds(90));
                            s2->SetBannerText(
                                r.GetNamedBoolean(L"ok", false)
                                    ? (L"Launched " + pkgW)
                                    : (L"Launch failed: " + std::wstring(r.GetNamedString(L"error", L"").c_str())),
                                !r.GetNamedBoolean(L"ok", false));
                        }
                        catch (const std::exception& e)
                        {
                            s2->SetBannerText(L"Launch error: " + Widen(e.what()), true);
                        }
                    }
                    winrt::uninit_apartment();
                }).detach();
            });
            Grid::SetColumn(launchBtn, 3);
            rowGrid.Children().Append(launchBtn);

            if (!isSystem)
            {
                Button delBtn;
                delBtn.Content(box_value(L"Uninstall"));
                delBtn.VerticalAlignment(VerticalAlignment::Center);
                delBtn.Click([weakSelf, pkgW](IInspectable const&, RoutedEventArgs const&) {
                    auto s = weakSelf.lock();
                    if (!s) return;
                    s->SetBannerText(L"Uninstalling " + pkgW + L"...");
                    std::thread([weakSelf, pkgW] {
                        winrt::init_apartment(apartment_type::multi_threaded);
                        if (auto s2 = weakSelf.lock())
                        {
                            try
                            {
                                JsonObject req;
                                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"uninstall"));
                                req.SetNamedValue(L"packageName", JsonValue::CreateStringValue(pkgW));
                                const auto r = s2->CallDaemon(req, std::chrono::seconds(90));
                                s2->SetBannerText(
                                    r.GetNamedBoolean(L"ok", false)
                                        ? (L"Uninstalled " + pkgW)
                                        : (L"Uninstall failed: " + std::wstring(r.GetNamedString(L"error", L"").c_str())),
                                    !r.GetNamedBoolean(L"ok", false));
                            }
                            catch (const std::exception& e)
                            {
                                s2->SetBannerText(L"Uninstall error: " + Widen(e.what()), true);
                            }
                            s2->LoadTabAsync("apps");
                        }
                        winrt::uninit_apartment();
                    }).detach();
                });
                Grid::SetColumn(delBtn, 4);
                rowGrid.Children().Append(delBtn);
            }

            rowBox.Child(rowGrid);
            appsBody.Children().Append(rowBox);
        }
    }
    else
    {
        appsBody.Children().Append(MakeMutedLine(L"Unable to query installed Android apps from wsa-daemon."));
    }
    m_pageHost.Children().Append(appsCard);
}

void SettingsWindow::RenderPerformanceTab(
    const JsonObject& settingsResp, const JsonObject& memResp, const JsonObject& gmsResp)
{
    if (!m_pageHost) return;
    m_pageHost.Children().Clear();
    m_pageHost.Children().Append(MakePageHeader(L"Performance, VM Resources & Memory Governance"));

    auto weakSelf = weak_from_this();

    // Card 1: Live Telemetry
    auto [teleCard, teleBody] = MakeCard(
        L"Live Host & Guest Memory / VRAM Telemetry",
        L"Real-time WHP virtio-balloon reclamation, host crosvm Working Set, GPU zero-copy VRAM, and guest zram0 usage.");

    const double wsMb = memResp.GetNamedNumber(L"crosvmWorkingSetMb", 0.0);
    const double privMb = memResp.GetNamedNumber(L"crosvmPrivateMb", 0.0);
    const double balloonMb = memResp.GetNamedNumber(L"balloonActualMb", 0.0);
    const double guestTotalMb = memResp.GetNamedNumber(L"guestTotalMb", 0.0);
    const double guestAvailMb = memResp.GetNamedNumber(L"guestAvailableMb", 0.0);
    const double zramUsedMb = gmsResp.GetNamedNumber(L"zramUsedKb", 0.0) / 1024.0;
    const double zramTotMb = gmsResp.GetNamedNumber(L"zramTotalKb", 0.0) / 1024.0;
    const double vramMb = m_deps.zeroCopyHub ? m_deps.zeroCopyHub->QueryLocalVramUsageMB() : 0.0;
    const std::wstring gpuName = m_deps.zeroCopyHub
        ? Widen(m_deps.zeroCopyHub->AdapterDescription())
        : std::wstring(settingsResp.GetNamedString(L"uiAdapter", L"Hardware GPU").c_str());

    teleBody.Children().Append(MakeMutedLine(
        L"Host crosvm RAM:  Working Set = " + FormatFixed(wsMb, 1) + L" MiB   |   Private Commit = "
        + FormatFixed(privMb, 1) + L" MiB"));
    teleBody.Children().Append(MakeMutedLine(
        L"Guest Memory:  Total = " + FormatFixed(guestTotalMb, 0) + L" MiB   |   Available = "
        + FormatFixed(guestAvailMb, 0) + L" MiB   |   VirtIO-Balloon Reclaimed = "
        + FormatFixed(balloonMb, 1) + L" MiB"));
    teleBody.Children().Append(MakeMutedLine(
        L"GPU Zero-Copy:  " + (gpuName.empty() ? L"DXGI Hardware Adapter" : gpuName)
        + L"   |   Local VRAM Usage = " + FormatFixed(vramMb, 1) + L" MiB"));
    teleBody.Children().Append(MakeMutedLine(
        L"Guest zram0 Swap:  Used = " + FormatFixed(zramUsedMb, 1) + L" MiB / "
        + FormatFixed(zramTotMb, 0) + L" MiB"));

    StackPanel teleBtns;
    teleBtns.Orientation(Orientation::Horizontal);
    teleBtns.Spacing(10);
    Button reclaimBtn;
    reclaimBtn.Content(box_value(L"Reclaim RAM Now"));
    AutomationProperties::SetName(reclaimBtn, L"Reclaim RAM Now");
    reclaimBtn.Click([weakSelf](IInspectable const&, RoutedEventArgs const&) {
        auto s = weakSelf.lock();
        if (!s) return;
        s->SetBannerText(L"Inflating virtio-balloon & trimming crosvm host working set...");
        std::thread([weakSelf] {
            winrt::init_apartment(apartment_type::multi_threaded);
            if (auto s2 = weakSelf.lock())
            {
                try
                {
                    JsonObject req;
                    req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"reclaim"));
                    const auto r = s2->CallDaemon(req, std::chrono::seconds(60));
                    if (r.GetNamedBoolean(L"ok", false))
                    {
                        s2->SetBannerText(
                            L"Reclaimed memory: balloon="
                            + FormatFixed(r.GetNamedNumber(L"balloonActualMb", 0.0), 1)
                            + L" MiB, host crosvm WS="
                            + FormatFixed(r.GetNamedNumber(L"crosvmWorkingSetMb", 0.0), 1) + L" MiB");
                    }
                    else
                    {
                        s2->SetBannerText(
                            L"Reclaim skipped: " + std::wstring(r.GetNamedString(L"error", L"").c_str()),
                            true);
                    }
                }
                catch (const std::exception& e)
                {
                    s2->SetBannerText(L"Reclaim error: " + Widen(e.what()), true);
                }
                s2->LoadTabAsync("performance");
            }
            winrt::uninit_apartment();
        }).detach();
    });
    Button refBtn;
    refBtn.Content(box_value(L"Refresh Metrics"));
    refBtn.Click([weakSelf](IInspectable const&, RoutedEventArgs const&) {
        if (auto s = weakSelf.lock()) s->LoadTabAsync("performance");
    });
    teleBtns.Children().Append(reclaimBtn);
    teleBtns.Children().Append(refBtn);
    teleBody.Children().Append(teleBtns);
    m_pageHost.Children().Append(teleCard);

    // Card 2: VM Resources & Governance Timers
    const uint32_t savedCpus = static_cast<uint32_t>(settingsResp.GetNamedNumber(L"cpus", 4));
    const uint32_t activeCpus = static_cast<uint32_t>(settingsResp.GetNamedNumber(L"activeCpus", 4));
    const uint32_t savedMem = static_cast<uint32_t>(settingsResp.GetNamedNumber(L"memMb", 4096));
    const uint32_t activeMem = static_cast<uint32_t>(settingsResp.GetNamedNumber(L"activeMemMb", 4096));
    const uint32_t idleSec = static_cast<uint32_t>(settingsResp.GetNamedNumber(L"idleReclaimSeconds", 60));
    const uint32_t s1Sec = static_cast<uint32_t>(gmsResp.GetNamedNumber(L"stage1FreezeDelaySec", 30));
    const uint32_t s2Sec = static_cast<uint32_t>(gmsResp.GetNamedNumber(L"stage2DisableDelaySec", 300));
    const bool restartReq = settingsResp.GetNamedBoolean(L"restartRequired", false);

    auto [cfgCard, cfgBody] = MakeCard(
        L"VM Resources & Idle Reclamation Policies",
        L"CPU cores and memory limit persist to settings.json and apply on next WSA restart; idle reclaim and GMS timers apply immediately.");

    if (restartReq)
    {
        cfgBody.Children().Append(MakeBadge(
            L"Pending VM restart (Active: " + std::to_wstring(activeCpus) + L" vCPU / "
                + std::to_wstring(activeMem) + L" MiB  ->  Saved: " + std::to_wstring(savedCpus)
                + L" vCPU / " + std::to_wstring(savedMem) + L" MiB)",
            ColorHelper::FromArgb(255, 120, 53, 15),
            ColorHelper::FromArgb(255, 252, 211, 77)));
    }

    StackPanel resRow;
    resRow.Orientation(Orientation::Horizontal);
    resRow.Spacing(20);

    std::vector<uint32_t> cpuChoices = {2, 4, 6, 8, 12, 16};
    if (std::find(cpuChoices.begin(), cpuChoices.end(), savedCpus) == cpuChoices.end()
        && savedCpus >= 2 && savedCpus <= 16)
    {
        cpuChoices.push_back(savedCpus);
        std::sort(cpuChoices.begin(), cpuChoices.end());
    }
    ComboBox cpuBox;
    cpuBox.Header(box_value(L"Virtual CPU Cores"));
    cpuBox.Width(200);
    AutomationProperties::SetName(cpuBox, L"Virtual CPU Cores");
    int cpuSel = 1;
    for (size_t i = 0; i < cpuChoices.size(); ++i)
    {
        cpuBox.Items().Append(box_value(std::to_wstring(cpuChoices[i]) + L" Cores"));
        if (cpuChoices[i] == savedCpus) cpuSel = static_cast<int>(i);
    }
    cpuBox.SelectedIndex(cpuSel);
    resRow.Children().Append(cpuBox);

    std::vector<uint32_t> memChoices = {2048, 4096, 6144, 8192, 12288, 16384};
    if (std::find(memChoices.begin(), memChoices.end(), savedMem) == memChoices.end()
        && savedMem >= 2048 && savedMem <= 32768)
    {
        memChoices.push_back(savedMem);
        std::sort(memChoices.begin(), memChoices.end());
    }
    ComboBox memBox;
    memBox.Header(box_value(L"Guest Memory Limit"));
    memBox.Width(220);
    AutomationProperties::SetName(memBox, L"Guest Memory Limit");
    int memSel = 1;
    for (size_t i = 0; i < memChoices.size(); ++i)
    {
        memBox.Items().Append(box_value(std::to_wstring(memChoices[i]) + L" MiB"));
        if (memChoices[i] == savedMem) memSel = static_cast<int>(i);
    }
    memBox.SelectedIndex(memSel);
    resRow.Children().Append(memBox);
    cfgBody.Children().Append(resRow);

    StackPanel timerRow;
    timerRow.Orientation(Orientation::Horizontal);
    timerRow.Spacing(16);

    TextBox idleBox;
    idleBox.Header(box_value(L"Idle Reclaim Delay (s, 0=off)"));
    idleBox.Width(200);
    idleBox.Text(std::to_wstring(idleSec));
    AutomationProperties::SetName(idleBox, L"Idle Reclaim Delay Seconds");
    timerRow.Children().Append(idleBox);

    TextBox s1Box;
    s1Box.Header(box_value(L"GMS Stage 1 Freeze (s)"));
    s1Box.Width(190);
    s1Box.Text(std::to_wstring(s1Sec));
    AutomationProperties::SetName(s1Box, L"GMS Stage 1 Freeze Delay Seconds");
    timerRow.Children().Append(s1Box);

    TextBox s2Box;
    s2Box.Header(box_value(L"GMS Stage 2 Disable (s)"));
    s2Box.Width(190);
    s2Box.Text(std::to_wstring(s2Sec));
    AutomationProperties::SetName(s2Box, L"GMS Stage 2 Disable Delay Seconds");
    timerRow.Children().Append(s2Box);
    cfgBody.Children().Append(timerRow);

    Button savePerfBtn;
    savePerfBtn.Content(box_value(L"Save & Apply Performance Settings"));
    AutomationProperties::SetName(savePerfBtn, L"Save Performance Settings");
    savePerfBtn.Click([weakSelf, cpuBox, memBox, idleBox, s1Box, s2Box, cpuChoices, memChoices](
                          IInspectable const&, RoutedEventArgs const&) {
        auto s = weakSelf.lock();
        if (!s) return;
        const int ci = std::clamp(cpuBox.SelectedIndex(), 0, static_cast<int>(cpuChoices.size()) - 1);
        const int mi = std::clamp(memBox.SelectedIndex(), 0, static_cast<int>(memChoices.size()) - 1);
        const uint32_t nextCpus = cpuChoices[static_cast<size_t>(ci)];
        const uint32_t nextMem = memChoices[static_cast<size_t>(mi)];
        uint32_t nextIdle = 60, nextS1 = 30, nextS2 = 300;
        try
        {
            nextIdle = std::stoul(Narrow(idleBox.Text().c_str()));
            nextS1 = std::stoul(Narrow(s1Box.Text().c_str()));
            nextS2 = std::stoul(Narrow(s2Box.Text().c_str()));
        }
        catch (...)
        {
            s->SetBannerText(L"Invalid numeric timer value.", true);
            return;
        }
        if (nextS1 < 1 || nextS1 > 3600 || nextS2 <= nextS1 || nextS2 > 86400)
        {
            s->SetBannerText(L"GMS timers require 1 <= Stage1 < Stage2 <= 86400.", true);
            return;
        }

        s->SetBannerText(L"Saving performance settings...");
        std::thread([weakSelf, nextCpus, nextMem, nextIdle, nextS1, nextS2] {
            winrt::init_apartment(apartment_type::multi_threaded);
            if (auto s2 = weakSelf.lock())
            {
                try
                {
                    JsonObject sReq;
                    sReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"settings_set"));
                    sReq.SetNamedValue(L"cpus", JsonValue::CreateNumberValue(nextCpus));
                    sReq.SetNamedValue(L"memMb", JsonValue::CreateNumberValue(nextMem));
                    sReq.SetNamedValue(L"idleReclaimSeconds", JsonValue::CreateNumberValue(nextIdle));
                    const auto sr = s2->CallDaemon(sReq, std::chrono::seconds(20));
                    if (!sr.GetNamedBoolean(L"ok", false))
                    {
                        s2->SetBannerText(
                            L"Settings rejected: " + std::wstring(sr.GetNamedString(L"error", L"").c_str()),
                            true);
                        winrt::uninit_apartment();
                        return;
                    }
                    JsonObject gReq;
                    gReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"gms_control"));
                    gReq.SetNamedValue(L"stage1FreezeDelaySec", JsonValue::CreateNumberValue(nextS1));
                    gReq.SetNamedValue(L"stage2DisableDelaySec", JsonValue::CreateNumberValue(nextS2));
                    const auto gr = s2->CallDaemon(gReq, std::chrono::seconds(20));
                    if (!gr.GetNamedBoolean(L"ok", false))
                    {
                        s2->SetBannerText(
                            L"Saved VM settings, but GMS timer update returned: "
                                + std::wstring(gr.GetNamedString(L"error", L"").c_str()),
                            true);
                    }
                    else
                    {
                        s2->SetBannerText(
                            L"Saved settings (vCPU=" + std::to_wstring(nextCpus)
                            + L", RAM=" + std::to_wstring(nextMem) + L" MiB, Idle="
                            + std::to_wstring(nextIdle) + L"s, GMS=" + std::to_wstring(nextS1)
                            + L"s/" + std::to_wstring(nextS2) + L"s).");
                    }
                }
                catch (const std::exception& e)
                {
                    s2->SetBannerText(L"Save error: " + Widen(e.what()), true);
                }
                s2->LoadTabAsync("performance");
            }
            winrt::uninit_apartment();
        }).detach();
    });
    cfgBody.Children().Append(savePerfBtn);
    m_pageHost.Children().Append(cfgCard);
}

void SettingsWindow::RenderSystemTab(
    const JsonObject& statusResp,
    const JsonObject& settingsResp,
    const JsonObject& netResp,
    const JsonObject& audioResp,
    const JsonObject& sharedResp)
{
    if (!m_pageHost) return;
    m_pageHost.Children().Clear();
    m_pageHost.Children().Append(MakePageHeader(L"Desktop Integration, Network, Audio & Diagnostics"));

    auto weakSelf = weak_from_this();

    // Card 1: Window Mode
    const std::string curMode = Narrow(settingsResp.GetNamedString(L"windowMode", L"tablet").c_str());
    auto [modeCard, modeBody] = MakeCard(
        L"Default Android Window Mode",
        L"Switch between native Tablet 2-Pane Landscape (1120x760dp ActivityEmbedding) and Phone Compact Portrait (412x840dp).");

    StackPanel modeRow;
    modeRow.Orientation(Orientation::Horizontal);
    modeRow.Spacing(14);
    ComboBox modeBox;
    modeBox.Width(336);
    modeBox.Items().Append(box_value(L"Tablet (2-Pane Landscape 1120x760dp)"));
    modeBox.Items().Append(box_value(L"Phone (Compact Portrait 412x840dp)"));
    modeBox.SelectedIndex(curMode == "phone" ? 1 : 0);
    AutomationProperties::SetName(modeBox, L"Default Window Mode");
    modeRow.Children().Append(modeBox);

    CheckBox applyOpenChk;
    applyOpenChk.Content(box_value(L"Resize open windows now"));
    applyOpenChk.IsThreeState(false);
    applyOpenChk.IsChecked(Windows::Foundation::IReference<bool>{true});
    applyOpenChk.VerticalAlignment(VerticalAlignment::Center);
    modeRow.Children().Append(applyOpenChk);

    Button applyModeBtn;
    applyModeBtn.Content(box_value(L"Apply Mode"));
    AutomationProperties::SetName(applyModeBtn, L"Apply Window Mode");
    applyModeBtn.Click([weakSelf, modeBox, applyOpenChk](IInspectable const&, RoutedEventArgs const&) {
        auto s = weakSelf.lock();
        if (!s) return;
        const std::string nextMode = (modeBox.SelectedIndex() == 1) ? "phone" : "tablet";
        const bool applyOpen = applyOpenChk.IsChecked() && applyOpenChk.IsChecked().Value();
        s->SetBannerText(L"Applying window mode: " + Widen(nextMode) + L"...");
        std::thread([weakSelf, nextMode, applyOpen] {
            winrt::init_apartment(apartment_type::multi_threaded);
            if (auto s2 = weakSelf.lock())
            {
                try
                {
                    JsonObject req;
                    req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"settings_set"));
                    req.SetNamedValue(L"windowMode", JsonValue::CreateStringValue(winrt::to_hstring(nextMode)));
                    req.SetNamedValue(L"applyOpen", JsonValue::CreateBooleanValue(applyOpen));
                    const auto r = s2->CallDaemon(req, std::chrono::seconds(45));
                    if (r.GetNamedBoolean(L"ok", false))
                    {
                        if (s2->m_deps.onWindowModeChanged)
                        {
                            s2->m_deps.onWindowModeChanged(nextMode);
                        }
                        s2->SetBannerText(L"Window mode updated to " + Widen(nextMode) + L".");
                    }
                    else
                    {
                        s2->SetBannerText(
                            L"Window mode failed: " + std::wstring(r.GetNamedString(L"error", L"").c_str()),
                            true);
                    }
                }
                catch (const std::exception& e)
                {
                    s2->SetBannerText(L"Window mode error: " + Widen(e.what()), true);
                }
                s2->LoadTabAsync("system");
            }
            winrt::uninit_apartment();
        }).detach();
    });
    modeRow.Children().Append(applyModeBtn);
    modeBody.Children().Append(modeRow);
    m_pageHost.Children().Append(modeCard);

    // Card 2: Shared Folder
    const std::wstring activeShared = sharedResp.GetNamedString(L"hostRoot", L"").c_str();
    const std::wstring savedShared = settingsResp.GetNamedString(L"sharedDir", L"").c_str();
    auto [sharedCard, sharedBody] = MakeCard(
        L"Scoped Windows Shared Folder",
        L"Bidirectionally synced between Windows and Android /Download/WindowsShared (DocumentsProvider).");
    sharedBody.Children().Append(MakeMutedLine(
        L"Active Shared Folder:  " + (activeShared.empty() ? L"(inactive)" : activeShared)));

    Grid sharedGrid;
    ColumnDefinition sc0, sc1, sc2, sc3;
    sc0.Width(GridLengthHelper::FromValueAndType(1.0, GridUnitType::Star));
    sc1.Width(GridLengthHelper::Auto());
    sc2.Width(GridLengthHelper::Auto());
    sc3.Width(GridLengthHelper::Auto());
    sharedGrid.ColumnDefinitions().Append(sc0);
    sharedGrid.ColumnDefinitions().Append(sc1);
    sharedGrid.ColumnDefinitions().Append(sc2);
    sharedGrid.ColumnDefinitions().Append(sc3);

    TextBox sharedBox;
    sharedBox.Text(savedShared.empty() ? activeShared : savedShared);
    AutomationProperties::SetName(sharedBox, L"Shared Folder Path");
    Grid::SetColumn(sharedBox, 0);
    sharedGrid.Children().Append(sharedBox);

    Button saveSharedBtn;
    saveSharedBtn.Content(box_value(L"Save Path"));
    saveSharedBtn.Margin(Thickness{8, 0, 0, 0});
    saveSharedBtn.Click([weakSelf, sharedBox](IInspectable const&, RoutedEventArgs const&) {
        auto s = weakSelf.lock();
        if (!s) return;
        const std::wstring p = sharedBox.Text().c_str();
        std::thread([weakSelf, p] {
            winrt::init_apartment(apartment_type::multi_threaded);
            if (auto s2 = weakSelf.lock())
            {
                try
                {
                    JsonObject req;
                    req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"settings_set"));
                    req.SetNamedValue(L"sharedDir", JsonValue::CreateStringValue(p));
                    const auto r = s2->CallDaemon(req, std::chrono::seconds(15));
                    s2->SetBannerText(
                        r.GetNamedBoolean(L"ok", false)
                            ? (L"Saved shared folder path (applies on next restart): " + p)
                            : (L"Invalid path: " + std::wstring(r.GetNamedString(L"error", L"").c_str())),
                        !r.GetNamedBoolean(L"ok", false));
                }
                catch (const std::exception& e)
                {
                    s2->SetBannerText(L"Shared folder save error: " + Widen(e.what()), true);
                }
                s2->LoadTabAsync("system");
            }
            winrt::uninit_apartment();
        }).detach();
    });
    Grid::SetColumn(saveSharedBtn, 1);
    sharedGrid.Children().Append(saveSharedBtn);

    Button openSharedBtn;
    openSharedBtn.Content(box_value(L"Open Folder"));
    openSharedBtn.Margin(Thickness{8, 0, 0, 0});
    openSharedBtn.Click([weakSelf, activeShared](IInspectable const&, RoutedEventArgs const&) {
        if (!activeShared.empty())
        {
            ::ShellExecuteW(nullptr, L"open", activeShared.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            if (auto s = weakSelf.lock()) s->SetBannerText(L"Opened shared folder: " + activeShared);
        }
    });
    Grid::SetColumn(openSharedBtn, 2);
    sharedGrid.Children().Append(openSharedBtn);

    Button syncSharedBtn;
    syncSharedBtn.Content(box_value(L"Sync Now"));
    syncSharedBtn.Margin(Thickness{8, 0, 0, 0});
    syncSharedBtn.Click([weakSelf](IInspectable const&, RoutedEventArgs const&) {
        auto s = weakSelf.lock();
        if (!s) return;
        s->SetBannerText(L"Synchronizing WindowsShared folder...");
        std::thread([weakSelf] {
            winrt::init_apartment(apartment_type::multi_threaded);
            if (auto s2 = weakSelf.lock())
            {
                try
                {
                    JsonObject req;
                    req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"shared_sync"));
                    const auto r = s2->CallDaemon(req, std::chrono::seconds(60));
                    s2->SetBannerText(
                        r.GetNamedBoolean(L"ok", false)
                            ? L"Shared folder synchronized cleanly."
                            : L"Shared folder sync failed.",
                        !r.GetNamedBoolean(L"ok", false));
                }
                catch (const std::exception& e)
                {
                    s2->SetBannerText(L"Sync error: " + Widen(e.what()), true);
                }
            }
            winrt::uninit_apartment();
        }).detach();
    });
    Grid::SetColumn(syncSharedBtn, 3);
    sharedGrid.Children().Append(syncSharedBtn);
    sharedBody.Children().Append(sharedGrid);
    m_pageHost.Children().Append(sharedCard);

    // Card 3: Network & Proxy Status
    bool linkUp = netResp.GetNamedBoolean(L"hostOnline", true);
    if (netResp.HasKey(L"virtioNet"))
    {
        try
        {
            const auto vn = netResp.GetNamedObject(L"virtioNet");
            linkUp = vn.GetNamedBoolean(L"link_up", linkUp);
        }
        catch (...)
        {
        }
    }
    const std::wstring proxyMode = netResp.GetNamedString(L"proxyMode", L"auto").c_str();
    const bool proxyApplied = netResp.GetNamedBoolean(L"appliedProxyEnabled", false);
    const std::wstring proxyTarget = netResp.GetNamedString(L"appliedProxyTarget", L"").c_str();
    std::wstring dnsMode = L"auto";
    std::wstring dnsList;
    if (netResp.HasKey(L"slirpDns"))
    {
        try
        {
            const auto sd = netResp.GetNamedObject(L"slirpDns");
            if (sd.GetNamedBoolean(L"override", false)) dnsMode = L"manual";
            if (sd.HasKey(L"active_dns_servers"))
            {
                const auto dArr = sd.GetNamedArray(L"active_dns_servers");
                for (uint32_t i = 0; i < dArr.Size(); ++i)
                {
                    if (i > 0) dnsList += L", ";
                    dnsList += dArr.GetStringAt(i).c_str();
                }
            }
        }
        catch (...)
        {
        }
    }
    if (dnsList.empty() && netResp.HasKey(L"hostDnsServers"))
    {
        const auto dArr = netResp.GetNamedArray(L"hostDnsServers");
        for (uint32_t i = 0; i < dArr.Size(); ++i)
        {
            if (i > 0) dnsList += L", ";
            dnsList += dArr.GetStringAt(i).c_str();
        }
    }
    auto [netCard, netBody] = MakeCard(
        L"Network & Proxy Status",
        L"Dynamic host route/DNS tracking via libslirp and scoped AF_VSOCK proxy forwarding.");
    StackPanel netRow;
    netRow.Orientation(Orientation::Horizontal);
    netRow.Spacing(10);
    netRow.Children().Append(MakeBadge(
        linkUp ? L"Link: UP" : L"Link: DOWN",
        linkUp ? ColorHelper::FromArgb(255, 20, 83, 45) : ColorHelper::FromArgb(255, 127, 29, 29),
        linkUp ? ColorHelper::FromArgb(255, 134, 239, 172) : ColorHelper::FromArgb(255, 252, 165, 165)));
    std::wstring proxyDesc = proxyMode;
    if (proxyApplied && !proxyTarget.empty())
    {
        proxyDesc += L" (" + proxyTarget + L")";
    }
    else if (!proxyApplied && proxyMode == L"auto")
    {
        proxyDesc += L" (direct)";
    }
    TextBlock netTxt = MakeMutedLine(
        L"DNS (" + dnsMode + L"): " + (dnsList.empty() ? L"(none)" : dnsList)
        + L"   |   Proxy: " + proxyDesc);
    netTxt.VerticalAlignment(VerticalAlignment::Center);
    netRow.Children().Append(netTxt);
    netBody.Children().Append(netRow);
    m_pageHost.Children().Append(netCard);

    // Card 4: Audio Endpoint Status
    const bool audioEnabled = audioResp.GetNamedBoolean(
        L"audioEnabled", statusResp.GetNamedBoolean(L"audioEnabled", true));
    const bool captureEnabled = audioResp.GetNamedBoolean(
        L"audioCaptureEnabled", statusResp.GetNamedBoolean(L"audioCaptureEnabled", true));
    const std::wstring backend = audioResp.GetNamedString(L"backend", L"winaudio").c_str();
    const bool noopRender = audioResp.GetNamedBoolean(L"forced_noop_render", false);
    const bool noopCapture = audioResp.GetNamedBoolean(L"forced_noop_capture", false);
    const std::wstring renderState = audioResp.GetNamedString(L"render_state", L"idle").c_str();
    const std::wstring renderDev = audioResp.GetNamedString(L"render_endpoint_name", L"").c_str();
    const std::wstring captureState = audioResp.GetNamedString(L"capture_state", L"idle").c_str();
    auto [audioCard, audioBody] = MakeCard(
        L"Audio Endpoint (virtio-snd -> Windows WASAPI)",
        L"Native low-latency playback and microphone capture with live endpoint hot-rebind.");
    StackPanel audioRow;
    audioRow.Orientation(Orientation::Horizontal);
    audioRow.Spacing(12);
    audioRow.Children().Append(MakeBadge(
        audioEnabled ? (L"Backend: " + backend) : L"Audio Disabled",
        audioEnabled ? ColorHelper::FromArgb(255, 20, 83, 45) : ColorHelper::FromArgb(255, 51, 65, 85),
        audioEnabled ? ColorHelper::FromArgb(255, 134, 239, 172) : ColorHelper::FromArgb(255, 203, 213, 225)));
    std::wstring audioSummary = L"Render: " + (noopRender ? std::wstring(L"noop") : renderState);
    if (!renderDev.empty()) audioSummary += L" (" + renderDev + L")";
    audioSummary += L"   |   Mic: "
        + (!captureEnabled ? std::wstring(L"disabled")
                           : (noopCapture ? std::wstring(L"noop") : captureState));
    TextBlock audioTxt = MakeMutedLine(audioSummary);
    audioTxt.VerticalAlignment(VerticalAlignment::Center);
    audioRow.Children().Append(audioTxt);

    Button rebindBtn;
    rebindBtn.Content(box_value(L"Rebind Audio Endpoint"));
    AutomationProperties::SetName(rebindBtn, L"Rebind Audio Endpoint");
    rebindBtn.Click([weakSelf](IInspectable const&, RoutedEventArgs const&) {
        auto s = weakSelf.lock();
        if (!s) return;
        s->SetBannerText(L"Rebinding Windows WASAPI audio endpoints...");
        std::thread([weakSelf] {
            winrt::init_apartment(apartment_type::multi_threaded);
            if (auto s2 = weakSelf.lock())
            {
                try
                {
                    JsonObject req;
                    req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"audio_rebind"));
                    const auto r = s2->CallDaemon(req, std::chrono::seconds(15));
                    s2->SetBannerText(
                        r.GetNamedBoolean(L"ok", false)
                            ? L"Audio endpoints rebound cleanly."
                            : (L"Audio rebind failed: " + std::wstring(r.GetNamedString(L"error", L"").c_str())),
                        !r.GetNamedBoolean(L"ok", false));
                }
                catch (const std::exception& e)
                {
                    s2->SetBannerText(L"Audio rebind error: " + Widen(e.what()), true);
                }
                s2->LoadTabAsync("system");
            }
            winrt::uninit_apartment();
        }).detach();
    });
    audioRow.Children().Append(rebindBtn);
    audioBody.Children().Append(audioRow);
    m_pageHost.Children().Append(audioCard);

    // Card 5: Diagnostics & System Info
    const uint32_t minor = static_cast<uint32_t>(statusResp.GetNamedNumber(L"protocolMinor", 11));
    const std::wstring abis = statusResp.GetNamedString(L"guestSupportedAbis", L"x86_64").c_str();
    const bool osRo = statusResp.GetNamedBoolean(L"osReadOnly", true);
    const std::wstring logDir = settingsResp.GetNamedString(L"logDir", L"").c_str();

    auto [diagCard, diagBody] = MakeCard(
        L"System Information & Diagnostic Log Export",
        L"Export a sanitized .zip bundle containing host/guest logs and live JSON telemetry (excludes private keys, images, and user data).");
    diagBody.Children().Append(MakeMutedLine(
        L"Protocol: v1." + std::to_wstring(minor)
        + L"   |   ABIs: " + abis
        + L"   |   OS Disk: " + (osRo ? L"Read-Only EROFS" : L"Writable")
        + L"   |   Logs: " + logDir));

    StackPanel diagBtns;
    diagBtns.Orientation(Orientation::Horizontal);
    diagBtns.Spacing(10);
    Button exportBtn;
    exportBtn.Content(box_value(L"Export Diagnostic Logs (.zip)"));
    AutomationProperties::SetName(exportBtn, L"Export Diagnostic Logs");
    exportBtn.Click([weakSelf](IInspectable const&, RoutedEventArgs const&) {
        auto s = weakSelf.lock();
        if (!s) return;
        s->SetBannerText(L"Exporting sanitized diagnostic bundle...");
        std::thread([weakSelf] {
            winrt::init_apartment(apartment_type::multi_threaded);
            if (auto s2 = weakSelf.lock())
            {
                try
                {
                    JsonObject req;
                    req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"export_diagnostics"));
                    const auto r = s2->CallDaemon(req, std::chrono::seconds(30));
                    if (r.GetNamedBoolean(L"ok", false))
                    {
                        const std::wstring zp = r.GetNamedString(L"zipPath", L"").c_str();
                        const uint32_t cnt = static_cast<uint32_t>(r.GetNamedNumber(L"entryCount", 0));
                        s2->SetBannerText(
                            L"Exported diagnostics (" + std::to_wstring(cnt) + L" files) -> " + zp);
                    }
                    else
                    {
                        s2->SetBannerText(
                            L"Export failed: " + std::wstring(r.GetNamedString(L"error", L"").c_str()),
                            true);
                    }
                }
                catch (const std::exception& e)
                {
                    s2->SetBannerText(L"Export error: " + Widen(e.what()), true);
                }
            }
            winrt::uninit_apartment();
        }).detach();
    });
    diagBtns.Children().Append(exportBtn);

    Button openLogsBtn;
    openLogsBtn.Content(box_value(L"Open Logs Folder"));
    openLogsBtn.Click([logDir](IInspectable const&, RoutedEventArgs const&) {
        if (!logDir.empty())
        {
            ::ShellExecuteW(nullptr, L"open", logDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    });
    diagBtns.Children().Append(openLogsBtn);

    Button refSysBtn;
    refSysBtn.Content(box_value(L"Refresh"));
    refSysBtn.Click([weakSelf](IInspectable const&, RoutedEventArgs const&) {
        if (auto s = weakSelf.lock()) s->LoadTabAsync("system");
    });
    diagBtns.Children().Append(refSysBtn);
    diagBody.Children().Append(diagBtns);
    m_pageHost.Children().Append(diagCard);
}

JsonObject SettingsWindow::CaptureTabScreenshot(
    const std::string& tab, const std::filesystem::path& outPath)
{
    const std::string norm = NormalizeTab(tab);
    auto loadedPromise = std::make_shared<std::promise<void>>();
    auto loadedFut = loadedPromise->get_future();

    auto weakSelf = weak_from_this();
    auto uiReady = std::make_shared<std::promise<void>>();
    auto uiReadyFut = uiReady->get_future();

    if (!m_deps.dispatcher.TryEnqueue([weakSelf, norm, loadedPromise, uiReady] {
            try
            {
                if (auto s = weakSelf.lock())
                {
                    if (!s->m_open.load(std::memory_order_acquire) || !s->m_window)
                    {
                        s->ShowOrActivate(norm);
                    }
                    else
                    {
                        s->m_suppressControlEvents.store(true, std::memory_order_release);
                        if (norm == "addons") s->m_nav.SelectedItem(s->m_navAddons);
                        else if (norm == "apps") s->m_nav.SelectedItem(s->m_navApps);
                        else if (norm == "performance") s->m_nav.SelectedItem(s->m_navPerf);
                        else if (norm == "system") s->m_nav.SelectedItem(s->m_navSystem);
                        s->m_suppressControlEvents.store(false, std::memory_order_release);
                        s->m_window.Activate();
                    }
                    s->LoadTabAsync(norm, loadedPromise);
                }
                else
                {
                    loadedPromise->set_value();
                }
            }
            catch (...)
            {
                try { loadedPromise->set_value(); } catch (...) {}
            }
            uiReady->set_value();
        }))
    {
        JsonObject err;
        err.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
        err.SetNamedValue(L"error", JsonValue::CreateStringValue(L"UI dispatcher enqueue failed"));
        return err;
    }

    uiReadyFut.wait_for(std::chrono::seconds(5));
    loadedFut.wait_for(std::chrono::seconds(15));
    // Give XAML layout & BitmapImage decode a brief settle window before RenderTargetBitmap.
    std::this_thread::sleep_for(std::chrono::milliseconds(350));

    auto shotPromise = std::make_shared<std::promise<JsonObject>>();
    auto shotFut = shotPromise->get_future();
    if (!m_deps.dispatcher.TryEnqueue([weakSelf, outPath, shotPromise] {
            auto s = weakSelf.lock();
            if (!s || !s->m_open.load(std::memory_order_acquire) || !s->m_rootGrid)
            {
                JsonObject err;
                err.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
                err.SetNamedValue(L"error", JsonValue::CreateStringValue(L"SettingsWindow not open"));
                shotPromise->set_value(err);
                return;
            }
            s->m_rootGrid.UpdateLayout();
            RenderElementToPngAsync(s->m_rootGrid, outPath, shotPromise);
        }))
    {
        JsonObject err;
        err.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
        err.SetNamedValue(L"error", JsonValue::CreateStringValue(L"UI dispatcher enqueue failed for capture"));
        return err;
    }

    if (shotFut.wait_for(std::chrono::seconds(15)) != std::future_status::ready)
    {
        JsonObject err;
        err.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
        err.SetNamedValue(L"error", JsonValue::CreateStringValue(L"timed out capturing settings screenshot"));
        return err;
    }
    auto res = shotFut.get();
    res.SetNamedValue(L"tab", JsonValue::CreateStringValue(winrt::to_hstring(norm)));
    return res;
}
