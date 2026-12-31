#include "../core/DaemonRpc.h"
#include "../core/TextUtil.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <chrono>
#include <iostream>
#include <sstream>
#include <string>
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
        << "  list-apps                  list installed launchable Android apps (Protocol v1.6)\n"
        << "  install <apk> <package>    stream-install APK via wsa-daemon (0 ADB)\n"
        << "  launch <package> [opts]    open Android app window on persistent VM\n"
        << "    --activity NAME          optional Activity class\n"
        << "    --width N --height N     window pixels (default 720x1080)\n"
        << "    --density N|auto         Android density DPI (default auto)\n"
        << "    --fps N|auto             refresh rate Hz (default auto)\n"
        << "    --screenshot PATH        capture presented zero-copy frame PNG\n"
        << "    --wait-frame             wait for first zero-copy GPU frame before returning\n"
        << "    --extra KEY=VALUE        launch Intent string extra (repeatable)\n"
        << "  launcher                   open native WinUI 3 Android App Launcher window\n"
        << "  close <windowId>           close Android window (VM stays alive)\n"
        << "  screenshot <winId> <path>  capture live zero-copy GPU texture PNG of window\n"
        << "  resize <winId> <W> <H> [--density DPI]  dynamically resize window & hardware scanout\n"
        << "  tap <winId> <x> <y>        inject pointer tap into window (0 ADB)\n"
        << "  text <winId> <utf8Text>    commit UTF-8 / Chinese IME text into window (0 ADB)\n"
        << "  key <winId> <keyCode> [--ctrl] [--shift] [--alt]  inject key down+up into window\n"
        << "  scroll <winId> <x> <y> <vScroll> [hScroll]  inject wheel scroll into window\n"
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
        << "  shutdown                   gracefully shut down Android VM and stop wsa-daemon\n";
}
}  // namespace

int wmain(int argc, wchar_t** argv)
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    winrt::init_apartment(winrt::apartment_type::multi_threaded);

    std::wstring pipePath = DaemonRpcClient::DefaultPipePath();
    int idx = 1;
    while (idx < argc)
    {
        const std::wstring_view a = argv[idx];
        if ((a == L"--daemon-pipe" || a == L"--pipe") && idx + 1 < argc)
        {
            pipePath = argv[idx + 1];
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
    DaemonRpcClient client(pipePath);

    try
    {
        JsonObject req;
        std::chrono::seconds timeout(30);

        if (cmd == "status")
        {
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"status"));
        }
        else if (cmd == "list-apps")
        {
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"list_apps"));
        }
        else if (cmd == "install")
        {
            if (idx + 1 >= argc)
            {
                std::cerr << "install requires <apk> <package>\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"install"));
            req.SetNamedValue(L"apkPath", JsonValue::CreateStringValue(argv[idx]));
            req.SetNamedValue(L"packageName", JsonValue::CreateStringValue(argv[idx + 1]));
            timeout = std::chrono::seconds(180);
        }
        else if (cmd == "launch")
        {
            if (idx >= argc)
            {
                std::cerr << "launch requires <package>\n";
                return 2;
            }
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"launch"));
            req.SetNamedValue(L"packageName", JsonValue::CreateStringValue(argv[idx++]));
            JsonObject extras;
            bool hasExtras = false;
            while (idx < argc)
            {
                const std::wstring_view opt = argv[idx++];
                if (opt == L"--activity" && idx < argc)
                {
                    req.SetNamedValue(L"activity", JsonValue::CreateStringValue(argv[idx++]));
                }
                else if (opt == L"--width" && idx < argc)
                {
                    req.SetNamedValue(
                        L"width", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
                }
                else if (opt == L"--height" && idx < argc)
                {
                    req.SetNamedValue(
                        L"height", JsonValue::CreateNumberValue(std::stoul(Narrow(argv[idx++]))));
                }
                else if (opt == L"--density" && idx < argc)
                {
                    const std::wstring_view val = argv[idx++];
                    if (val == L"auto")
                    {
                        req.SetNamedValue(L"autoDensity", JsonValue::CreateBooleanValue(true));
                    }
                    else
                    {
                        req.SetNamedValue(
                            L"densityDpi", JsonValue::CreateNumberValue(std::stoul(Narrow(val))));
                    }
                }
                else if (opt == L"--fps" && idx < argc)
                {
                    const std::wstring_view val = argv[idx++];
                    if (val == L"auto")
                    {
                        req.SetNamedValue(L"autoFps", JsonValue::CreateBooleanValue(true));
                    }
                    else
                    {
                        req.SetNamedValue(
                            L"fps", JsonValue::CreateNumberValue(std::stoul(Narrow(val))));
                    }
                }
                else if (opt == L"--screenshot" && idx < argc)
                {
                    req.SetNamedValue(L"screenshotPath", JsonValue::CreateStringValue(argv[idx++]));
                }
                else if (opt == L"--wait-frame")
                {
                    req.SetNamedValue(L"waitForFrame", JsonValue::CreateBooleanValue(true));
                }
                else if (opt == L"--extra" && idx < argc)
                {
                    const std::string kv = Narrow(argv[idx++]);
                    const auto eq = kv.find('=');
                    if (eq != std::string::npos && eq > 0)
                    {
                        extras.SetNamedValue(
                            winrt::to_hstring(kv.substr(0, eq)),
                            JsonValue::CreateStringValue(winrt::to_hstring(kv.substr(eq + 1))));
                        hasExtras = true;
                    }
                }
            }
            if (hasExtras)
            {
                req.SetNamedValue(L"stringExtras", extras);
            }
            timeout = std::chrono::seconds(90);
        }
        else if (cmd == "launcher")
        {
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"launcher"));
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
        else
        {
            std::cerr << "unknown command: " << cmd << '\n';
            PrintUsage();
            return 2;
        }

        const auto resp = client.Call(req, timeout);
        std::cout << ToUtf8(resp.Stringify().c_str()) << '\n';
        return resp.GetNamedBoolean(L"ok", false) ? 0 : 1;
    }
    catch (const std::exception& e)
    {
        std::cerr << "wsa-ctl error: " << e.what() << '\n';
        return 1;
    }
}
