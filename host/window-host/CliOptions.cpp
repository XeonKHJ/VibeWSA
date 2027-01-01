#include "pch.h"
#include "CliOptions.h"
#include "../core/PackagePaths.h"
#include "../core/TextUtil.h"

namespace
{
std::wstring_view ConsumeValue(int& index, int argc, wchar_t** argv, std::wstring_view option)
{
    if (index + 1 >= argc)
    {
        throw std::invalid_argument("missing value for " + Narrow(option));
    }
    return argv[++index];
}

uint32_t ParseUInt(std::wstring_view option, std::wstring_view text, uint32_t minimum)
{
    if (text.empty())
    {
        throw std::invalid_argument("invalid " + Narrow(option));
    }
    uint64_t value = 0;
    for (const auto ch : text)
    {
        if (ch < L'0' || ch > L'9')
        {
            throw std::invalid_argument("invalid " + Narrow(option));
        }
        value = value * 10 + static_cast<uint32_t>(ch - L'0');
        if (value > UINT32_MAX)
        {
            throw std::out_of_range(Narrow(option) + " is too large");
        }
    }
    if (value < minimum)
    {
        throw std::out_of_range(Narrow(option) + " is below the supported minimum");
    }
    return static_cast<uint32_t>(value);
}
}  // namespace

CliOptions ParseCliOptions(int argc, wchar_t** argv)
{
    CliOptions result;
    std::wstring hostGuid;
    bool havePackage = false;
    for (int index = 1; index < argc; ++index)
    {
        const std::wstring_view option = argv[index];
        if (option == L"--host-guid")
        {
            hostGuid = std::wstring(ConsumeValue(index, argc, argv, option));
        }
        else if (option == L"--control-pipe")
        {
            result.controlPipePath = std::wstring(ConsumeValue(index, argc, argv, option));
        }
        else if (option == L"--display-ctrl-pipe")
        {
            result.displayCtrlPipePath = std::wstring(ConsumeValue(index, argc, argv, option));
        }
        else if (option == L"--zerocopy-pipe")
        {
            result.zeroCopyPipePath = std::wstring(ConsumeValue(index, argc, argv, option));
        }
        else if (option == L"--daemon-pipe")
        {
            result.daemonPipePath = std::wstring(ConsumeValue(index, argc, argv, option));
        }
        else if (option == L"--ui-pipe")
        {
            result.uiPipePath = std::wstring(ConsumeValue(index, argc, argv, option));
        }
        else if (option == L"--launcher")
        {
            result.launcherMode = true;
        }
        else if (option == L"--settings")
        {
            result.settingsMode = true;
        }
        else if (option == L"--settings-tab")
        {
            result.settingsTab = Narrow(ConsumeValue(index, argc, argv, option));
        }
        else if (option == L"--packaged-entry")
        {
            result.packagedEntryMode = true;
        }
        else if (option == L"--simulate-whp-missing")
        {
            result.simulateWhpMissing = true;
        }
        else if (option == L"--whp-guide-screenshot")
        {
            result.whpGuideScreenshotPath = ConsumeValue(index, argc, argv, option);
        }
        else if (option == L"--auto-close-ms")
        {
            result.autoCloseMs = ParseUInt(option, ConsumeValue(index, argc, argv, option), 50);
        }
        else if (option == L"--apk")
        {
            result.apkPath = ConsumeValue(index, argc, argv, option);
        }
        else if (option == L"--skip-install")
        {
            result.skipInstall = true;
        }
        else if (option == L"--screenshot")
        {
            result.screenshotPath = ConsumeValue(index, argc, argv, option);
        }
        else if (option == L"--second-screenshot")
        {
            result.secondScreenshotPath = ConsumeValue(index, argc, argv, option);
        }
        else if (option == L"--package")
        {
            result.packageName = Narrow(ConsumeValue(index, argc, argv, option));
            havePackage = true;
        }
        else if (option == L"--activity")
        {
            result.activity = Narrow(ConsumeValue(index, argc, argv, option));
        }
        else if (option == L"--network-url")
        {
            result.networkUrl = Narrow(ConsumeValue(index, argc, argv, option));
        }
        else if (option == L"--extra")
        {
            const std::string kv = Narrow(ConsumeValue(index, argc, argv, option));
            const auto eq = kv.find('=');
            if (eq == std::string::npos || eq == 0)
            {
                throw std::invalid_argument("--extra must be KEY=VALUE");
            }
            result.stringExtras[kv.substr(0, eq)] = kv.substr(eq + 1);
        }
        else if (option == L"--second-activity")
        {
            result.secondActivity = Narrow(ConsumeValue(index, argc, argv, option));
        }
        else if (option == L"--width")
        {
            result.width = ParseUInt(option, ConsumeValue(index, argc, argv, option), 64);
        }
        else if (option == L"--height")
        {
            result.height = ParseUInt(option, ConsumeValue(index, argc, argv, option), 64);
        }
        else if (option == L"--density")
        {
            const auto val = ConsumeValue(index, argc, argv, option);
            if (val == L"auto")
            {
                result.autoDensity = true;
            }
            else
            {
                result.densityDpi = ParseUInt(option, val, 72);
            }
        }
        else if (option == L"--fps")
        {
            const auto val = ConsumeValue(index, argc, argv, option);
            if (val == L"auto")
            {
                result.autoFps = true;
            }
            else
            {
                result.fps = ParseUInt(option, val, 1);
            }
        }
        else if (option == L"--second-width")
        {
            result.secondWidth = ParseUInt(option, ConsumeValue(index, argc, argv, option), 64);
        }
        else if (option == L"--second-height")
        {
            result.secondHeight = ParseUInt(option, ConsumeValue(index, argc, argv, option), 64);
        }
        else if (option == L"--second-density")
        {
            result.secondDensityDpi =
                ParseUInt(option, ConsumeValue(index, argc, argv, option), 72);
        }
        else if (option == L"--second-fps")
        {
            result.secondFps = ParseUInt(option, ConsumeValue(index, argc, argv, option), 1);
        }
        else if (option == L"--acceptance")
        {
            result.acceptance = true;
        }
        else if (option == L"--c3-acceptance")
        {
            result.c3Acceptance = true;
        }
        else if (option == L"--f1-acceptance")
        {
            result.f1Acceptance = true;
        }
        else if (option == L"--f4-acceptance")
        {
            result.f4Acceptance = true;
        }
        else if (option == L"--static-app")
        {
            result.staticApp = true;
        }
        else if (option == L"--duration-seconds")
        {
            result.durationSeconds = ParseUInt(option, ConsumeValue(index, argc, argv, option), 1);
        }
        else if (option == L"--connect-wait-seconds")
        {
            result.connectWaitSeconds = ParseUInt(option, ConsumeValue(index, argc, argv, option), 1);
        }
        else if (option == L"--screenshot-delay-seconds")
        {
            result.screenshotDelaySeconds =
                ParseUInt(option, ConsumeValue(index, argc, argv, option), 0);
        }
        else if (option == L"--stress-cycles")
        {
            result.stressCycles = ParseUInt(option, ConsumeValue(index, argc, argv, option), 1);
        }
        else if (option == L"--composition-scale-test")
        {
            result.compositionScaleTest = true;
        }
        else if (option == L"--cross-dpi-test")
        {
            result.crossDpiTest = true;
        }
        else if (option == L"--help" || option == L"-h")
        {
            PrintUsage();
            throw std::runtime_error("help");
        }
        else if (option == L"-ToastActivated" || option == L"-Embedding"
                 || option.rfind(L"-ServerName:", 0) == 0
                 || option.rfind(L"/ServerName:", 0) == 0)
        {
            result.packagedEntryMode = true;
        }
        else if (!option.empty() && option[0] != L'-')
        {
            // Support direct file (.apk) or URI (wsa-toast://...) activation arguments from Windows Explorer / Shell
            std::wstring lower(option);
            std::transform(lower.begin(), lower.end(), lower.begin(), ::towlower);
            if (lower.rfind(L"wsa-toast:", 0) == 0)
            {
                result.packagedEntryMode = true;
                result.activateToastUri = Narrow(option);
            }
            else if (lower.size() >= 4 && lower.substr(lower.size() - 4) == L".apk")
            {
                result.packagedEntryMode = true;
                result.activateApkPath = std::filesystem::path(option);
            }
            else
            {
                throw std::invalid_argument("unknown positional argument " + Narrow(option));
            }
        }
        else
        {
            throw std::invalid_argument("unknown argument " + Narrow(option));
        }
    }

    // Default Start Menu / MSIX entry when invoked with no pipe/guid flags inside an MSIX package,
    // or when explicitly testing WHP preflight UI via --simulate-whp-missing / --packaged-entry.
    if (!result.IsDaemonAttached() && hostGuid.empty() && result.controlPipePath.empty())
    {
        if (result.packagedEntryMode || result.simulateWhpMissing
            || (argc == 1 && wsa::pkg::IsRunningPackaged()))
        {
            result.packagedEntryMode = true;
            return result;
        }
    }

    if (!hostGuid.empty())
    {
        if (result.controlPipePath.empty())
        {
            result.controlPipePath = L"\\\\.\\pipe\\" + hostGuid + L"\\vsock-guest-22355";
        }
        if (result.displayCtrlPipePath.empty())
        {
            result.displayCtrlPipePath = L"\\\\.\\pipe\\" + hostGuid + L"\\wsa-display-ctrl";
        }
        if (result.zeroCopyPipePath.empty())
        {
            result.zeroCopyPipePath = L"\\\\.\\pipe\\" + hostGuid + L"\\wsa-zerocopy";
        }
    }
    if (!result.networkUrl.empty())
    {
        result.stringExtras["network_url"] = result.networkUrl;
    }

    if (result.IsDaemonAttached())
    {
        if (result.zeroCopyPipePath.empty() || result.uiPipePath.empty())
        {
            throw std::invalid_argument(
                "--daemon-pipe requires --ui-pipe and --zerocopy-pipe");
        }
        return result;
    }

    if (result.controlPipePath.empty()
        || result.displayCtrlPipePath.empty()
        || result.zeroCopyPipePath.empty())
    {
        throw std::invalid_argument("--host-guid (or all three --*-pipe options) are required");
    }
    if (!havePackage || result.packageName.empty())
    {
        throw std::invalid_argument("--package is required");
    }
    if (!result.skipInstall)
    {
        if (result.apkPath.empty() || !std::filesystem::is_regular_file(result.apkPath))
        {
            throw std::invalid_argument(
                "--apk must name a regular file unless --skip-install is set");
        }
    }
    const int modeCount =
        (result.acceptance ? 1 : 0) + (result.c3Acceptance ? 1 : 0)
        + (result.f1Acceptance ? 1 : 0) + (result.f4Acceptance ? 1 : 0);
    if (modeCount > 1)
    {
        throw std::invalid_argument(
            "--acceptance, --c3-acceptance, --f1-acceptance and --f4-acceptance are mutually exclusive");
    }
    if ((result.c3Acceptance || result.f4Acceptance) && result.secondActivity.empty())
    {
        result.secondActivity = ".LockedActivity";
    }
    if (result.f4Acceptance)
    {
        result.stringExtras["log_touch"] = "true";
    }
    if ((result.acceptance || result.f1Acceptance) && result.screenshotPath.empty())
    {
        throw std::invalid_argument("--screenshot is required in acceptance mode");
    }
    if (result.c3Acceptance
        && (result.screenshotPath.empty() || result.secondScreenshotPath.empty()))
    {
        throw std::invalid_argument(
            "--screenshot and --second-screenshot are required in C3 acceptance mode");
    }
    if (result.fps > 240 || result.secondFps > 240)
    {
        throw std::invalid_argument("--fps and --second-fps must be <= 240");
    }
    return result;
}

void PrintUsage()
{
    std::cout <<
        "usage: wsa-window-host --host-guid GUID --apk PATH --package NAME [options]\n"
        "  --host-guid GUID           WHP crosvm --host-guid (auto-derives all 3 non-admin pipes)\n"
        "  --control-pipe PATH        override WSAB control pipe path\n"
        "  --display-ctrl-pipe PATH   override crosvm WSA_DISPLAY_CTRL_PIPE path\n"
        "  --zerocopy-pipe PATH       override gfxstream WSA_ZEROCOPY_PIPE path\n"
        "  --skip-install             launch already-installed package without streaming APK\n"
        "  --activity NAME            optional Android activity\n"
        "  --network-url URL          launch string extra network_url\n"
        "  --extra KEY=VALUE          additional launch string extra (repeatable)\n"
        "  --second-activity NAME     open a second independent Android window (multi-window)\n"
        "  --width N --height N       guest hardware display pixels (default 720x1080)\n"
        "  --density N|auto           density DPI (default 320; 'auto' follows Windows monitor DPI)\n"
        "  --fps N|auto               guest display refresh rate (1..240 or 'auto' max monitor Hz)\n"
        "  --second-width/height/density/fps N  second window display parameters\n"
        "  --acceptance               run C2 zero-copy single-window acceptance\n"
        "  --c3-acceptance            run C3 dual-window geometry/lifecycle acceptance\n"
        "  --f1-acceptance            run F1/F2 native 4K + wheel + Back + Chinese IME + LUID acceptance\n"
        "  --f4-acceptance            run F4 multi-touch + stylus pen + dual-window isolation acceptance\n"
        "  --stress-cycles N          run E1 multi-window resize/open/close VRAM leak stress\n"
        "  --static-app               skip frame-rate gate for static apps\n"
        "  --screenshot PATH          save one presented D3D11 backbuffer frame as PNG\n"
        "  --second-screenshot PATH   save one presented frame from second window\n"
        "  --screenshot-delay-seconds N wait before saving screenshot (default 0)\n"
        "  --duration-seconds N       steady-state benchmark duration (default 10)\n"
        "  --connect-wait-seconds N   initial boot/bridge wait timeout (default 120)\n"
        "  --composition-scale-test   verify 1.0x/1.5x/2.0x DXGI inverse transforms\n"
        "  --cross-dpi-test           verify physical resize at fixed density\n";
}
