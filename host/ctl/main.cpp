#include "../core/DaemonRpc.h"
#include "../core/TextUtil.h"

#include <winrt/Windows.Data.Json.h>
#include <winrt/Windows.Foundation.Collections.h>

#include <chrono>
#include <iostream>
#include <string>
#include <vector>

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
        << "  mem                        query virtio-balloon + host crosvm Working Set\n"
        << "  reclaim [--target-mb N] [--force]  inflate virtio-balloon + trim host Working Set\n"
        << "  deflate                    deflate virtio-balloon back to 0\n"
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
        if (a == L"--daemon-pipe" && idx + 1 < argc)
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
        else if (cmd == "shutdown")
        {
            req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"shutdown"));
            timeout = std::chrono::seconds(60);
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
