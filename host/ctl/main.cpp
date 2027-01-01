#include "../core/AddonManager.h"
#include "../core/DaemonRpc.h"
#include "../core/PackagePaths.h"
#include "../core/TextUtil.h"
#include "../core/WhpPreflight.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <array>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <map>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

namespace
{
void PrintUsage()
{
    std::cout
        << "usage: wsa-ctl [--daemon-pipe PATH] <command> [args...]\n"
        << "commands:\n"
        << "  status                     show VM, bridge, window count, and RAM status\n"
        << "  list-apps                  list installed launchable Android apps + icon/shortcut paths\n"
        << "  install <apk> [package] [--launch]  stream-install APK (v1.10 auto-detects packageName)\n"
        << "  install-apk <apk> [--no-launch]     double-click .apk handler (installs + creates shortcut + launches)\n"
        << "  uninstall <package>        uninstall user Android app & remove Start Menu shortcut\n"
        << "  launch <package> [opts]    open Android app window on persistent VM\n"
        << "    --activity NAME          optional Activity class\n"
        << "    --mode tablet|phone      window preset (default: daemon windowMode = tablet 2-pane)\n"
        << "    --width N --height N     explicit window pixels (overrides --mode preset)\n"
        << "    --density N|auto         Android density DPI (default auto)\n"
        << "    --fps N|auto             refresh rate Hz (default auto)\n"
        << "    --screenshot PATH        capture presented zero-copy frame PNG\n"
        << "    --wait-frame             wait for first zero-copy GPU frame before returning\n"
        << "    --extra KEY=VALUE        launch Intent string extra (repeatable)\n"
        << "  window-mode [status|tablet|phone] [--apply-open]  query or switch Tablet/Phone preset\n"
        << "  launcher                   open native WinUI 3 Android App Launcher window\n"
        << "  close <windowId>           close Android window (VM stays alive)\n"
        << "  screenshot <winId> <path>  capture live zero-copy GPU texture PNG of window\n"
        << "  resize <winId> <W> <H> [--density DPI]  dynamically resize window & hardware scanout\n"
        << "  tap <winId> <x> <y>        inject pointer tap into window (0 ADB)\n"
        << "  drag <winId> <x1> <y1> <x2> <y2> [--steps N]  inject pointer drag into window (0 ADB)\n"
        << "  text <winId> <utf8Text>    commit UTF-8 / Chinese IME text into window (0 ADB)\n"
        << "  key <winId> <keyCode> [--ctrl] [--shift] [--alt]  inject key down+up into window\n"
        << "  scroll <winId> <x> <y> <vScroll> [hScroll]  inject wheel scroll into window\n"
        << "  focus <winId> <true|false> set window input focus (releases held gamepad state on blur)\n"
        << "  media status|reset-stats   query or reset wsa-media-bridge D3D11VA HW decode & camera telemetry\n"
        << "  camera status|set-mode <auto|physical|synthetic|disabled>  query or switch Windows camera passthrough\n"
        << "  gamepad status             list XInput/DirectInput controllers, focused window & dispatch counters\n"
        << "  gamepad button <winId> <btn> <down|up|tap> [--controller 0..3]  inject gamepad button (v1.12)\n"
        << "  gamepad axes <winId> [--lx F] [--ly F] [--rx F] [--ry F] [--lt F] [--rt F] [--hat-x F] [--hat-y F] [--controller 0..3] [--fast]\n"
        << "  mem                        query virtio-balloon + host crosvm Working Set\n"
        << "  reclaim [--target-mb N] [--force]  inflate virtio-balloon + trim host Working Set\n"
        << "  deflate                    deflate virtio-balloon back to 0\n"
        << "  net status                 show host route/DNS/proxy, virtio-net carrier, slirp DNS\n"
        << "  net set-link <up|down>     set VirtIO-Net carrier link status\n"
        << "  net pulse [--down-ms N]    pulse VirtIO-Net carrier down->up to refresh guest route\n"
        << "  net set-dns <auto|ip[:port],...>  override or restore active-route DNS servers\n"
        << "  net set-proxy <auto|off|host:port> [--exclusions LIST]  configure scoped VSOCK proxy\n"
        << "  clipboard status|get|sync         query or synchronize Windows <-> Android clipboard\n"
        << "  clipboard set <text>              set plain-text clipboard on both Windows and Android\n"
        << "  shared status|sync                query or synchronize scoped WindowsShared folder\n"
        << "  audio status|rebind               query WASAPI virtio-snd status or hot-rebind endpoints\n"
        << "  audio set-mode [--render auto|noop] [--capture auto|noop]  switch WASAPI/noop mode live\n"
        << "  desktop status|sync [--force-icons]|register|unregister    Start Menu shortcuts & .apk association\n"
        << "  notifications status|sync         query or poll Android -> Windows Native Toast bridge\n"
        << "  notifications activate <key> [--package PKG]  focus/launch window & trigger notification PendingIntent\n"
        << "  notifications dismiss <key>       dismiss notification on both Windows and Android\n"
        << "  toast-activate <wsa-toast://...>  URI handler invoked when clicking a Windows 11 Toast\n"
        << "  preflight [--simulate-whp-missing] [--open-optional-features]  check WHP HypervisorPlatform & package paths\n"
        << "  addon status [--addons-dir PATH]          show installed/enabled pure-Windows read-only addons\n"
        << "  addon catalog                             query official Google Android 17 x86_64 SDK catalog\n"
        << "  addon install <arm64|gms> [--accept-license] [--source PATH] [--no-enable] [--restart]\n"
        << "  addon enable|disable|uninstall <id> [--addons-dir PATH] [--restart]\n"
        << "  gms status [--apps] [--package PKG]       show GMS state, PID, RSS/swap, zram & auto-detect\n"
        << "  gms enable|freeze|unfreeze|disable|auto   control GMS two-stage memory governance (v1.11)\n"
        << "  gms policy <pkg> <auto|force_on|force_off> set per-app 3-state GMS override\n"
        << "  gms config [--freeze-delay S] [--disable-delay S]  configure Stage 1/2 idle timers\n"
        << "  settings [--tab addons|apps|performance|system] [--screenshot PATH] [--close]  open WSA Settings Center\n"
        << "  config [get|set] [--cpus N] [--mem MiB] [--idle-reclaim S] [--shared-dir PATH] [--window-mode tablet|phone] [--apply-open]\n"
        << "  diagnostics export [PATH.zip]             export sanitized diagnostic logs & telemetry bundle\n"
        << "  shutdown                   gracefully shut down Android VM and stop wsa-daemon\n";
}

std::string PercentDecode(std::string_view s)
{
    auto hexVal = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return 10 + (c - 'a');
        if (c >= 'A' && c <= 'F') return 10 + (c - 'A');
        return -1;
    };
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] == '%' && i + 2 < s.size())
        {
            const int hi = hexVal(s[i + 1]);
            const int lo = hexVal(s[i + 2]);
            if (hi >= 0 && lo >= 0)
            {
                out.push_back(static_cast<char>((hi << 4) | lo));
                i += 2;
                continue;
            }
        }
        else if (s[i] == '+')
        {
            out.push_back(' ');
            continue;
        }
        out.push_back(s[i]);
    }
    return out;
}

std::map<std::string, std::string> ParseUriQuery(std::string_view uri)
{
    std::map<std::string, std::string> out;
    const auto qpos = uri.find('?');
    if (qpos == std::string_view::npos)
    {
        return out;
    }
    std::string_view qs = uri.substr(qpos + 1);
    const auto frag = qs.find('#');
    if (frag != std::string_view::npos)
    {
        qs = qs.substr(0, frag);
    }
    while (!qs.empty())
    {
        const auto amp = qs.find('&');
        const std::string_view part = (amp == std::string_view::npos) ? qs : qs.substr(0, amp);
        const auto eq = part.find('=');
        if (eq != std::string_view::npos)
        {
            out[PercentDecode(part.substr(0, eq))] = PercentDecode(part.substr(eq + 1));
        }
        if (amp == std::string_view::npos)
        {
            break;
        }
        qs.remove_prefix(amp + 1);
    }
    return out;
}

std::filesystem::path FindSiblingDaemonExe()
{
    if (wsa::pkg::IsRunningPackaged())
    {
        const auto inst = wsa::pkg::PackagedInstalledLocation();
        if (!inst.empty() && std::filesystem::is_regular_file(inst / L"wsa-daemon.exe"))
        {
            return inst / L"wsa-daemon.exe";
        }
    }
    wchar_t selfPath[MAX_PATH]{};
    ::GetModuleFileNameW(nullptr, selfPath, static_cast<DWORD>(std::size(selfPath)));
    const auto selfDir = std::filesystem::path(selfPath).parent_path();
    const std::array<std::filesystem::path, 2> candidates = {
        selfDir / L"wsa-daemon.exe",
        selfDir / L".." / L".." / L".." / L".." / L"daemon" / L"bin" / L"Release" / L"x64"
            / L"wsa-daemon.exe",
    };
    for (const auto& c : candidates)
    {
        if (std::filesystem::is_regular_file(c))
        {
            std::error_code ec;
            const auto canon = std::filesystem::weakly_canonical(c, ec);
            return ec ? c : canon;
        }
    }
    return {};
}

void EnsureDaemonRunningIfDefaultPipe(const std::wstring& pipePath)
{
    DaemonRpcClient probe(pipePath);
    if (probe.Ping(std::chrono::milliseconds(600)))
    {
        // Wait until bridge is ready if daemon just started booting
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
        while (std::chrono::steady_clock::now() < deadline)
        {
            try
            {
                JsonObject stReq;
                stReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"status"));
                const auto st = probe.Call(stReq, std::chrono::seconds(5));
                if (st.GetNamedBoolean(L"ready", false))
                {
                    return;
                }
            }
            catch (...)
            {
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(400));
        }
        return;
    }

    if (pipePath != DaemonRpcClient::DefaultPipePath())
    {
        return;
    }

    const auto whp = wsa::whp::CheckHypervisorPlatform(false);
    if (!whp.hypervisorPresent)
    {
        throw std::runtime_error("WHP preflight failed: " + whp.detail);
    }

    const auto daemonExe = FindSiblingDaemonExe();
    if (daemonExe.empty())
    {
        return;
    }

    std::wstring cmdLine = L"\"" + daemonExe.wstring() + L"\" --tray";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!::CreateProcessW(
            daemonExe.c_str(),
            cmdLine.data(),
            nullptr,
            nullptr,
            FALSE,
            CREATE_NO_WINDOW | DETACHED_PROCESS,
            nullptr,
            daemonExe.parent_path().c_str(),
            &si,
            &pi))
    {
        return;
    }
    ::CloseHandle(pi.hThread);
    struct ProcGuard
    {
        HANDLE h{nullptr};
        ~ProcGuard()
        {
            if (h) ::CloseHandle(h);
        }
    } procGuard{pi.hProcess};

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(180);
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (::WaitForSingleObject(pi.hProcess, 0) == WAIT_OBJECT_0)
        {
            DWORD exitCode = 1;
            ::GetExitCodeProcess(pi.hProcess, &exitCode);
            throw std::runtime_error(
                "wsa-daemon exited during startup (rc=" + std::to_string(exitCode) + ")");
        }
        try
        {
            JsonObject stReq;
            stReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"status"));
            const auto st = probe.Call(stReq, std::chrono::seconds(5));
            if (st.GetNamedBoolean(L"ready", false))
            {
                return;
            }
        }
        catch (...)
        {
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
    }
}
}  // namespace

int wmain(int argc, wchar_t** argv)
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    winrt::init_apartment(winrt::apartment_type::multi_threaded);

    std::wstring pipePath = DaemonRpcClient::DefaultPipePath();
    bool explicitPipe = false;
    int idx = 1;
    while (idx < argc)
    {
        const std::wstring_view a = argv[idx];
        if ((a == L"--daemon-pipe" || a == L"--pipe") && idx + 1 < argc)
        {
            pipePath = argv[idx + 1];
            explicitPipe = true;
            idx += 2;
        }
        else if (a == L"--help" || a == L"-h")
        {
            PrintUsage();
            return 0;
        }
        else
        {
            break;
        }
    }
    if (idx >= argc)
    {
        PrintUsage();
        return 2;
    }

    const std::string cmd = Narrow(argv[idx++]);

    try
    {
        JsonObject req;
        std::chrono::seconds timeout(30);
        bool allowAutoStart = false;

        if (cmd == "preflight")
        {
            bool simMissing = false;
            bool openFeatures = false;
            while (idx < argc)
            {
                const std::wstring_view opt = argv[idx++];
                if (opt == L"--simulate-whp-missing")
                {
                    simMissing = true;
                }
                else if (opt == L"--open-optional-features")
                {
                    openFeatures = true;
                }
                else
                {
                    std::cerr << "unknown preflight option: " << Narrow(opt) << '\n';
                    return 2;
                }
            }
            const auto pf = wsa::whp::CheckHypervisorPlatform(simMissing);
            bool openedDialog = false;
            if (openFeatures)
            {
                openedDialog = wsa::whp::OpenWindowsOptionalFeaturesDialog();
            }
            const bool packaged = wsa::pkg::IsRunningPackaged();
            std::ostringstream hexHr;
            hexHr << "0x" << std::hex << pf.hresult;

            JsonObject out;
            out.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(pf.hypervisorPresent));
            out.SetNamedValue(
                L"hypervisorPresent", JsonValue::CreateBooleanValue(pf.hypervisorPresent));
            out.SetNamedValue(L"dllLoaded", JsonValue::CreateBooleanValue(pf.dllLoaded));
            out.SetNamedValue(
                L"simulatedMissing", JsonValue::CreateBooleanValue(pf.simulatedMissing));
            out.SetNamedValue(
                L"hresult", JsonValue::CreateStringValue(winrt::to_hstring(hexHr.str())));
            out.SetNamedValue(
                L"detail", JsonValue::CreateStringValue(winrt::to_hstring(pf.detail)));
            out.SetNamedValue(
                L"enableCommand",
                JsonValue::CreateStringValue(winrt::hstring(pf.enablePowerShellCommand)));
            out.SetNamedValue(
                L"optionalFeaturesOpened", JsonValue::CreateBooleanValue(openedDialog));
            out.SetNamedValue(L"packaged", JsonValue::CreateBooleanValue(packaged));
            out.SetNamedValue(
                L"defaultRuntimeDir",
                JsonValue::CreateStringValue(
                    winrt::hstring(wsa::pkg::DefaultRuntimeDir().wstring())));
            out.SetNamedValue(
                L"defaultImageDir",
                JsonValue::CreateStringValue(
                    winrt::hstring(wsa::pkg::DefaultImageDir().wstring())));
            out.SetNamedValue(
                L"defaultDiskDir",
                JsonValue::CreateStringValue(
                    winrt::hstring(wsa::pkg::DefaultDiskDir().wstring())));
            out.SetNamedValue(
                L"defaultLogDir",
                JsonValue::CreateStringValue(
                    winrt::hstring(wsa::pkg::DefaultLogDir().wstring())));
            if (packaged)
            {
                out.SetNamedValue(
                    L"packageFullName",
                    JsonValue::CreateStringValue(
                        winrt::hstring(wsa::pkg::CurrentPackageFullName())));
                out.SetNamedValue(
                    L"installedLocation",
                    JsonValue::CreateStringValue(
                        winrt::hstring(wsa::pkg::PackagedInstalledLocation().wstring())));
                out.SetNamedValue(
                    L"localStateDir",
                    JsonValue::CreateStringValue(
                        winrt::hstring(wsa::pkg::PackagedLocalFolder().wstring())));
            }
            std::cout << ToUtf8(out.Stringify().c_str()) << '\n';
            return pf.hypervisorPresent ? 0 : 3;
        }
        else if (cmd == "status")
        {
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"status"));
        }
        else if (cmd == "list-apps")
        {
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"list_apps"));
        }
        else if (cmd == "install")
        {
            if (idx >= argc)
            {
                std::cerr << "install requires <apk> [package] [--launch]\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"install"));
            req.SetNamedValue(L"apkPath", JsonValue::CreateStringValue(argv[idx++]));
            while (idx < argc)
            {
                const std::wstring_view opt = argv[idx++];
                if (opt == L"--launch")
                {
                    req.SetNamedValue(L"launchAfter", JsonValue::CreateBooleanValue(true));
                }
                else if (opt == L"--wait-frame")
                {
                    req.SetNamedValue(L"waitForFrame", JsonValue::CreateBooleanValue(true));
                }
                else if (!opt.empty() && opt[0] != L'-' && !req.HasKey(L"packageName"))
                {
                    req.SetNamedValue(L"packageName", JsonValue::CreateStringValue(opt));
                }
                else
                {
                    std::cerr << "unknown install option: " << Narrow(opt) << '\n';
                    return 2;
                }
            }
            allowAutoStart = true;
            timeout = std::chrono::seconds(180);
        }
        else if (cmd == "install-apk")
        {
            if (idx >= argc)
            {
                std::cerr << "install-apk requires <apk> [--no-launch]\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"install"));
            req.SetNamedValue(L"apkPath", JsonValue::CreateStringValue(argv[idx++]));
            bool launchAfter = true;
            while (idx < argc)
            {
                const std::wstring_view opt = argv[idx++];
                if (opt == L"--no-launch")
                {
                    launchAfter = false;
                }
                else if (opt == L"--launch")
                {
                    launchAfter = true;
                }
                else
                {
                    std::cerr << "unknown install-apk option: " << Narrow(opt) << '\n';
                    return 2;
                }
            }
            req.SetNamedValue(L"launchAfter", JsonValue::CreateBooleanValue(launchAfter));
            req.SetNamedValue(L"waitForFrame", JsonValue::CreateBooleanValue(true));
            allowAutoStart = true;
            timeout = std::chrono::seconds(180);
        }
        else if (cmd == "uninstall")
        {
            if (idx >= argc || idx + 1 < argc)
            {
                std::cerr << "uninstall requires exactly <package>\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"uninstall"));
            req.SetNamedValue(L"packageName", JsonValue::CreateStringValue(argv[idx++]));
            timeout = std::chrono::seconds(90);
        }
        else if (cmd == "launch")
        {
            if (idx >= argc || argv[idx][0] == L'-')
            {
                std::cerr << "launch requires <package>\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"launch"));
            req.SetNamedValue(L"packageName", JsonValue::CreateStringValue(argv[idx++]));
            JsonObject extras;
            bool hasExtras = false;
            auto needOptVal = [&](std::wstring_view flag) -> std::wstring_view {
                if (idx >= argc)
                {
                    throw std::invalid_argument("missing value for " + Narrow(flag));
                }
                return argv[idx++];
            };
            while (idx < argc)
            {
                const std::wstring_view opt = argv[idx++];
                if (opt == L"--activity")
                {
                    req.SetNamedValue(L"activity", JsonValue::CreateStringValue(needOptVal(opt)));
                }
                else if (opt == L"--mode")
                {
                    std::string m = Narrow(needOptVal(opt));
                    for (char& c : m)
                    {
                        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                    }
                    if (m != "tablet" && m != "phone")
                    {
                        std::cerr << "invalid --mode '" << m << "' (expected tablet or phone)\n";
                        return 2;
                    }
                    req.SetNamedValue(L"windowMode", JsonValue::CreateStringValue(winrt::to_hstring(m)));
                }
                else if (opt == L"--width")
                {
                    req.SetNamedValue(
                        L"width", JsonValue::CreateNumberValue(std::stoul(Narrow(needOptVal(opt)))));
                }
                else if (opt == L"--height")
                {
                    req.SetNamedValue(
                        L"height", JsonValue::CreateNumberValue(std::stoul(Narrow(needOptVal(opt)))));
                }
                else if (opt == L"--density")
                {
                    std::string val = Narrow(needOptVal(opt));
                    for (char& c : val)
                    {
                        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                    }
                    if (val == "auto")
                    {
                        req.SetNamedValue(L"autoDensity", JsonValue::CreateBooleanValue(true));
                    }
                    else
                    {
                        req.SetNamedValue(
                            L"densityDpi", JsonValue::CreateNumberValue(std::stoul(val)));
                    }
                }
                else if (opt == L"--fps")
                {
                    std::string val = Narrow(needOptVal(opt));
                    for (char& c : val)
                    {
                        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                    }
                    if (val == "auto")
                    {
                        req.SetNamedValue(L"autoFps", JsonValue::CreateBooleanValue(true));
                    }
                    else
                    {
                        req.SetNamedValue(
                            L"fps", JsonValue::CreateNumberValue(std::stoul(val)));
                    }
                }
                else if (opt == L"--screenshot")
                {
                    req.SetNamedValue(
                        L"screenshotPath", JsonValue::CreateStringValue(needOptVal(opt)));
                }
                else if (opt == L"--wait-frame")
                {
                    req.SetNamedValue(L"waitForFrame", JsonValue::CreateBooleanValue(true));
                }
                else if (opt == L"--extra")
                {
                    const std::string kv = Narrow(needOptVal(opt));
                    const auto eq = kv.find('=');
                    if (eq == std::string::npos || eq == 0)
                    {
                        std::cerr << "--extra requires KEY=VALUE\n";
                        return 2;
                    }
                    extras.SetNamedValue(
                        winrt::to_hstring(kv.substr(0, eq)),
                        JsonValue::CreateStringValue(winrt::to_hstring(kv.substr(eq + 1))));
                    hasExtras = true;
                }
                else
                {
                    std::cerr << "unknown launch option: " << Narrow(opt) << '\n';
                    return 2;
                }
            }
            if (req.HasKey(L"width") != req.HasKey(L"height"))
            {
                std::cerr << "launch requires both --width and --height when specifying explicit size\n";
                return 2;
            }
            if (hasExtras)
            {
                req.SetNamedValue(L"stringExtras", extras);
            }
            allowAutoStart = true;
            timeout = std::chrono::seconds(90);
        }
        else if (cmd == "launcher")
        {
            if (idx < argc)
            {
                std::cerr << "launcher takes no extra arguments\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"launcher"));
            allowAutoStart = true;
        }
        else if (cmd == "window-mode")
        {
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"window_mode"));
            std::string sub = "status";
            if (idx < argc)
            {
                if (argv[idx][0] == L'-')
                {
                    std::cerr << "window-mode expects [status|tablet|phone] [--apply-open]\n";
                    return 2;
                }
                sub = Narrow(argv[idx++]);
                for (char& c : sub)
                {
                    if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                }
            }
            if (sub == "status")
            {
                if (idx < argc)
                {
                    std::cerr << "window-mode status takes no extra options\n";
                    return 2;
                }
                req.SetNamedValue(L"op", JsonValue::CreateStringValue(L"status"));
            }
            else if (sub == "tablet" || sub == "phone")
            {
                req.SetNamedValue(L"op", JsonValue::CreateStringValue(L"set"));
                req.SetNamedValue(L"mode", JsonValue::CreateStringValue(winrt::to_hstring(sub)));
                bool applyOpen = false;
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--apply-open")
                    {
                        applyOpen = true;
                    }
                    else
                    {
                        std::cerr << "unknown window-mode option: " << Narrow(opt) << '\n';
                        return 2;
                    }
                }
                req.SetNamedValue(L"applyOpen", JsonValue::CreateBooleanValue(applyOpen));
                timeout = std::chrono::seconds(45);
            }
            else
            {
                std::cerr << "window-mode expects [status|tablet|phone] [--apply-open]\n";
                return 2;
            }
        }
        else if (cmd == "close")
        {
            if (idx >= argc)
            {
                std::cerr << "close requires <windowId>\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"close_window"));
            req.SetNamedValue(
                L"windowId", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
        }
        else if (cmd == "screenshot")
        {
            if (idx + 1 >= argc)
            {
                std::cerr << "screenshot requires <windowId> <pngPath>\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"screenshot_window"));
            req.SetNamedValue(
                L"windowId", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
            req.SetNamedValue(L"path", JsonValue::CreateStringValue(argv[idx++]));
        }
        else if (cmd == "resize")
        {
            if (idx + 2 >= argc)
            {
                std::cerr << "resize requires <windowId> <width> <height> [--density DPI]\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"resize_window"));
            req.SetNamedValue(
                L"windowId", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
            req.SetNamedValue(
                L"width", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
            req.SetNamedValue(
                L"height", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
            while (idx < argc)
            {
                const std::wstring_view opt = argv[idx++];
                if (opt == L"--density" && idx < argc)
                {
                    req.SetNamedValue(
                        L"densityDpi",
                        JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
                }
                else
                {
                    std::cerr << "unknown or incomplete resize option: " << Narrow(opt) << '\n';
                    return 2;
                }
            }
            timeout = std::chrono::seconds(40);
        }
        else if (cmd == "tap")
        {
            if (idx + 2 >= argc)
            {
                std::cerr << "tap requires <windowId> <x> <y>\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"ctl_input"));
            req.SetNamedValue(L"op", JsonValue::CreateStringValue(L"tap"));
            req.SetNamedValue(
                L"windowId", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
            req.SetNamedValue(L"x", JsonValue::CreateNumberValue(std::stod(Narrow(argv[idx++]))));
            req.SetNamedValue(L"y", JsonValue::CreateNumberValue(std::stod(Narrow(argv[idx++]))));
        }
        else if (cmd == "drag")
        {
            if (idx + 4 >= argc)
            {
                std::cerr << "drag requires <windowId> <x1> <y1> <x2> <y2> [--steps N]\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"ctl_input"));
            req.SetNamedValue(L"op", JsonValue::CreateStringValue(L"drag"));
            req.SetNamedValue(
                L"windowId", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
            req.SetNamedValue(L"x1", JsonValue::CreateNumberValue(std::stod(Narrow(argv[idx++]))));
            req.SetNamedValue(L"y1", JsonValue::CreateNumberValue(std::stod(Narrow(argv[idx++]))));
            req.SetNamedValue(L"x2", JsonValue::CreateNumberValue(std::stod(Narrow(argv[idx++]))));
            req.SetNamedValue(L"y2", JsonValue::CreateNumberValue(std::stod(Narrow(argv[idx++]))));
            uint32_t steps = 8;
            while (idx < argc)
            {
                const std::wstring_view opt = argv[idx++];
                if (opt == L"--steps" && idx < argc)
                {
                    steps = std::clamp<uint32_t>(std::stoul(Narrow(argv[idx++])), 1u, 60u);
                }
                else
                {
                    std::cerr << "unknown drag option: " << Narrow(opt) << '\n';
                    return 2;
                }
            }
            req.SetNamedValue(L"steps", JsonValue::CreateNumberValue(steps));
        }
        else if (cmd == "text")
        {
            if (idx + 1 >= argc)
            {
                std::cerr << "text requires <windowId> <utf8Text>\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"ctl_input"));
            req.SetNamedValue(L"op", JsonValue::CreateStringValue(L"text"));
            req.SetNamedValue(
                L"windowId", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
            req.SetNamedValue(L"text", JsonValue::CreateStringValue(argv[idx++]));
        }
        else if (cmd == "key")
        {
            if (idx + 1 >= argc)
            {
                std::cerr << "key requires <windowId> <keyCode> [--ctrl] [--shift] [--alt]\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"ctl_input"));
            req.SetNamedValue(L"op", JsonValue::CreateStringValue(L"key"));
            req.SetNamedValue(
                L"windowId", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
            req.SetNamedValue(
                L"keyCode", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
            uint32_t meta = 0;
            while (idx < argc)
            {
                const std::wstring_view opt = argv[idx++];
                if (opt == L"--shift") meta |= 1u;
                else if (opt == L"--alt") meta |= 2u;
                else if (opt == L"--ctrl") meta |= 0x1000u;
            }
            req.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(meta));
        }
        else if (cmd == "scroll")
        {
            if (idx + 3 >= argc)
            {
                std::cerr << "scroll requires <windowId> <x> <y> <vScroll> [hScroll]\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"ctl_input"));
            req.SetNamedValue(L"op", JsonValue::CreateStringValue(L"scroll"));
            req.SetNamedValue(
                L"windowId", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
            req.SetNamedValue(L"x", JsonValue::CreateNumberValue(std::stod(Narrow(argv[idx++]))));
            req.SetNamedValue(L"y", JsonValue::CreateNumberValue(std::stod(Narrow(argv[idx++]))));
            req.SetNamedValue(
                L"vScroll", JsonValue::CreateNumberValue(std::stod(Narrow(argv[idx++]))));
            if (idx < argc)
            {
                req.SetNamedValue(
                    L"hScroll", JsonValue::CreateNumberValue(std::stod(Narrow(argv[idx++]))));
            }
        }
        else if (cmd == "mem")
        {
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"mem"));
        }
        else if (cmd == "reclaim")
        {
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"reclaim"));
            while (idx < argc)
            {
                const std::wstring_view opt = argv[idx++];
                if (opt == L"--target-mb" && idx < argc)
                {
                    req.SetNamedValue(
                        L"targetMb", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
                }
                else if (opt == L"--force")
                {
                    req.SetNamedValue(L"force", JsonValue::CreateBooleanValue(true));
                }
            }
            timeout = std::chrono::seconds(60);
        }
        else if (cmd == "deflate")
        {
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"deflate"));
            timeout = std::chrono::seconds(60);
        }
        else if (cmd == "net")
        {
            if (idx >= argc)
            {
                std::cerr << "net requires subcommand: status | set-link | pulse | set-dns | set-proxy\n";
                return 2;
            }
            const std::string sub = Narrow(argv[idx++]);
            if (sub == "status")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"net_status"));
            }
            else if (sub == "set-link")
            {
                if (idx >= argc)
                {
                    std::cerr << "net set-link requires <up|down>\n";
                    return 2;
                }
                const std::string val = Narrow(argv[idx++]);
                if (val != "up" && val != "down")
                {
                    std::cerr << "net set-link expects 'up' or 'down'\n";
                    return 2;
                }
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"net_set_link"));
                req.SetNamedValue(L"up", JsonValue::CreateBooleanValue(val == "up"));
            }
            else if (sub == "pulse")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"net_pulse_link"));
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--down-ms" && idx < argc)
                    {
                        req.SetNamedValue(
                            L"downMs", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
                    }
                }
            }
            else if (sub == "set-dns")
            {
                if (idx >= argc)
                {
                    std::cerr << "net set-dns requires <auto|ip[:port],...>\n";
                    return 2;
                }
                const std::string spec = Narrow(argv[idx++]);
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"net_set_dns"));
                JsonArray arr;
                if (spec != "auto")
                {
                    std::istringstream ss(spec);
                    std::string item;
                    while (std::getline(ss, item, ','))
                    {
                        if (!item.empty())
                        {
                            arr.Append(JsonValue::CreateStringValue(winrt::to_hstring(item)));
                        }
                    }
                }
                req.SetNamedValue(L"servers", arr);
            }
            else if (sub == "set-proxy")
            {
                if (idx >= argc)
                {
                    std::cerr << "net set-proxy requires <auto|off|host:port>\n";
                    return 2;
                }
                const std::string spec = Narrow(argv[idx++]);
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"net_set_proxy"));
                if (spec == "auto" || spec == "off")
                {
                    req.SetNamedValue(L"mode", JsonValue::CreateStringValue(winrt::to_hstring(spec)));
                }
                else
                {
                    const auto colon = spec.rfind(':');
                    if (colon == std::string::npos || colon == 0 || colon + 1 >= spec.size())
                    {
                        std::cerr << "net set-proxy manual target must be host:port\n";
                        return 2;
                    }
                    const std::string host = spec.substr(0, colon);
                    const uint32_t port = std::stoul(spec.substr(colon + 1));
                    req.SetNamedValue(L"mode", JsonValue::CreateStringValue(L"manual"));
                    req.SetNamedValue(L"host", JsonValue::CreateStringValue(winrt::to_hstring(host)));
                    req.SetNamedValue(L"port", JsonValue::CreateNumberValue(port));
                }
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--exclusions" && idx < argc)
                    {
                        req.SetNamedValue(L"exclusions", JsonValue::CreateStringValue(argv[idx++]));
                    }
                }
            }
            else
            {
                std::cerr << "unknown net subcommand: " << sub << '\n';
                return 2;
            }
        }
        else if (cmd == "shutdown")
        {
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"shutdown"));
            timeout = std::chrono::seconds(60);
        }
        else if (cmd == "clipboard")
        {
            if (idx >= argc)
            {
                std::cerr << "clipboard requires subcommand: status | get | set <text> | sync\n";
                return 2;
            }
            const std::string sub = Narrow(argv[idx++]);
            if (sub == "status")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"clipboard_status"));
            }
            else if (sub == "get")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"clipboard_get"));
            }
            else if (sub == "sync")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"clipboard_sync"));
            }
            else if (sub == "set")
            {
                if (idx >= argc)
                {
                    std::cerr << "clipboard set requires <text>\n";
                    return 2;
                }
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"clipboard_set"));
                req.SetNamedValue(L"text", JsonValue::CreateStringValue(argv[idx++]));
            }
            else
            {
                std::cerr << "unknown clipboard subcommand: " << sub << '\n';
                return 2;
            }
        }
        else if (cmd == "shared")
        {
            if (idx >= argc)
            {
                std::cerr << "shared requires subcommand: status | sync\n";
                return 2;
            }
            const std::string sub = Narrow(argv[idx++]);
            if (sub == "status")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"shared_status"));
            }
            else if (sub == "sync")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"shared_sync"));
                timeout = std::chrono::seconds(120);
            }
            else
            {
                std::cerr << "unknown shared subcommand: " << sub << '\n';
                return 2;
            }
        }
        else if (cmd == "audio")
        {
            if (idx >= argc)
            {
                std::cerr << "audio requires subcommand: status | rebind | set-mode\n";
                return 2;
            }
            const std::string sub = Narrow(argv[idx++]);
            if (sub == "status")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"audio_status"));
            }
            else if (sub == "rebind")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"audio_rebind"));
            }
            else if (sub == "set-mode")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"audio_set_mode"));
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--render" && idx < argc)
                    {
                        req.SetNamedValue(L"render", JsonValue::CreateStringValue(argv[idx++]));
                    }
                    else if (opt == L"--capture" && idx < argc)
                    {
                        req.SetNamedValue(L"capture", JsonValue::CreateStringValue(argv[idx++]));
                    }
                    else
                    {
                        std::cerr << "unknown audio set-mode option: " << Narrow(opt) << '\n';
                        return 2;
                    }
                }
            }
            else
            {
                std::cerr << "unknown audio subcommand: " << sub << '\n';
                return 2;
            }
        }
        else if (cmd == "desktop")
        {
            if (idx >= argc)
            {
                std::cerr << "desktop requires subcommand: status | sync | register | unregister\n";
                return 2;
            }
            const std::string sub = Narrow(argv[idx++]);
            if (sub == "status")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"desktop_status"));
            }
            else if (sub == "sync")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"desktop_sync"));
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--force-icons")
                    {
                        req.SetNamedValue(L"forceIcons", JsonValue::CreateBooleanValue(true));
                    }
                }
                timeout = std::chrono::seconds(60);
            }
            else if (sub == "register")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"desktop_register"));
            }
            else if (sub == "unregister")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"desktop_unregister"));
            }
            else
            {
                std::cerr << "unknown desktop subcommand: " << sub << '\n';
                return 2;
            }
        }
        else if (cmd == "notifications")
        {
            if (idx >= argc)
            {
                std::cerr << "notifications requires subcommand: status | sync | activate <key> | dismiss <key>\n";
                return 2;
            }
            const std::string sub = Narrow(argv[idx++]);
            if (sub == "status")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"notifications_status"));
            }
            else if (sub == "sync")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"notifications_sync"));
            }
            else if (sub == "activate")
            {
                if (idx >= argc)
                {
                    std::cerr << "notifications activate requires <key> [--package PKG]\n";
                    return 2;
                }
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"notifications_activate"));
                req.SetNamedValue(L"key", JsonValue::CreateStringValue(argv[idx++]));
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--package" && idx < argc)
                    {
                        req.SetNamedValue(L"packageName", JsonValue::CreateStringValue(argv[idx++]));
                    }
                }
                allowAutoStart = true;
                timeout = std::chrono::seconds(90);
            }
            else if (sub == "dismiss")
            {
                if (idx >= argc)
                {
                    std::cerr << "notifications dismiss requires <key>\n";
                    return 2;
                }
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"notifications_dismiss"));
                req.SetNamedValue(L"key", JsonValue::CreateStringValue(argv[idx++]));
            }
            else
            {
                std::cerr << "unknown notifications subcommand: " << sub << '\n';
                return 2;
            }
        }
        else if (cmd == "addon")
        {
            if (idx >= argc)
            {
                std::cerr << "addon requires subcommand: status | catalog | install <id> | enable <id> | disable <id> | uninstall <id>\n";
                return 2;
            }
            const std::string sub = Narrow(argv[idx++]);
            std::filesystem::path addonsDir = wsa::pkg::DefaultAddonsDir();
            bool explicitAddonsDir = false;

            auto recordToJson = [](const wsa::addon::AddonRecord& r) {
                JsonObject o;
                o.SetNamedValue(L"id", JsonValue::CreateStringValue(winrt::hstring(Widen(r.id))));
                o.SetNamedValue(L"installed", JsonValue::CreateBooleanValue(r.installed));
                o.SetNamedValue(L"enabled", JsonValue::CreateBooleanValue(r.enabled));
                o.SetNamedValue(L"version", JsonValue::CreateStringValue(winrt::hstring(Widen(r.version))));
                o.SetNamedValue(L"sourceSdk", JsonValue::CreateStringValue(winrt::hstring(Widen(r.sourceSdk))));
                o.SetNamedValue(L"sourceUrl", JsonValue::CreateStringValue(winrt::hstring(Widen(r.sourceUrl))));
                o.SetNamedValue(L"imagePath", JsonValue::CreateStringValue(winrt::hstring(Widen(r.imagePath))));
                o.SetNamedValue(L"imageSha256", JsonValue::CreateStringValue(winrt::hstring(Widen(r.imageSha256))));
                o.SetNamedValue(L"bundleSha256", JsonValue::CreateStringValue(winrt::hstring(Widen(r.bundleSha256))));
                o.SetNamedValue(L"imageSizeBytes", JsonValue::CreateNumberValue(static_cast<double>(r.imageSizeBytes)));
                o.SetNamedValue(L"fileCount", JsonValue::CreateNumberValue(static_cast<double>(r.fileCount)));
                o.SetNamedValue(L"symlinkCount", JsonValue::CreateNumberValue(static_cast<double>(r.symlinkCount)));
                o.SetNamedValue(
                    L"nativeBridgeVersion",
                    JsonValue::CreateNumberValue(static_cast<double>(r.nativeBridgeVersion)));
                o.SetNamedValue(
                    L"installedUtc", JsonValue::CreateStringValue(winrt::hstring(Widen(r.installedUtc))));
                return o;
            };

            auto queryLiveDaemonStatus = [&]() -> JsonObject {
                DaemonRpcClient probe(pipePath);
                if (!probe.Ping(std::chrono::milliseconds(500)))
                {
                    return nullptr;
                }
                try
                {
                    JsonObject stReq;
                    stReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"status"));
                    return probe.Call(stReq, std::chrono::seconds(5));
                }
                catch (...)
                {
                    return nullptr;
                }
            };

            auto shutdownRunningDaemonIfRequested = [&](bool doRestart) -> bool {
                if (!doRestart) return false;
                DaemonRpcClient probe(pipePath);
                if (!probe.Ping(std::chrono::milliseconds(500))) return false;
                HANDLE hDaemon = nullptr;
                HANDLE hCrosvm = nullptr;
                try
                {
                    JsonObject stReq;
                    stReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"status"));
                    const auto st = probe.Call(stReq, std::chrono::seconds(5));
                    const DWORD dPid = static_cast<DWORD>(st.GetNamedNumber(L"daemonPid", 0.0));
                    const DWORD cPid = static_cast<DWORD>(st.GetNamedNumber(L"crosvmPid", 0.0));
                    if (dPid != 0) hDaemon = ::OpenProcess(SYNCHRONIZE, FALSE, dPid);
                    if (cPid != 0) hCrosvm = ::OpenProcess(SYNCHRONIZE, FALSE, cPid);
                }
                catch (...)
                {
                }
                try
                {
                    JsonObject sdReq;
                    sdReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"shutdown"));
                    probe.Call(sdReq, std::chrono::seconds(30));
                }
                catch (...)
                {
                }
                if (hDaemon)
                {
                    ::WaitForSingleObject(hDaemon, 35000);
                    ::CloseHandle(hDaemon);
                }
                if (hCrosvm)
                {
                    ::WaitForSingleObject(hCrosvm, 35000);
                    ::CloseHandle(hCrosvm);
                }
                const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
                while (std::chrono::steady_clock::now() < deadline)
                {
                    if (!probe.Ping(std::chrono::milliseconds(300)))
                    {
                        std::this_thread::sleep_for(std::chrono::milliseconds(200));
                        return true;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(200));
                }
                return true;
            };
            auto restartDaemonIfNeeded = [&](bool stoppedDaemon, const std::string& reopenTab) -> bool {
                if (!stoppedDaemon) return false;
                if (pipePath != DaemonRpcClient::DefaultPipePath()) return false;
                EnsureDaemonRunningIfDefaultPipe(pipePath);
                DaemonRpcClient probe(pipePath);
                if (!probe.Ping(std::chrono::milliseconds(2000))) return false;
                if (!reopenTab.empty())
                {
                    try
                    {
                        JsonObject sReq;
                        sReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"settings"));
                        sReq.SetNamedValue(
                            L"tab", JsonValue::CreateStringValue(winrt::to_hstring(reopenTab)));
                        probe.Call(sReq, std::chrono::seconds(30));
                    }
                    catch (...)
                    {
                    }
                }
                return true;
            };

            if (sub == "catalog")
            {
                std::string apiPrefix = "android-37";
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--api" && idx < argc)
                    {
                        apiPrefix = Narrow(argv[idx++]);
                    }
                    else
                    {
                        throw std::invalid_argument("unknown addon catalog option: " + Narrow(opt));
                    }
                }
                const auto cat = wsa::addon::AddonManager::QueryOfficialAndroid17Catalog(apiPrefix);
                JsonObject o;
                o.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
                o.SetNamedValue(L"packagePath", JsonValue::CreateStringValue(winrt::hstring(Widen(cat.packagePath))));
                o.SetNamedValue(L"downloadUrl", JsonValue::CreateStringValue(winrt::hstring(Widen(cat.downloadUrl))));
                o.SetNamedValue(L"sizeBytes", JsonValue::CreateNumberValue(static_cast<double>(cat.sizeBytes)));
                o.SetNamedValue(L"sha1", JsonValue::CreateStringValue(winrt::hstring(Widen(cat.sha1Hex))));
                o.SetNamedValue(L"apiLevel", JsonValue::CreateStringValue(winrt::hstring(Widen(cat.apiLevel))));
                std::cout << ToUtf8(o.Stringify().c_str()) << '\n';
                return 0;
            }
            else if (sub == "status")
            {
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--addons-dir" && idx < argc)
                    {
                        addonsDir = argv[idx++];
                        explicitAddonsDir = true;
                    }
                    else
                    {
                        throw std::invalid_argument("unknown addon status option: " + Narrow(opt));
                    }
                }
                const auto liveSt = queryLiveDaemonStatus();
                if (!explicitAddonsDir && liveSt != nullptr && liveSt.HasKey(L"addonsDir"))
                {
                    const auto d = std::wstring(liveSt.GetNamedString(L"addonsDir", L"").c_str());
                    if (!d.empty()) addonsDir = d;
                }
                wsa::addon::AddonManager mgr(addonsDir);
                const auto list = mgr.ListAddons();
                const auto sel = mgr.ResolveActiveAddonImage();

                JsonObject out;
                out.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
                out.SetNamedValue(L"addonsDir", JsonValue::CreateStringValue(winrt::hstring(addonsDir.wstring())));
                out.SetNamedValue(L"hasActiveAddon", JsonValue::CreateBooleanValue(sel.hasActiveAddon));
                out.SetNamedValue(
                    L"activeImagePath",
                    JsonValue::CreateStringValue(winrt::hstring(sel.activeImagePath.wstring())));
                out.SetNamedValue(
                    L"activeImageSha256",
                    JsonValue::CreateStringValue(winrt::hstring(Widen(sel.activeImageSha256))));
                JsonArray arr;
                for (const auto& r : list) arr.Append(recordToJson(r));
                out.SetNamedValue(L"addons", arr);

                JsonArray cfgIds;
                for (const auto& aid : sel.activeIds)
                {
                    cfgIds.Append(JsonValue::CreateStringValue(winrt::hstring(Widen(aid))));
                }
                out.SetNamedValue(L"configuredActiveIds", cfgIds);

                bool restartRequired = false;
                if (liveSt != nullptr)
                {
                    out.SetNamedValue(L"daemonRunning", JsonValue::CreateBooleanValue(true));
                    std::vector<std::string> attached;
                    JsonArray attArr;
                    if (liveSt.HasKey(L"activeAddons"))
                    {
                        for (const auto& v : liveSt.GetNamedArray(L"activeAddons"))
                        {
                            const std::string s = Narrow(v.GetString().c_str());
                            attached.push_back(s);
                            attArr.Append(JsonValue::CreateStringValue(winrt::hstring(Widen(s))));
                        }
                    }
                    std::sort(attached.begin(), attached.end());
                    auto cfgSorted = sel.activeIds;
                    std::sort(cfgSorted.begin(), cfgSorted.end());
                    restartRequired = (attached != cfgSorted);
                    out.SetNamedValue(L"attachedAddons", attArr);
                    out.SetNamedValue(
                        L"liveSupportedAbis",
                        JsonValue::CreateStringValue(liveSt.GetNamedString(L"guestSupportedAbis", L"")));
                    out.SetNamedValue(
                        L"liveNativeBridge",
                        JsonValue::CreateStringValue(liveSt.GetNamedString(L"guestNativeBridge", L"")));
                }
                else
                {
                    out.SetNamedValue(L"daemonRunning", JsonValue::CreateBooleanValue(false));
                }
                out.SetNamedValue(L"restartRequired", JsonValue::CreateBooleanValue(restartRequired));
                std::cout << ToUtf8(out.Stringify().c_str()) << '\n';
                return 0;
            }
            else if (sub == "install")
            {
                if (idx >= argc)
                {
                    throw std::invalid_argument("addon install requires <id> (arm64 | gms)");
                }
                const std::string id = Narrow(argv[idx++]);
                if (id != "arm64" && id != "gms")
                {
                    throw std::invalid_argument("unsupported addon id: " + id + " (supported: arm64, gms)");
                }
                wsa::addon::InstallOptions iopt{};
                bool doRestart = false;
                std::string reopenSettingsTab;
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--addons-dir" && idx < argc)
                    {
                        addonsDir = argv[idx++];
                        explicitAddonsDir = true;
                    }
                    else if (opt == L"--accept-license")
                    {
                        iopt.acceptLicense = true;
                    }
                    else if (opt == L"--source" && idx < argc)
                    {
                        iopt.localSourcePath = argv[idx++];
                    }
                    else if (opt == L"--cache-dir" && idx < argc)
                    {
                        iopt.downloadCacheDir = argv[idx++];
                    }
                    else if (opt == L"--expected-sdk" && idx < argc)
                    {
                        iopt.expectedSdk = Narrow(argv[idx++]);
                    }
                    else if (opt == L"--allow-sdk-mismatch")
                    {
                        iopt.allowSdkMismatch = true;
                    }
                    else if (opt == L"--no-enable")
                    {
                        iopt.enableAfterInstall = false;
                    }
                    else if (opt == L"--restart")
                    {
                        doRestart = true;
                    }
                    else if (opt == L"--reopen-settings" && idx < argc)
                    {
                        reopenSettingsTab = Narrow(argv[idx++]);
                    }
                    else
                    {
                        throw std::invalid_argument("unknown addon install option: " + Narrow(opt));
                    }
                }
                const auto liveSt = queryLiveDaemonStatus();
                if (!explicitAddonsDir && liveSt != nullptr && liveSt.HasKey(L"addonsDir"))
                {
                    const auto d = std::wstring(liveSt.GetNamedString(L"addonsDir", L"").c_str());
                    if (!d.empty()) addonsDir = d;
                }
                bool stoppedDaemon = false;
                iopt.beforeFinalize = [&]() {
                    stoppedDaemon = shutdownRunningDaemonIfRequested(doRestart);
                };
                wsa::addon::AddonManager mgr(addonsDir);
                const auto rec = (id == "gms") ? mgr.InstallGmsAddon(iopt) : mgr.InstallArm64Addon(iopt);
                const bool restartedDaemon = restartDaemonIfNeeded(stoppedDaemon, reopenSettingsTab);

                JsonObject out;
                out.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
                out.SetNamedValue(L"addon", recordToJson(rec));
                out.SetNamedValue(L"daemonStoppedForApply", JsonValue::CreateBooleanValue(stoppedDaemon));
                out.SetNamedValue(L"daemonRestarted", JsonValue::CreateBooleanValue(restartedDaemon));
                out.SetNamedValue(
                    L"restartRequired", JsonValue::CreateBooleanValue(liveSt != nullptr && !stoppedDaemon));
                std::cout << ToUtf8(out.Stringify().c_str()) << '\n';
                return 0;
            }
            else if (sub == "enable" || sub == "disable")
            {
                if (idx >= argc)
                {
                    throw std::invalid_argument("addon " + sub + " requires <id>");
                }
                const std::string id = Narrow(argv[idx++]);
                bool doRestart = false;
                std::string reopenSettingsTab;
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--addons-dir" && idx < argc)
                    {
                        addonsDir = argv[idx++];
                        explicitAddonsDir = true;
                    }
                    else if (opt == L"--restart")
                    {
                        doRestart = true;
                    }
                    else if (opt == L"--reopen-settings" && idx < argc)
                    {
                        reopenSettingsTab = Narrow(argv[idx++]);
                    }
                    else
                    {
                        throw std::invalid_argument("unknown addon " + sub + " option: " + Narrow(opt));
                    }
                }
                const auto liveSt = queryLiveDaemonStatus();
                if (!explicitAddonsDir && liveSt != nullptr && liveSt.HasKey(L"addonsDir"))
                {
                    const auto d = std::wstring(liveSt.GetNamedString(L"addonsDir", L"").c_str());
                    if (!d.empty()) addonsDir = d;
                }
                wsa::addon::AddonManager mgr(addonsDir);
                if (!mgr.GetAddon(id).installed)
                {
                    throw std::runtime_error("addon '" + id + "' is not installed");
                }
                const bool stoppedDaemon = shutdownRunningDaemonIfRequested(doRestart);
                const auto rec = mgr.SetAddonEnabled(id, sub == "enable");
                const bool restartedDaemon = restartDaemonIfNeeded(stoppedDaemon, reopenSettingsTab);

                JsonObject out;
                out.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
                out.SetNamedValue(L"addon", recordToJson(rec));
                out.SetNamedValue(L"daemonStoppedForApply", JsonValue::CreateBooleanValue(stoppedDaemon));
                out.SetNamedValue(L"daemonRestarted", JsonValue::CreateBooleanValue(restartedDaemon));
                out.SetNamedValue(
                    L"restartRequired", JsonValue::CreateBooleanValue(liveSt != nullptr && !stoppedDaemon));
                std::cout << ToUtf8(out.Stringify().c_str()) << '\n';
                return 0;
            }
            else if (sub == "uninstall")
            {
                if (idx >= argc)
                {
                    throw std::invalid_argument("addon uninstall requires <id>");
                }
                const std::string id = Narrow(argv[idx++]);
                bool doRestart = false;
                std::string reopenSettingsTab;
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--addons-dir" && idx < argc)
                    {
                        addonsDir = argv[idx++];
                        explicitAddonsDir = true;
                    }
                    else if (opt == L"--restart")
                    {
                        doRestart = true;
                    }
                    else if (opt == L"--reopen-settings" && idx < argc)
                    {
                        reopenSettingsTab = Narrow(argv[idx++]);
                    }
                    else
                    {
                        throw std::invalid_argument("unknown addon uninstall option: " + Narrow(opt));
                    }
                }
                const auto liveSt = queryLiveDaemonStatus();
                if (!explicitAddonsDir && liveSt != nullptr && liveSt.HasKey(L"addonsDir"))
                {
                    const auto d = std::wstring(liveSt.GetNamedString(L"addonsDir", L"").c_str());
                    if (!d.empty()) addonsDir = d;
                }
                wsa::addon::AddonManager mgr(addonsDir);
                const bool wasInstalled = mgr.GetAddon(id).installed;
                const bool stoppedDaemon = wasInstalled ? shutdownRunningDaemonIfRequested(doRestart) : false;
                mgr.UninstallAddon(id);
                const bool restartedDaemon = restartDaemonIfNeeded(stoppedDaemon, reopenSettingsTab);

                JsonObject out;
                out.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
                out.SetNamedValue(L"uninstalled", JsonValue::CreateStringValue(winrt::hstring(Widen(id))));
                out.SetNamedValue(L"daemonStoppedForApply", JsonValue::CreateBooleanValue(stoppedDaemon));
                out.SetNamedValue(L"daemonRestarted", JsonValue::CreateBooleanValue(restartedDaemon));
                out.SetNamedValue(
                    L"restartRequired", JsonValue::CreateBooleanValue(liveSt != nullptr && !stoppedDaemon));
                std::cout << ToUtf8(out.Stringify().c_str()) << '\n';
                return 0;
            }
            else
            {
                throw std::invalid_argument("unknown addon subcommand: " + sub);
            }
        }
        else if (cmd == "gms")
        {
            if (idx >= argc)
            {
                std::cerr << "gms requires subcommand: status|enable|freeze|unfreeze|disable|auto|policy|config\n";
                return 2;
            }
            const std::string sub = Narrow(argv[idx++]);
            if (sub == "status")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"gms_status"));
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--apps")
                    {
                        req.SetNamedValue(L"includeApps", JsonValue::CreateBooleanValue(true));
                    }
                    else if (opt == L"--package" && idx < argc)
                    {
                        req.SetNamedValue(
                            L"packageName",
                            JsonValue::CreateStringValue(winrt::hstring(argv[idx++])));
                    }
                    else
                    {
                        throw std::invalid_argument("unknown gms status option: " + Narrow(opt));
                    }
                }
                timeout = std::chrono::seconds(20);
            }
            else if (sub == "enable" || sub == "freeze" || sub == "unfreeze"
                     || sub == "disable" || sub == "auto")
            {
                if (idx < argc)
                {
                    throw std::invalid_argument("unexpected extra argument for gms " + sub);
                }
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"gms_control"));
                req.SetNamedValue(
                    L"action", JsonValue::CreateStringValue(winrt::to_hstring(sub)));
                timeout = std::chrono::seconds(35);
            }
            else if (sub == "policy")
            {
                if (idx + 1 >= argc)
                {
                    std::cerr << "gms policy requires <package> <auto|force_on|force_off>\n";
                    return 2;
                }
                const std::string pkg = Narrow(argv[idx++]);
                const std::string pol = Narrow(argv[idx++]);
                if (idx < argc)
                {
                    throw std::invalid_argument("unexpected extra argument for gms policy");
                }
                if (pol != "auto" && pol != "force_on" && pol != "force_off")
                {
                    throw std::invalid_argument(
                        "gms policy must be auto, force_on, or force_off (got: " + pol + ")");
                }
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"gms_control"));
                req.SetNamedValue(
                    L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(pkg)));
                req.SetNamedValue(
                    L"policy", JsonValue::CreateStringValue(winrt::to_hstring(pol)));
                timeout = std::chrono::seconds(20);
            }
            else if (sub == "config")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"gms_control"));
                bool any = false;
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--freeze-delay" && idx < argc)
                    {
                        const int s1 = std::stoi(Narrow(argv[idx++]));
                        req.SetNamedValue(
                            L"stage1FreezeDelaySec", JsonValue::CreateNumberValue(s1));
                        any = true;
                    }
                    else if (opt == L"--disable-delay" && idx < argc)
                    {
                        const int s2 = std::stoi(Narrow(argv[idx++]));
                        req.SetNamedValue(
                            L"stage2DisableDelaySec", JsonValue::CreateNumberValue(s2));
                        any = true;
                    }
                    else
                    {
                        throw std::invalid_argument("unknown gms config option: " + Narrow(opt));
                    }
                }
                if (!any)
                {
                    std::cerr << "gms config requires --freeze-delay SEC and/or --disable-delay SEC\n";
                    return 2;
                }
                timeout = std::chrono::seconds(20);
            }
            else
            {
                std::cerr << "unknown gms subcommand: " << sub << '\n';
                return 2;
            }
        }
        else if (cmd == "settings")
        {
            std::string tab = "addons";
            std::wstring shotPath;
            bool closeOnly = false;
            while (idx < argc)
            {
                const std::wstring_view opt = argv[idx++];
                if (opt == L"--tab" && idx < argc)
                {
                    tab = Narrow(argv[idx++]);
                    for (char& c : tab)
                    {
                        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
                    }
                    if (tab != "addons" && tab != "apps" && tab != "performance" && tab != "system")
                    {
                        throw std::invalid_argument(
                            "settings --tab must be addons, apps, performance, or system");
                    }
                }
                else if (opt == L"--screenshot" && idx < argc)
                {
                    const std::filesystem::path rawP(argv[idx++]);
                    for (const auto& part : rawP)
                    {
                        if (part == L"..")
                        {
                            throw std::invalid_argument("settings --screenshot path must not contain '..'");
                        }
                    }
                    shotPath = std::filesystem::absolute(rawP).wstring();
                }
                else if (opt == L"--close")
                {
                    closeOnly = true;
                }
                else
                {
                    throw std::invalid_argument("unknown settings option: " + Narrow(opt));
                }
            }
            if (closeOnly)
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"close_settings"));
                timeout = std::chrono::seconds(15);
            }
            else if (!shotPath.empty())
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"settings_screenshot"));
                req.SetNamedValue(L"tab", JsonValue::CreateStringValue(winrt::to_hstring(tab)));
                req.SetNamedValue(L"outPath", JsonValue::CreateStringValue(shotPath));
                allowAutoStart = true;
                timeout = std::chrono::seconds(45);
            }
            else
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"settings"));
                req.SetNamedValue(L"tab", JsonValue::CreateStringValue(winrt::to_hstring(tab)));
                allowAutoStart = true;
                timeout = std::chrono::seconds(30);
            }
        }
        else if (cmd == "config")
        {
            std::string sub = "get";
            if (idx < argc && argv[idx][0] != L'-')
            {
                sub = Narrow(argv[idx++]);
            }
            if (sub == "get" || sub == "status")
            {
                if (idx < argc)
                {
                    throw std::invalid_argument("unexpected extra argument for config get");
                }
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"settings_get"));
                timeout = std::chrono::seconds(15);
            }
            else if (sub == "set")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"settings_set"));
                bool any = false;
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--cpus" && idx < argc)
                    {
                        req.SetNamedValue(
                            L"cpus", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
                        any = true;
                    }
                    else if (opt == L"--mem" && idx < argc)
                    {
                        req.SetNamedValue(
                            L"memMb", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
                        any = true;
                    }
                    else if (opt == L"--idle-reclaim" && idx < argc)
                    {
                        req.SetNamedValue(
                            L"idleReclaimSeconds",
                            JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
                        any = true;
                    }
                    else if (opt == L"--min-headroom" && idx < argc)
                    {
                        req.SetNamedValue(
                            L"minGuestHeadroomMb",
                            JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
                        any = true;
                    }
                    else if (opt == L"--shared-dir" && idx < argc)
                    {
                        req.SetNamedValue(L"sharedDir", JsonValue::CreateStringValue(argv[idx++]));
                        any = true;
                    }
                    else if (opt == L"--window-mode" && idx < argc)
                    {
                        req.SetNamedValue(L"windowMode", JsonValue::CreateStringValue(argv[idx++]));
                        any = true;
                    }
                    else if (opt == L"--apply-open")
                    {
                        req.SetNamedValue(L"applyOpen", JsonValue::CreateBooleanValue(true));
                    }
                    else
                    {
                        throw std::invalid_argument("unknown config set option: " + Narrow(opt));
                    }
                }
                if (!any)
                {
                    throw std::invalid_argument(
                        "config set requires at least one of --cpus, --mem, --idle-reclaim, --shared-dir, --window-mode");
                }
                timeout = std::chrono::seconds(30);
            }
            else
            {
                throw std::invalid_argument("unknown config subcommand: " + sub + " (expected get|set)");
            }
        }
        else if (cmd == "diagnostics")
        {
            if (idx >= argc || Narrow(argv[idx++]) != "export")
            {
                std::cerr << "diagnostics requires subcommand: export [output.zip]\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"export_diagnostics"));
            if (idx < argc)
            {
                const std::filesystem::path rawP(argv[idx++]);
                for (const auto& part : rawP)
                {
                    if (part == L"..")
                    {
                        throw std::invalid_argument("diagnostics export path must not contain '..'");
                    }
                }
                req.SetNamedValue(
                    L"outputPath", JsonValue::CreateStringValue(std::filesystem::absolute(rawP).wstring()));
            }
            if (idx < argc)
            {
                throw std::invalid_argument("unexpected extra argument for diagnostics export");
            }
            timeout = std::chrono::seconds(60);
        }
        else if (cmd == "toast-activate")
        {
            if (idx >= argc)
            {
                std::cerr << "toast-activate requires <wsa-toast://...>\n";
                return 2;
            }
            const std::string uri = ToUtf8(argv[idx++]);
            const auto params = ParseUriQuery(uri);
            const auto pipeIt = params.find("pipe");
            if (!explicitPipe && pipeIt != params.end() && !pipeIt->second.empty())
            {
                pipePath = Widen(pipeIt->second);
            }
            const auto keyIt = params.find("key");
            const auto pkgIt = params.find("pkg");
            if (keyIt == params.end() || keyIt->second.empty())
            {
                std::cerr << "toast-activate URI missing key parameter\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"notifications_activate"));
            req.SetNamedValue(
                L"key", JsonValue::CreateStringValue(winrt::to_hstring(keyIt->second)));
            if (pkgIt != params.end() && !pkgIt->second.empty())
            {
                req.SetNamedValue(
                    L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(pkgIt->second)));
            }
            allowAutoStart = true;
            timeout = std::chrono::seconds(90);
        }
        else if (cmd == "media")
        {
            const std::string sub = (idx < argc) ? Narrow(argv[idx++]) : "status";
            if (sub == "status")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"media_status"));
            }
            else if (sub == "reset-stats")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"media_reset_stats"));
            }
            else
            {
                throw std::invalid_argument("unknown media subcommand: " + sub + " (expected status|reset-stats)");
            }
            timeout = std::chrono::seconds(15);
        }
        else if (cmd == "camera")
        {
            const std::string sub = (idx < argc) ? Narrow(argv[idx++]) : "status";
            if (sub == "status")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"camera_status"));
            }
            else if (sub == "set-mode")
            {
                if (idx >= argc)
                {
                    throw std::invalid_argument("camera set-mode requires auto|physical|synthetic|disabled");
                }
                const std::string mode = Narrow(argv[idx++]);
                if (mode != "auto" && mode != "physical" && mode != "synthetic" && mode != "disabled")
                {
                    throw std::invalid_argument("camera mode must be auto|physical|synthetic|disabled");
                }
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"camera_set_mode"));
                req.SetNamedValue(L"mode", JsonValue::CreateStringValue(winrt::to_hstring(mode)));
            }
            else
            {
                throw std::invalid_argument("unknown camera subcommand: " + sub + " (expected status|set-mode)");
            }
            timeout = std::chrono::seconds(15);
        }
        else if (cmd == "focus")
        {
            if (idx + 1 >= argc)
            {
                throw std::invalid_argument("focus requires <windowId> <true|false>");
            }
            const uint32_t winId = std::stoul(Narrow(argv[idx++]));
            const std::string val = Narrow(argv[idx++]);
            const bool focused = (val == "true" || val == "1" || val == "on");
            if (!focused && val != "false" && val != "0" && val != "off")
            {
                throw std::invalid_argument("focus state must be true|false");
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"win_focus"));
            req.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
            req.SetNamedValue(L"focused", JsonValue::CreateBooleanValue(focused));
            timeout = std::chrono::seconds(15);
        }
        else if (cmd == "gamepad")
        {
            const std::string sub = (idx < argc) ? Narrow(argv[idx++]) : "status";
            if (sub == "status")
            {
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"gamepad_status"));
            }
            else if (sub == "button")
            {
                if (idx + 2 >= argc)
                {
                    throw std::invalid_argument("gamepad button requires <windowId> <button> <down|up|tap> [--controller 0..3]");
                }
                const uint32_t winId = std::stoul(Narrow(argv[idx++]));
                const std::string btn = Narrow(argv[idx++]);
                const std::string act = Narrow(argv[idx++]);
                uint32_t controller = 0;
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--controller" && idx < argc)
                    {
                        controller = std::stoul(Narrow(argv[idx++]));
                    }
                    else
                    {
                        throw std::invalid_argument("unknown gamepad button option: " + Narrow(opt));
                    }
                }
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"gamepad_button"));
                req.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
                req.SetNamedValue(L"button", JsonValue::CreateStringValue(winrt::to_hstring(btn)));
                req.SetNamedValue(L"action", JsonValue::CreateStringValue(winrt::to_hstring(act)));
                req.SetNamedValue(L"controllerId", JsonValue::CreateNumberValue(controller));
            }
            else if (sub == "axes")
            {
                if (idx >= argc)
                {
                    throw std::invalid_argument("gamepad axes requires <windowId> [--lx F] [--ly F] [--rx F] [--ry F] [--lt F] [--rt F] [--hat-x F] [--hat-y F] [--controller 0..3] [--fast]");
                }
                const uint32_t winId = std::stoul(Narrow(argv[idx++]));
                double lx = 0, ly = 0, rx = 0, ry = 0, lt = 0, rt = 0, hx = 0, hy = 0;
                uint32_t controller = 0;
                bool fast = false;
                while (idx < argc)
                {
                    const std::wstring_view opt = argv[idx++];
                    if (opt == L"--lx" && idx < argc) lx = std::stod(Narrow(argv[idx++]));
                    else if (opt == L"--ly" && idx < argc) ly = std::stod(Narrow(argv[idx++]));
                    else if (opt == L"--rx" && idx < argc) rx = std::stod(Narrow(argv[idx++]));
                    else if (opt == L"--ry" && idx < argc) ry = std::stod(Narrow(argv[idx++]));
                    else if (opt == L"--lt" && idx < argc) lt = std::stod(Narrow(argv[idx++]));
                    else if (opt == L"--rt" && idx < argc) rt = std::stod(Narrow(argv[idx++]));
                    else if (opt == L"--hat-x" && idx < argc) hx = std::stod(Narrow(argv[idx++]));
                    else if (opt == L"--hat-y" && idx < argc) hy = std::stod(Narrow(argv[idx++]));
                    else if (opt == L"--controller" && idx < argc) controller = std::stoul(Narrow(argv[idx++]));
                    else if (opt == L"--fast") fast = true;
                    else throw std::invalid_argument("unknown gamepad axes option: " + Narrow(opt));
                }
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"gamepad_axes"));
                req.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
                req.SetNamedValue(L"controllerId", JsonValue::CreateNumberValue(controller));
                req.SetNamedValue(L"axisX", JsonValue::CreateNumberValue(lx));
                req.SetNamedValue(L"axisY", JsonValue::CreateNumberValue(ly));
                req.SetNamedValue(L"axisZ", JsonValue::CreateNumberValue(rx));
                req.SetNamedValue(L"axisRz", JsonValue::CreateNumberValue(ry));
                req.SetNamedValue(L"axisLTrigger", JsonValue::CreateNumberValue(lt));
                req.SetNamedValue(L"axisRTrigger", JsonValue::CreateNumberValue(rt));
                req.SetNamedValue(L"axisHatX", JsonValue::CreateNumberValue(hx));
                req.SetNamedValue(L"axisHatY", JsonValue::CreateNumberValue(hy));
                req.SetNamedValue(L"fast", JsonValue::CreateBooleanValue(fast));
            }
            else
            {
                throw std::invalid_argument("unknown gamepad subcommand: " + sub + " (expected status|button|axes)");
            }
            timeout = std::chrono::seconds(15);
        }
        else
        {
            std::cerr << "unknown command: " << cmd << '\n';
            PrintUsage();
            return 2;
        }

        if (allowAutoStart)
        {
            EnsureDaemonRunningIfDefaultPipe(pipePath);
        }

        DaemonRpcClient client(pipePath);
        if (!allowAutoStart && cmd == "shutdown" && !client.Ping(std::chrono::milliseconds(1500)))
        {
            std::cerr << "wsa-ctl error: wsa-daemon is not running on pipe " << Narrow(pipePath) << '\n';
            return 1;
        }
        const auto resp = client.Call(req, timeout);
        std::cout << ToUtf8(resp.Stringify().c_str()) << '\n';
        return resp.GetNamedBoolean(L"ok", false) ? 0 : 1;
    }
    catch (const std::invalid_argument& e)
    {
        std::cerr << "wsa-ctl argument error: " << e.what() << '\n';
        return 2;
    }
    catch (const std::out_of_range& e)
    {
        std::cerr << "wsa-ctl argument out of range: " << e.what() << '\n';
        return 2;
    }
    catch (const std::exception& e)
    {
        std::cerr << "wsa-ctl error: " << e.what() << '\n';
        return 1;
    }
}
