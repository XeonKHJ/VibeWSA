#include "BridgeGateway.h"
#include "ClipboardSync.h"
#include "MemoryGovernor.h"
#include "NetworkMonitor.h"
#include "SharedFolderSync.h"
#include "TrayIcon.h"
#include "VmSupervisor.h"
#include "../core/DaemonRpc.h"
#include "../core/TextUtil.h"

#include <shellapi.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>

namespace
{
struct DaemonOptions
{
    std::filesystem::path runtimeDir;
    std::filesystem::path imageDir;
    std::filesystem::path diskDir;
    std::filesystem::path logDir;
    std::filesystem::path sharedDir;
    std::filesystem::path windowHostExe;
    std::wstring daemonPipe = DaemonRpcClient::DefaultPipePath();
    uint32_t cpus = 4;
    uint32_t memMb = 4096;
    uint32_t idleReclaimSeconds = 60;
    uint32_t minGuestHeadroomMb = 1280;
    uint32_t connectWaitSeconds = 180;
    bool enableAudio = true;
    bool enableAudioCapture = true;
    bool enableTray = false;
    bool enableConsolePipe = false;
};

std::atomic<bool> g_shutdownRequested{false};
std::mutex g_shutdownMutex;
std::condition_variable g_shutdownCv;

void RequestShutdown()
{
    if (!g_shutdownRequested.exchange(true, std::memory_order_acq_rel))
    {
        g_shutdownCv.notify_all();
    }
}

BOOL WINAPI ConsoleCtrlHandler(DWORD ctrlType)
{
    if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_CLOSE_EVENT || ctrlType == CTRL_BREAK_EVENT
        || ctrlType == CTRL_LOGOFF_EVENT || ctrlType == CTRL_SHUTDOWN_EVENT)
    {
        RequestShutdown();
        return TRUE;
    }
    return FALSE;
}

std::filesystem::path DefaultLocalAppDataSubdir(const wchar_t* rel)
{
    wchar_t buf[MAX_PATH]{};
    const DWORD n = ::GetEnvironmentVariableW(L"LOCALAPPDATA", buf, static_cast<DWORD>(std::size(buf)));
    if (n > 0 && n < std::size(buf))
    {
        return std::filesystem::path(buf) / L"WsaWhp" / rel;
    }
    return std::filesystem::path(rel);
}

std::filesystem::path DefaultWindowHostExe()
{
    wchar_t selfPath[MAX_PATH]{};
    ::GetModuleFileNameW(nullptr, selfPath, static_cast<DWORD>(std::size(selfPath)));
    const auto selfDir = std::filesystem::path(selfPath).parent_path();
    const auto sibling = selfDir / L"wsa-window-host.exe";
    if (std::filesystem::is_regular_file(sibling))
    {
        return sibling;
    }
    // Repo layout: host/daemon/bin/Release/x64 -> host/window-host/bin/Release/x64
    const auto repoSibling =
        selfDir / L".." / L".." / L".." / L".." / L"window-host" / L"bin" / L"Release" / L"x64"
        / L"wsa-window-host.exe";
    if (std::filesystem::is_regular_file(repoSibling))
    {
        return std::filesystem::weakly_canonical(repoSibling);
    }
    return sibling;
}

DaemonOptions ParseArgs(int argc, wchar_t** argv)
{
    DaemonOptions opt;
    opt.runtimeDir = DefaultLocalAppDataSubdir(L"runtime");
    opt.imageDir = DefaultLocalAppDataSubdir(L"images\\c2");
    opt.logDir = DefaultLocalAppDataSubdir(L"logs\\daemon");
    opt.sharedDir = SharedFolderSync::DefaultHostSharedDir();
    opt.windowHostExe = DefaultWindowHostExe();

    auto needVal = [&](int& i, std::wstring_view flag) -> std::wstring {
        if (i + 1 >= argc)
        {
            throw std::invalid_argument("missing value for " + Narrow(flag));
        }
        return argv[++i];
    };

    for (int i = 1; i < argc; ++i)
    {
        const std::wstring_view a = argv[i];
        if (a == L"--runtime-dir") opt.runtimeDir = needVal(i, a);
        else if (a == L"--image-dir") opt.imageDir = needVal(i, a);
        else if (a == L"--disk-dir") opt.diskDir = needVal(i, a);
        else if (a == L"--log-dir") opt.logDir = needVal(i, a);
        else if (a == L"--shared-dir") opt.sharedDir = needVal(i, a);
        else if (a == L"--window-host") opt.windowHostExe = needVal(i, a);
        else if (a == L"--daemon-pipe") opt.daemonPipe = needVal(i, a);
        else if (a == L"--cpus") opt.cpus = std::stoul(Narrow(needVal(i, a)));
        else if (a == L"--mem") opt.memMb = std::stoul(Narrow(needVal(i, a)));
        else if (a == L"--idle-reclaim-seconds")
            opt.idleReclaimSeconds = std::stoul(Narrow(needVal(i, a)));
        else if (a == L"--min-headroom-mb")
            opt.minGuestHeadroomMb = std::stoul(Narrow(needVal(i, a)));
        else if (a == L"--connect-wait-seconds")
            opt.connectWaitSeconds = std::stoul(Narrow(needVal(i, a)));
        else if (a == L"--no-audio") opt.enableAudio = false;
        else if (a == L"--no-audio-capture") opt.enableAudioCapture = false;
        else if (a == L"--tray") opt.enableTray = true;
        else if (a == L"--console-pipe") opt.enableConsolePipe = true;
        else if (a == L"--help" || a == L"-h")
        {
            std::cout
                << "usage: wsa-daemon [options]\n"
                << "  --runtime-dir PATH           WHP runtime dir (crosvm.exe + gfxstream_backend.dll)\n"
                << "  --image-dir PATH             packaged aosp_whp_x86_64 image dir\n"
                << "  --disk-dir PATH              optional writable sparse os.img + userdata.img dir\n"
                << "  --log-dir PATH               VM & daemon log directory\n"
                << "  --shared-dir PATH            scoped host shared folder (default %USERPROFILE%\\Downloads\\WSA)\n"
                << "  --window-host PATH           path to wsa-window-host.exe\n"
                << "  --daemon-pipe PATH           local RPC pipe (default \\\\.\\pipe\\WsaDaemon)\n"
                << "  --cpus N --mem MiB           vCPU count (default 4) & guest RAM MiB (default 4096)\n"
                << "  --idle-reclaim-seconds N     auto virtio-balloon reclaim idle delay (default 60, 0=off)\n"
                << "  --min-headroom-mb MiB        minimum guest RAM headroom outside balloon (default 1280)\n"
                << "  --no-audio                   use silent null virtio-snd backend instead of WASAPI\n"
                << "  --no-audio-capture           disable host WASAPI microphone pass-through\n"
                << "  --tray                       show Windows system tray icon + menu\n"
                << "  --console-pipe               attach hvc1 console pipe for graceful S5 shutdown\n";
            throw std::runtime_error("help");
        }
        else
        {
            throw std::invalid_argument("unknown argument: " + Narrow(a));
        }
    }
    return opt;
}
}  // namespace

int wmain(int argc, wchar_t** argv)
{
    std::cout << std::unitbuf;
    std::cerr << std::unitbuf;
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    ::SetConsoleCtrlHandler(&ConsoleCtrlHandler, TRUE);

    DaemonOptions opt;
    try
    {
        opt = ParseArgs(argc, argv);
    }
    catch (const std::exception& e)
    {
        if (std::string(e.what()) == "help")
        {
            return 0;
        }
        std::cerr << "argument error: " << e.what() << '\n';
        return 2;
    }

    try
    {
        VmConfig vmCfg;
        vmCfg.runtimeDir = opt.runtimeDir;
        vmCfg.imageDir = opt.imageDir;
        vmCfg.diskDir = opt.diskDir.empty() ? opt.imageDir : opt.diskDir;
        vmCfg.logDir = opt.logDir;
        vmCfg.cpus = opt.cpus;
        vmCfg.memMb = opt.memMb;
        vmCfg.enableAudio = opt.enableAudio;
        vmCfg.enableAudioCapture = opt.enableAudioCapture;
        vmCfg.enableConsolePipe = opt.enableConsolePipe;

        VmSupervisor vm(vmCfg);
        BridgeGateway* gatewayPtr = nullptr;
        MemoryGovernor memGov(
            vm,
            [&gatewayPtr]() -> size_t { return gatewayPtr ? gatewayPtr->ActiveWindowCount() : 0; },
            opt.idleReclaimSeconds,
            opt.minGuestHeadroomMb);
        BridgeGateway gateway(vm, memGov, opt.daemonPipe, opt.windowHostExe);
        gatewayPtr = &gateway;
        gateway.SetShutdownCallback([] { RequestShutdown(); });

        NetworkMonitor netMon(vm, [&gateway](const auto& req) {
            return gateway.SetGuestNetworkConfig(req);
        });
        gateway.SetNetworkMonitor(&netMon);

        ClipboardSync clipSync(
            [&gateway](uint64_t knownSeq) { return gateway.GetGuestClipboard(knownSeq); },
            [&gateway](std::wstring_view text) { return gateway.SetGuestClipboard(text); },
            [&memGov, &gateway] {
                return memGov.IsIdleReclaimed() && gateway.ActiveWindowCount() == 0;
            });
        gateway.SetClipboardSync(&clipSync);

        SharedFolderSync::Callbacks sharedCbs;
        sharedCbs.listGuest = [&gateway](std::string_view afterPath) {
            return gateway.ListGuestShared(afterPath);
        };
        sharedCbs.putGuestDir = [&gateway](std::string_view rel, uint64_t mtimeMs) {
            return gateway.PutGuestSharedDir(rel, mtimeMs);
        };
        sharedCbs.putGuestFile = [&gateway](
                                     std::string_view rel,
                                     const std::filesystem::path& hostPath,
                                     uint64_t mtimeMs) {
            return gateway.PutGuestSharedFile(rel, hostPath, mtimeMs);
        };
        sharedCbs.getGuestFile = [&gateway](
                                     std::string_view rel,
                                     const std::filesystem::path& destTemp,
                                     uint64_t* totalOut,
                                     uint64_t* mtimeOut) {
            gateway.GetGuestSharedFile(rel, destTemp, totalOut, mtimeOut);
        };
        sharedCbs.deleteGuest = [&gateway](std::string_view rel) {
            return gateway.DeleteGuestShared(rel);
        };
        sharedCbs.isIdleReclaimed = [&memGov, &gateway] {
            return memGov.IsIdleReclaimed() && gateway.ActiveWindowCount() == 0;
        };
        SharedFolderSync sharedSync(opt.sharedDir, std::move(sharedCbs));
        gateway.SetSharedFolderSync(&sharedSync);

        // Start RPC server early so `wsa-ctl status` can observe boot progress
        DaemonRpcServer rpc(opt.daemonPipe, [&gateway](const auto& req) {
            return gateway.HandleRpc(req);
        });
        rpc.Start();
        std::cout << "daemon_rpc_listening pipe=" << Narrow(opt.daemonPipe) << '\n';

        vm.Start();
        gateway.Connect(std::chrono::seconds(opt.connectWaitSeconds));
        netMon.Start();
        if (gateway.NegotiatedMinor() >= 9u)
        {
            clipSync.Start();
            sharedSync.Start();
            std::cout << "daemon_g1_sync_started shared_dir=" << sharedSync.HostRootDir().string()
                      << '\n';
        }
        memGov.Start();
        std::cout << "daemon_ready crosvm_pid=" << vm.CrosvmPid()
                  << " protocol=1." << gateway.NegotiatedMinor()
                  << " idle_reclaim_sec=" << opt.idleReclaimSeconds << '\n';

        std::unique_ptr<TrayIcon> tray;
        if (opt.enableTray)
        {
            TrayIcon::Callbacks cbs;
            cbs.onOpenLauncher = [&gateway] {
                try
                {
                    gateway.HandleRpc(winrt::Windows::Data::Json::JsonObject::Parse(
                        L"{\"cmd\":\"launcher\"}"));
                }
                catch (const std::exception& e)
                {
                    std::cerr << "tray launcher error: " << e.what() << '\n';
                }
            };
            cbs.onOpenSharedFolder = [&sharedSync] {
                ::ShellExecuteW(
                    nullptr,
                    L"open",
                    sharedSync.HostRootDir().c_str(),
                    nullptr,
                    nullptr,
                    SW_SHOWNORMAL);
            };
            cbs.onReclaimMemory = [&memGov] { memGov.ReclaimIdle(0); };
            cbs.onShutdown = [] { RequestShutdown(); };
            tray = std::make_unique<TrayIcon>(std::move(cbs));
            tray->Start();
        }

        // Wait for shutdown signal OR unexpected VM exit
        while (!g_shutdownRequested.load(std::memory_order_acquire))
        {
            if (!vm.IsRunning())
            {
                std::cerr << "daemon_vm_exited_unexpectedly\n";
                break;
            }
            std::unique_lock lk(g_shutdownMutex);
            g_shutdownCv.wait_for(lk, std::chrono::milliseconds(500), [] {
                return g_shutdownRequested.load(std::memory_order_acquire);
            });
        }

        std::cout << "daemon_shutting_down\n";
        if (tray)
        {
            tray->Stop();
        }
        memGov.Stop();
        sharedSync.Stop();
        clipSync.Stop();
        netMon.Stop();
        rpc.Stop();
        gateway.Disconnect();
        const int vmExit = vm.Stop(std::chrono::seconds(45));
        std::cout << "daemon_exit vm_rc=" << vmExit << '\n';
        return vmExit == 0 ? 0 : 1;
    }
    catch (const std::exception& e)
    {
        std::cerr << "daemon_fatal: " << e.what() << '\n';
        return 1;
    }
}
