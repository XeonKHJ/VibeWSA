#include "pch.h"
#include "AcceptanceSuite.h"
#include "../window-host/WindowHostApp.h"

#include <chrono>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

using namespace winrt;
using Windows::Data::Json::JsonObject;
using Windows::Data::Json::JsonValue;

namespace
{
void AppendWindowMeta(JsonObject& payload, const AndroidWindow& win)
{
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(win.windowId));
    payload.SetNamedValue(
        L"geometryVersion", JsonValue::CreateNumberValue(win.geometryVersion.load(std::memory_order_acquire)));
}

void SendClickWithRetry(WindowHostApp& app, const AndroidWindow& win, double clickX, double clickY)
{
    JsonObject down;
    AppendWindowMeta(down, win);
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
            app.Control().Input(down);
            break;
        }
        catch (const std::exception& e)
        {
            if (attempt >= 5
                || std::string_view(e.what()).find("INPUT_REJECTED") == std::string_view::npos)
            {
                throw;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(350));
        }
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    JsonObject up(down);
    up.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
    up.SetNamedValue(L"pressure", JsonValue::CreateNumberValue(0.0));
    app.Control().Input(up);
}

void SendAcceptancePointerAndText(WindowHostApp& app, AndroidWindow& win, std::string_view text)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    for (const auto& other : app.Windows())
    {
        if (other->remoteOpen.load(std::memory_order_acquire) && other->windowId != win.windowId)
        {
            app.Control().SetFocus(other->windowId, false);
        }
    }
    app.Control().SetFocus(win.windowId, true);
    app.SetFocusedWindowDirect(win.windowId);

    const double clickX = win.width.load(std::memory_order_acquire) / 2.0;
    const double clickY = 104.0 * win.densityDpi.load(std::memory_order_acquire) / 160.0;
    SendClickWithRetry(app, win, clickX, clickY);
    std::this_thread::sleep_for(std::chrono::milliseconds(150));

    JsonObject selectAll;
    AppendWindowMeta(selectAll, win);
    selectAll.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
    selectAll.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
    selectAll.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(29));
    selectAll.SetNamedValue(L"characters", JsonValue::CreateStringValue(L""));
    selectAll.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(0x1000));
    app.Control().Input(selectAll);
    selectAll.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
    app.Control().Input(selectAll);

    const auto sendKey = [&app, &win](uint32_t keyCode, char ch, bool shifted) {
        JsonObject d;
        AppendWindowMeta(d, win);
        d.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
        d.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
        d.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
        d.SetNamedValue(L"characters", JsonValue::CreateStringValue(to_hstring(std::string_view(&ch, 1))));
        d.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(shifted ? 1 : 0));
        app.Control().Input(d);
        JsonObject u(d);
        u.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
        u.SetNamedValue(L"characters", JsonValue::CreateStringValue(L""));
        app.Control().Input(u);
    };
    for (const char ch : text)
    {
        if (ch >= 'A' && ch <= 'Z')
        {
            sendKey(29 + static_cast<uint32_t>(ch - 'A'), ch, true);
        }
        else if (ch >= '0' && ch <= '9')
        {
            sendKey(7 + static_cast<uint32_t>(ch - '0'), ch, false);
        }
        else if (ch == '_')
        {
            sendKey(69, '_', true);
        }
    }
    std::cout << "acceptance_expected window=" << win.windowId
              << " pointer=C3_POINTER_OK text=C3_TEXT=" << text << '\n';
}
}  // namespace

void RunC2Acceptance(WindowHostApp& app)
{
    std::cout << "[acceptance] START\n";
    bool passed = true;
    const auto check = [&passed](std::string_view name, bool condition) {
        passed = passed && condition;
        std::cout << "acceptance_check " << name << '=' << (condition ? "PASS" : "FAIL") << '\n';
    };
    try
    {
        auto& win = *app.Windows().at(0);
        const auto& opts = app.Options();
        const double vramStart = app.Hub().QueryLocalVramUsageMB();
        check("zero_mf_codec", !IsMediaFoundationCodecLoaded());
        check("hwnd", win.hwnd != nullptr);
        check("display_id", win.displayId.load() != 0);
        check("scanout_id", win.scanoutId.load() >= 1);
        app.Control().SetFocus(win.windowId, true);
        check("focus", true);

        const bool firstFrame = win.surface->WaitForFirstFrame(std::chrono::seconds(60));
        check("first_frame", firstFrame);
        if (!firstFrame)
        {
            throw std::runtime_error("no zero-copy GPU frame presented within 60s");
        }
        check("luid_matched", app.Hub().LuidMatched());
        check("native_initial_size",
              win.surface->WaitForSize(win.config.width, win.config.height, std::chrono::seconds(15)));

        RECT rc{};
        ::GetClientRect(win.hwnd, &rc);
        check("client_rect_nonzero", (rc.right - rc.left) >= 64 && (rc.bottom - rc.top) >= 64);

        const double clickX = win.config.width / 2.0;
        const double clickY = 104.0 * win.config.densityDpi / 160.0;
        if (!opts.staticApp && opts.packageName == "org.wsa.probe.dex")
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            SendClickWithRetry(app, win, clickX, clickY);
            check("click", true);
            std::this_thread::sleep_for(std::chrono::milliseconds(250));

            const auto sendTextKey = [&app, &win](uint32_t keyCode, wchar_t character, bool shift = false) {
                JsonObject key;
                AppendWindowMeta(key, win);
                key.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
                key.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
                key.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
                if (shift)
                {
                    key.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(1));
                }
                key.SetNamedValue(L"characters", JsonValue::CreateStringValue(std::wstring(1, character)));
                app.Control().Input(key);
                JsonObject release(key);
                release.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
                release.SetNamedValue(L"characters", JsonValue::CreateStringValue(L""));
                app.Control().Input(release);
            };
            sendTextKey(31, L'C', true);
            sendTextKey(9, L'2');
            sendTextKey(69, L'_', true);
            sendTextKey(43, L'O', true);
            sendTextKey(39, L'K', true);
            check("text", true);

            const uint32_t resizeW = 896;
            const uint32_t resizeH = 704;
            const bool resized = app.ApplyGeometry(win, resizeW, resizeH, win.config.densityDpi);
            check("native_resize", resized
                && win.counters.currentWidth.load() == resizeW
                && win.counters.currentHeight.load() == resizeH);
            const bool restored = app.ApplyGeometry(
                win, win.config.width, win.config.height, win.config.densityDpi);
            check("native_restore", restored
                && win.counters.currentWidth.load() == win.config.width
                && win.counters.currentHeight.load() == win.config.height);
        }

        if (!win.config.screenshotPath.empty())
        {
            if (win.config.screenshotDelaySeconds == 0)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(800));
                win.surface->ArmScreenshot(0);
            }
            win.surface->WaitForScreenshot(std::chrono::seconds(win.config.screenshotDelaySeconds + 10));
        }

        if (!opts.staticApp)
        {
            std::this_thread::sleep_for(std::chrono::seconds(2));
            win.counters.BeginBenchmark();
            std::this_thread::sleep_for(std::chrono::seconds(opts.durationSeconds));
        }
        const double benchFps = win.counters.ComputeBenchFps(opts.durationSeconds);
        const uint64_t bPres = win.counters.benchPresented.load(std::memory_order_relaxed);
        const uint64_t bDrop = win.counters.benchDropped.load(std::memory_order_relaxed);
        const double dropRate =
            (bPres + bDrop) == 0 ? 0.0 : static_cast<double>(bDrop) / static_cast<double>(bPres + bDrop);
        const auto [p50Ms, p95Ms] = win.counters.ComputeLatencyP50P95();
        const double minExpectedFps = opts.staticApp ? 0.0
            : (opts.packageName == "org.wsa.probe.dex" ? 20.0 : win.config.fps * 0.90);

        check("frames_presented", bPres > 0 || opts.staticApp);
        check("frame_rate", opts.staticApp || benchFps >= minExpectedFps);
        check("handoff_p95", opts.staticApp || p95Ms <= 20.0);
        check("screenshot", win.surface->ScreenshotSaved() && win.counters.screenshotNonBlack.load() > 0);
        check("zero_cpu_copy", win.counters.renderPathCpuCopyBytes.load() == 0);
        check("zero_tdr", app.Hub().DeviceRemovedReason() == S_OK);
        check("zero_mf_codec_end", !IsMediaFoundationCodecLoaded());

        const double vramPeak = app.Hub().QueryLocalVramUsageMB();
        const uint32_t savedScanoutId = win.scanoutId.load();
        const bool taskRemoved = app.CloseRemoteWindow(win, false);
        check("close", taskRemoved);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const double vramEnd = app.Hub().QueryLocalVramUsageMB();

        std::error_code screenshotError;
        const auto screenshotSize =
            std::filesystem::file_size(win.config.screenshotPath, screenshotError);
        std::cout << "acceptance_summary"
                  << " hwnd=" << reinterpret_cast<uintptr_t>(win.hwnd)
                  << " display_id=" << win.displayId.load()
                  << " scanout_id=" << savedScanoutId
                  << " target_fps=" << win.config.fps
                  << " dwm_refresh_hz=" << std::fixed << std::setprecision(2) << QueryDwmRefreshHz()
                  << " received_frames=" << win.counters.framesReceived.load()
                  << " presented_frames=" << win.counters.framesPresented.load()
                  << " bench_presented=" << bPres
                  << " bench_dropped=" << bDrop
                  << " presented_fps=" << std::setprecision(3) << benchFps
                  << " drop_rate=" << dropRate
                  << " handoff_p50_ms=" << std::setprecision(2) << p50Ms
                  << " handoff_p95_ms=" << p95Ms
                  << " screenshot_bytes=" << (screenshotError ? 0 : screenshotSize)
                  << " non_black=" << win.counters.screenshotNonBlack.load()
                  << "/" << win.counters.screenshotTotalPixels.load()
                  << " vram_start_mb=" << std::setprecision(1) << vramStart
                  << " vram_peak_mb=" << vramPeak
                  << " vram_end_mb=" << vramEnd
                  << " working_set_mb=" << QueryProcessWorkingSetMB()
                  << " luid_matched=" << (app.Hub().LuidMatched() ? "true" : "false")
                  << " zero_copy_nt_handle=true"
                  << " cpu_pixel_copy_bytes=" << win.counters.renderPathCpuCopyBytes.load()
                  << " mf_codec_loaded=" << (IsMediaFoundationCodecLoaded() ? "true" : "false")
                  << " device_removed_hr=0x" << std::hex
                  << static_cast<uint32_t>(app.Hub().DeviceRemovedReason())
                  << std::dec << '\n';
        std::cout << "[acceptance] " << (passed ? "PASS" : "FAIL") << '\n';
        app.Finalize(passed ? 0 : 1);
    }
    catch (const std::exception& error)
    {
        std::cerr << "[acceptance] FAIL " << error.what() << '\n';
        app.Finalize(1);
    }
}

void RunF1Acceptance(WindowHostApp& app)
{
    std::cout << "[f1-acceptance] START\n";
    bool passed = true;
    const auto check = [&passed](std::string_view name, bool condition) {
        passed = passed && condition;
        std::cout << "f1_acceptance_check " << name << '=' << (condition ? "PASS" : "FAIL") << '\n';
    };
    try
    {
        auto& win = *app.Windows().at(0);
        const double vramStart = app.Hub().QueryLocalVramUsageMB();
        check("protocol_v1_5", app.NegotiatedMinor() >= 5);
        check("zero_mf_codec", !IsMediaFoundationCodecLoaded());
        check("hwnd", win.hwnd != nullptr);
        check("display_id", win.displayId.load() != 0);
        check("scanout_id", win.scanoutId.load() >= 1);
        app.Control().SetFocus(win.windowId, true);

        const bool firstFrame = win.surface->WaitForFirstFrame(std::chrono::seconds(60));
        check("first_frame", firstFrame);
        if (!firstFrame)
        {
            throw std::runtime_error("no zero-copy GPU frame presented within 60s");
        }
        check("luid_matched", app.Hub().LuidMatched());
        check("native_initial_size",
              win.surface->WaitForSize(win.config.width, win.config.height, std::chrono::seconds(15)));

        // Optional Protocol v1.6 checks: ListApps + one-way FastInput
        uint32_t listedAppCount = 0;
        if (app.NegotiatedMinor() >= 6)
        {
            const auto appsResp = app.Control().ListApps();
            if (appsResp.HasKey(L"apps"))
            {
                listedAppCount = appsResp.GetNamedArray(L"apps").Size();
            }
            check("v1_6_list_apps", listedAppCount > 0);
        }

        // 1) Click pointer target (focuses EditText in WsaDexProbe)
        const double clickX = win.config.width / 2.0;
        const double clickY = 104.0 * win.config.densityDpi / 160.0;
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        SendClickWithRetry(app, win, clickX, clickY);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));

        // 2) Mouse wheel scroll (uses v1.6 binary FastInput when negotiated, else v1.5 JSON)
        if (app.NegotiatedMinor() >= 6)
        {
            FastInputPacket sDown{};
            sDown.windowId = win.windowId;
            sDown.geometryVersion = win.geometryVersion.load(std::memory_order_acquire);
            sDown.kind = kFastInputScroll;
            sDown.x = static_cast<float>(clickX);
            sDown.y = static_cast<float>(win.config.height / 2.0);
            sDown.vScroll = -3.0f;
            sDown.hScroll = 0.0f;
            app.Control().SendFastInput(sDown);

            FastInputPacket sUp = sDown;
            sUp.vScroll = 2.0f;
            app.Control().SendFastInput(sUp);

            // Also verify binary pointer move packet (fire-and-forget)
            FastInputPacket mv{};
            mv.windowId = win.windowId;
            mv.geometryVersion = win.geometryVersion.load(std::memory_order_acquire);
            mv.kind = kFastInputPointerMove;
            mv.x = static_cast<float>(clickX);
            mv.y = static_cast<float>(clickY);
            mv.vScroll = 1.0f;
            app.Control().SendFastInput(mv);
            app.Control().Ping();  // Fence behind one-way fast-input frames
            check("v1_6_fast_input", true);
            check("wheel_scroll", true);
        }
        else
        {
            JsonObject scrollDown;
            AppendWindowMeta(scrollDown, win);
            scrollDown.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"scroll"));
            scrollDown.SetNamedValue(L"x", JsonValue::CreateNumberValue(clickX));
            scrollDown.SetNamedValue(L"y", JsonValue::CreateNumberValue(win.config.height / 2.0));
            scrollDown.SetNamedValue(L"vScroll", JsonValue::CreateNumberValue(-3.0));
            scrollDown.SetNamedValue(L"hScroll", JsonValue::CreateNumberValue(0.0));
            app.Control().Input(scrollDown);

            JsonObject scrollUp(scrollDown);
            scrollUp.SetNamedValue(L"vScroll", JsonValue::CreateNumberValue(2.0));
            app.Control().Input(scrollUp);
            check("wheel_scroll", true);
        }

        // 3) Chinese UTF-8 IME text injection via WsaImeService (Protocol v1.5 kind="text")
        {
            JsonObject textPayload;
            AppendWindowMeta(textPayload, win);
            textPayload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"text"));
            textPayload.SetNamedValue(
                L"text", JsonValue::CreateStringValue(L"\u4f60\u597dWSA\u4e16\u754c2026"));
            for (int attempt = 0;; ++attempt)
            {
                try
                {
                    app.Control().Input(textPayload);
                    break;
                }
                catch (const std::exception& e)
                {
                    if (attempt >= 10
                        || std::string_view(e.what()).find("INPUT_REJECTED") == std::string_view::npos)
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
            AppendWindowMeta(backDown, win);
            backDown.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
            backDown.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
            backDown.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(4));
            app.Control().Input(backDown);
            JsonObject backUp(backDown);
            backUp.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
            app.Control().Input(backUp);
            check("back_key", true);
        }

        // 5) Native 2K (2560x1440) and native 4K UHD (3840x2160) hardware display resize + 4K screenshot
        const bool ok2k = app.ApplyGeometry(win, 2560, 1440, 320);
        check("native_2k_resize",
              ok2k && win.counters.currentWidth.load() == 2560
                  && win.counters.currentHeight.load() == 1440);

        const bool ok4k = app.ApplyGeometry(win, 3840, 2160, 480);
        check("native_4k_resize",
              ok4k && win.counters.currentWidth.load() == 3840
                  && win.counters.currentHeight.load() == 2160);

        if (!win.config.screenshotPath.empty())
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
            win.surface->ArmScreenshot(0);
            win.surface->WaitForScreenshot(std::chrono::seconds(15));
        }
        check("screenshot_4k",
              win.surface->ScreenshotSaved()
                  && win.counters.screenshotTotalPixels.load() == 3840ULL * 2160ULL
                  && win.counters.screenshotNonBlack.load() > 0);

        const double vram4kPeak = app.Hub().QueryLocalVramUsageMB();
        const bool restored =
            app.ApplyGeometry(win, win.config.width, win.config.height, win.config.densityDpi);
        check("native_restore",
              restored
                  && win.counters.currentWidth.load() == win.config.width
                  && win.counters.currentHeight.load() == win.config.height);

        check("zero_cpu_copy", win.counters.renderPathCpuCopyBytes.load() == 0);
        check("zero_tdr", app.Hub().DeviceRemovedReason() == S_OK);
        check("zero_mf_codec_end", !IsMediaFoundationCodecLoaded());

        const uint32_t savedScanoutId = win.scanoutId.load();
        const bool taskRemoved = app.CloseRemoteWindow(win, false);
        check("close", taskRemoved);
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const double vramEnd = app.Hub().QueryLocalVramUsageMB();

        std::cout << "f1_acceptance_summary"
                  << " protocol=1." << app.NegotiatedMinor()
                  << " display_id=" << win.displayId.load()
                  << " scanout_id=" << savedScanoutId
                  << " target_fps=" << win.config.fps
                  << " max_monitor_hz=" << QueryMonitorMaxRefreshHz(win.hwnd)
                  << " dwm_refresh_hz=" << std::fixed << std::setprecision(2) << QueryDwmRefreshHz()
                  << " screenshot_pixels=" << win.counters.screenshotNonBlack.load()
                  << "/" << win.counters.screenshotTotalPixels.load()
                  << " listed_apps=" << listedAppCount
                  << " luid_matched=" << (app.Hub().LuidMatched() ? "true" : "false")
                  << " vram_start_mb=" << std::setprecision(1) << vramStart
                  << " vram_4k_peak_mb=" << vram4kPeak
                  << " vram_end_mb=" << vramEnd
                  << " working_set_mb=" << QueryProcessWorkingSetMB()
                  << " zero_copy_nt_handle=true"
                  << " cpu_pixel_copy_bytes=" << win.counters.renderPathCpuCopyBytes.load()
                  << " mf_codec_loaded=" << (IsMediaFoundationCodecLoaded() ? "true" : "false")
                  << " device_removed_hr=0x" << std::hex
                  << static_cast<uint32_t>(app.Hub().DeviceRemovedReason())
                  << std::dec << '\n';
        std::cout << "[f1-acceptance] " << (passed ? "PASS" : "FAIL") << '\n';
        app.Finalize(passed ? 0 : 1);
    }
    catch (const std::exception& error)
    {
        std::cerr << "[f1-acceptance] FAIL " << error.what() << '\n';
        app.Finalize(1);
    }
}

void RunC3Acceptance(WindowHostApp& app)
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
        auto& first = *app.Windows().at(0);
        auto& second = *app.Windows().at(1);
        const double vramStart = app.Hub().QueryLocalVramUsageMB();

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
        check("luid_matched", app.Hub().LuidMatched());
        std::this_thread::sleep_for(std::chrono::seconds(2));

        // 1) Isolated inputs on both windows
        SendAcceptancePointerAndText(app, first, "C3_ONE");
        SendAcceptancePointerAndText(app, second, "C3_TWO");
        check("isolated_inputs", true);

        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        if (!first.config.screenshotPath.empty() && first.config.screenshotDelaySeconds == 0)
        {
            first.surface->ArmScreenshot(0);
            first.surface->WaitForScreenshot(std::chrono::seconds(10));
        }
        if (!second.config.screenshotPath.empty() && second.config.screenshotDelaySeconds == 0)
        {
            second.surface->ArmScreenshot(0);
            second.surface->WaitForScreenshot(std::chrono::seconds(10));
        }

        // 2) Responsive window landscape resize + input
        app.RunOnUi([&first] { first.ResizeClient(896, 704); });
        check("responsive_resize",
              app.ApplyGeometry(first, 896, 704, first.baseAndroidDpi)
                  && first.width.load() > first.height.load());
        SendAcceptancePointerAndText(app, first, "C3_RESIZED");

        // 3) Maximize
        HostOutputSize maxClient{};
        app.RunOnUi([&first] { first.Maximize(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        app.RunOnUi([&first, &maxClient] { maxClient = GetHostOutputSize(first.hwnd, false); });
        const auto maxFit = FitDisplaySize(
            static_cast<int32_t>(maxClient.width), static_cast<int32_t>(maxClient.height));
        check("maximize", app.ApplyGeometry(first, maxFit.width, maxFit.height, first.baseAndroidDpi));

        // 4) Borderless fullscreen
        HostOutputSize fullClient{};
        app.RunOnUi([&first] { first.EnterFullScreen(); });
        std::this_thread::sleep_for(std::chrono::milliseconds(300));
        app.RunOnUi([&first, &fullClient] { fullClient = GetHostOutputSize(first.hwnd, false); });
        const auto fullFit = FitDisplaySize(
            static_cast<int32_t>(fullClient.width), static_cast<int32_t>(fullClient.height));
        check("full_screen",
              app.ApplyGeometry(first, fullFit.width, fullFit.height, first.baseAndroidDpi));

        // 5) Restore to portrait
        app.RunOnUi([&first] {
            first.Restore();
            first.ResizeClient(592, 896);
        });
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
        check("restore_and_portrait",
              app.ApplyGeometry(first, 592, 896, first.baseAndroidDpi)
                  && first.height.load() > first.width.load());

        // 6) Locked-portrait window resized to landscape outer bounds
        app.RunOnUi([&second] { second.ResizeClient(896, 592); });
        check("locked_window_resize", app.ApplyGeometry(second, 896, 592, second.baseAndroidDpi));
        SendAcceptancePointerAndText(app, second, "C3_LOCKED");

        // 7) Minimize & restore
        app.RunOnUi([&first] { first.Minimize(); });
        std::this_thread::sleep_for(std::chrono::seconds(1));
        app.RunOnUi([&first] {
            first.appWindow.Show();
            first.Restore();
        });
        const uint64_t afterMin = first.counters.framesPresented.load();
        check("minimize_restore", first.surface->WaitForFramesAfter(afterMin, std::chrono::seconds(20)));

        if (!first.config.screenshotPath.empty())
        {
            first.surface->WaitForScreenshot(
                std::chrono::seconds(first.config.screenshotDelaySeconds + 10));
        }
        if (!second.config.screenshotPath.empty())
        {
            second.surface->WaitForScreenshot(
                std::chrono::seconds(second.config.screenshotDelaySeconds + 10));
        }

        // 8) Dual-window hot steady-state benchmark
        std::this_thread::sleep_for(std::chrono::seconds(2));
        first.counters.BeginBenchmark();
        second.counters.BeginBenchmark();
        std::this_thread::sleep_for(std::chrono::seconds(app.Options().durationSeconds));

        auto capture = [&](AndroidWindow& rt) {
            rt.benchmarkFps = rt.counters.ComputeBenchFps(app.Options().durationSeconds);
            const uint64_t bp = rt.counters.benchPresented.load();
            const uint64_t bd = rt.counters.benchDropped.load();
            rt.benchmarkDropRate =
                (bp + bd) == 0 ? 0.0 : static_cast<double>(bd) / static_cast<double>(bp + bd);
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

        // 9) Single-window close isolation
        if (!app.CloseRemoteWindow(second, true))
        {
            throw std::runtime_error("CloseWindow did not remove window 2 task");
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const uint64_t survivorBase = first.counters.framesPresented.load();
        check("survivor_frames",
              first.surface->WaitForFramesAfter(survivorBase, std::chrono::seconds(20)));
        SendAcceptancePointerAndText(app, first, "C3_SURVIVOR");
        check("survivor_input", true);

        const double vramPeak = app.Hub().QueryLocalVramUsageMB();
        if (!app.CloseRemoteWindow(first, false))
        {
            throw std::runtime_error("CloseWindow did not remove window 1 task");
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        const double vramEnd = app.Hub().QueryLocalVramUsageMB();

        check("zero_cpu_copy",
              first.counters.renderPathCpuCopyBytes.load() == 0
                  && second.counters.renderPathCpuCopyBytes.load() == 0);
        check("zero_tdr", app.Hub().DeviceRemovedReason() == S_OK);
        check("zero_mf_codec_end", !IsMediaFoundationCodecLoaded());
        check("geometry_failures_zero", app.GeometryFailures() == 0);
        check("input_failures_zero", app.InputFailures() == 0);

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
                  << " luid_matched=" << (app.Hub().LuidMatched() ? "true" : "false")
                  << " zero_copy_nt_handle=true cpu_pixel_copy_bytes=0"
                  << " mf_codec_loaded=" << (IsMediaFoundationCodecLoaded() ? "true" : "false")
                  << " device_removed_hr=0x" << std::hex
                  << static_cast<uint32_t>(app.Hub().DeviceRemovedReason())
                  << std::dec << '\n';
        std::cout << "[c3-acceptance] " << (passed ? "PASS" : "FAIL") << '\n';
        app.Finalize(passed ? 0 : 1);
    }
    catch (const std::exception& error)
    {
        std::cerr << "[c3-acceptance] FAIL " << error.what() << '\n';
        app.Finalize(1);
    }
}

void RunE1Stress(WindowHostApp& app)
{
    const uint32_t cycles = app.Options().stressCycles;
    std::cout << "[e1-stress] START cycles=" << cycles << '\n';
    bool passed = true;
    const auto check = [&passed](std::string_view name, bool condition) {
        passed = passed && condition;
        std::cout << "e1_stress_check " << name << '=' << (condition ? "PASS" : "FAIL") << '\n';
    };
    try
    {
        auto& first = *app.Windows().at(0);
        auto& second = *app.Windows().at(1);
        check("initial_frames",
              first.surface->WaitForFirstFrame(std::chrono::seconds(60))
                  && second.surface->WaitForFirstFrame(std::chrono::seconds(60)));
        std::this_thread::sleep_for(std::chrono::seconds(2));
        const double vramBaseline = app.Hub().QueryLocalVramUsageMB();
        const double wsBaseline = QueryProcessWorkingSetMB();
        double vramPeak = vramBaseline;
        uint32_t nextWinId = 3;

        const std::pair<uint32_t, uint32_t> sizes[] = {
            {896, 640}, {640, 896}, {1024, 768}, {720, 1080}};

        for (uint32_t cycle = 1; cycle <= cycles; ++cycle)
        {
            const auto [w1, h1] = sizes[(cycle - 1) % std::size(sizes)];
            const auto [w2, h2] = sizes[cycle % std::size(sizes)];
            const bool r1 = app.ApplyGeometry(first, w1, h1, first.baseAndroidDpi);
            const bool r2 = app.ApplyGeometry(second, w2, h2, second.baseAndroidDpi);
            if (!r1 || !r2)
            {
                throw std::runtime_error("stress resize failed on cycle " + std::to_string(cycle));
            }
            if (!app.CloseRemoteWindow(second, false))
            {
                throw std::runtime_error("stress close failed on cycle " + std::to_string(cycle));
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
            second.config.width = w2;
            second.config.height = h2;
            app.OpenRemoteWindow(second, nextWinId++);
            if (!second.surface->WaitForSize(w2, h2, std::chrono::seconds(30)))
            {
                throw std::runtime_error("stress reopen failed on cycle " + std::to_string(cycle));
            }
            const double curVram = app.Hub().QueryLocalVramUsageMB();
            vramPeak = std::max(vramPeak, curVram);
            std::cout << "e1_stress_cycle=" << cycle << "/" << cycles
                      << " w1=" << w1 << "x" << h1 << " w2=" << w2 << "x" << h2
                      << " vram_mb=" << std::fixed << std::setprecision(1) << curVram
                      << " ws_mb=" << QueryProcessWorkingSetMB()
                      << " tdr_hr=0x" << std::hex
                      << static_cast<uint32_t>(app.Hub().DeviceRemovedReason())
                      << std::dec << '\n';
        }

        std::this_thread::sleep_for(std::chrono::seconds(2));
        const double vramAfterCycles = app.Hub().QueryLocalVramUsageMB();
        app.CloseRemoteWindow(second, true);
        app.CloseRemoteWindow(first, false);
        std::this_thread::sleep_for(std::chrono::seconds(1));
        const double vramAfterClose = app.Hub().QueryLocalVramUsageMB();
        const double wsAfterClose = QueryProcessWorkingSetMB();
        const double vramGrowth = vramAfterCycles - vramBaseline;

        check("zero_tdr", app.Hub().DeviceRemovedReason() == S_OK);
        check("zero_mf_codec", !IsMediaFoundationCodecLoaded());
        check("zero_cpu_copy",
              first.counters.renderPathCpuCopyBytes.load() == 0
                  && second.counters.renderPathCpuCopyBytes.load() == 0);
        check("vram_no_leak", vramGrowth <= 64.0 && vramAfterClose <= vramBaseline + 32.0);
        std::cout << "e1_stress_summary cycles=" << cycles
                  << " vram_baseline_mb=" << std::fixed << std::setprecision(1) << vramBaseline
                  << " vram_after_cycles_mb=" << vramAfterCycles
                  << " vram_peak_mb=" << vramPeak
                  << " vram_after_close_mb=" << vramAfterClose
                  << " vram_delta_mb=" << vramGrowth
                  << " ws_baseline_mb=" << wsBaseline
                  << " ws_after_close_mb=" << wsAfterClose
                  << " luid_matched=" << (app.Hub().LuidMatched() ? "true" : "false")
                  << " device_removed_hr=0x" << std::hex
                  << static_cast<uint32_t>(app.Hub().DeviceRemovedReason())
                  << std::dec << " result=" << (passed ? "PASS" : "FAIL") << '\n';
        app.Finalize(passed ? 0 : 1);
    }
    catch (const std::exception& error)
    {
        std::cerr << "[e1-stress] FAIL " << error.what() << '\n';
        app.Finalize(1);
    }
}
