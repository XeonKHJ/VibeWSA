#include "BridgeGateway.h"
#include "GamepadMonitor.h"
#include "ClipboardSync.h"
#include "DesktopIntegration.h"
#include "NetworkMonitor.h"
#include "SharedFolderSync.h"
#include "../core/AddonManager.h"
#include "../core/DaemonRpc.h"
#include "../core/PackagePaths.h"
#include "../core/TextUtil.h"
#include "../core/WsaSettings.h"

#include <winrt/Windows.Foundation.Collections.h>

#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <thread>

using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

namespace
{
JsonObject MakeOk()
{
    JsonObject obj;
    obj.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    obj.SetNamedValue(
        L"daemonPid", JsonValue::CreateNumberValue(static_cast<double>(::GetCurrentProcessId())));
    return obj;
}

JsonObject MakeErr(const std::string& msg)
{
    JsonObject obj;
    obj.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
    obj.SetNamedValue(L"error", JsonValue::CreateStringValue(winrt::to_hstring(msg)));
    return obj;
}

JsonObject BalloonToJson(const BalloonSnapshot& b, bool idleReclaimed)
{
    JsonObject obj = MakeOk();
    obj.SetNamedValue(L"balloonAvailable", JsonValue::CreateBooleanValue(b.available));
    obj.SetNamedValue(
        L"balloonActualBytes", JsonValue::CreateNumberValue(static_cast<double>(b.balloonActualBytes)));
    obj.SetNamedValue(
        L"balloonActualMb",
        JsonValue::CreateNumberValue(static_cast<double>(b.balloonActualBytes) / (1024.0 * 1024.0)));
    obj.SetNamedValue(
        L"guestTotalMb",
        JsonValue::CreateNumberValue(static_cast<double>(b.guestTotalBytes) / (1024.0 * 1024.0)));
    obj.SetNamedValue(
        L"guestFreeMb",
        JsonValue::CreateNumberValue(static_cast<double>(b.guestFreeBytes) / (1024.0 * 1024.0)));
    obj.SetNamedValue(
        L"guestAvailableMb",
        JsonValue::CreateNumberValue(static_cast<double>(b.guestAvailableBytes) / (1024.0 * 1024.0)));
    obj.SetNamedValue(
        L"guestDiskCachesMb",
        JsonValue::CreateNumberValue(static_cast<double>(b.guestDiskCachesBytes) / (1024.0 * 1024.0)));
    obj.SetNamedValue(L"crosvmProcessCount", JsonValue::CreateNumberValue(b.hostRam.processCount));
    obj.SetNamedValue(L"crosvmWorkingSetMb", JsonValue::CreateNumberValue(b.hostRam.workingSetMb));
    obj.SetNamedValue(L"crosvmPrivateMb", JsonValue::CreateNumberValue(b.hostRam.privateCommitMb));
    obj.SetNamedValue(L"idleReclaimed", JsonValue::CreateBooleanValue(idleReclaimed));
    return obj;
}

std::wstring QuoteArg(const std::wstring& s)
{
    if (s.find_first_of(L" \t\"") == std::wstring::npos)
    {
        return s;
    }
    return L"\"" + s + L"\"";
}
}  // namespace

BridgeGateway::BridgeGateway(
    VmSupervisor& vm,
    MemoryGovernor& memGov,
    std::wstring daemonPipePath,
    std::filesystem::path windowHostExe)
    : m_vm(vm),
      m_memGov(memGov),
      m_daemonPipePath(std::move(daemonPipePath)),
      m_windowHostExe(std::move(windowHostExe))
{
}

BridgeGateway::~BridgeGateway()
{
    Disconnect();
}

std::wstring BridgeGateway::UiPipePath() const
{
    return L"\\\\.\\pipe\\" + Widen(m_vm.HostGuid()) + L"\\wsa-ui";
}

void BridgeGateway::Connect(std::chrono::seconds timeout)
{
    auto displayCtrl = std::make_unique<DisplayControlClient>(m_vm.DisplayCtrlPipe());
    displayCtrl->WaitReady(timeout);

    auto control = ControlClient::ConnectAndHelloWithRetry(
        m_vm.ControlPipe(), timeout, 6, "wsa-daemon");
    try
    {
        displayCtrl->ResizeDisplay(0, 256, 256, 160, 60);
    }
    catch (...)
    {
    }
    auto geomTx = std::make_unique<GeometryTxEngine>(*displayCtrl, *control);

    std::cout << "daemon_bridge_connected session_id=" << control->SessionId()
              << " protocol=1." << control->NegotiatedMinor() << '\n';
    {
        std::lock_guard lk(m_bridgeMutex);
        m_displayCtrl = std::move(displayCtrl);
        m_control = std::move(control);
        m_geometryTx = std::move(geomTx);
    }
    m_ready.store(true, std::memory_order_release);
    m_memGov.SetBeforeIdleReclaimCallback([this]() {
        if (!IsReady() || NegotiatedMinor() < 11u)
        {
            return;
        }
        try
        {
            std::lock_guard lk(m_bridgeMutex);
            if (!m_control || !m_control->GuestGmsInstalled())
            {
                return;
            }
            const auto st = m_control->GetGmsStatus();
            const std::string cur = ToUtf8(st.GetNamedString(L"gmsState", L"").c_str());
            if (cur != "disabled" && cur != "not_installed")
            {
                JsonObject req;
                req.SetNamedValue(L"action", JsonValue::CreateStringValue(L"disable"));
                m_control->SetGmsControl(req);
            }
        }
        catch (...)
        {
        }
    });
}

void BridgeGateway::Disconnect()
{
    m_ready.store(false, std::memory_order_release);
    StopWindowHost();
    std::lock_guard lk(m_bridgeMutex);
    m_geometryTx.reset();
    m_control.reset();
    m_displayCtrl.reset();
}

uint32_t BridgeGateway::NegotiatedMinor() const noexcept
{
    std::lock_guard lk(m_bridgeMutex);
    return m_control ? m_control->NegotiatedMinor() : 0u;
}

std::string BridgeGateway::SessionId() const
{
    std::lock_guard lk(m_bridgeMutex);
    return m_control ? m_control->SessionId() : std::string{};
}

size_t BridgeGateway::ActiveWindowCount() const
{
    std::lock_guard lk(m_windowsMutex);
    return m_windows.size();
}

bool BridgeGateway::IsWindowHostAliveLocked() const
{
    if (!m_uiProc)
    {
        return false;
    }
    DWORD code = 0;
    return ::GetExitCodeProcess(m_uiProc, &code) && code == STILL_ACTIVE;
}

void BridgeGateway::EnsureWindowHostRunning(
    bool openLauncher, bool openSettings, const std::string& settingsTab)
{
    std::lock_guard lk(m_uiProcMutex);
    if (IsWindowHostAliveLocked())
    {
        // Guard against a closing wsa-window-host whose UI RPC pipe already stopped while WinUI tears down.
        DaemonRpcClient probe(UiPipePath());
        if (probe.Ping(std::chrono::milliseconds(1000)))
        {
            return;
        }
        if (::WaitForSingleObject(m_uiProc, 1500) != WAIT_OBJECT_0)
        {
            ::TerminateProcess(m_uiProc, 0);
            ::WaitForSingleObject(m_uiProc, 2000);
        }
    }
    if (m_uiProc)
    {
        ::CloseHandle(m_uiProc);
        m_uiProc = nullptr;
        m_uiPid = 0;
    }
    if (m_windowHostExe.empty() || !std::filesystem::is_regular_file(m_windowHostExe))
    {
        throw std::runtime_error(
            "wsa-window-host.exe not found: " + m_windowHostExe.string());
    }

    std::wostringstream cmd;
    cmd << QuoteArg(m_windowHostExe.wstring())
        << L" --daemon-pipe " << QuoteArg(m_daemonPipePath)
        << L" --ui-pipe " << QuoteArg(UiPipePath())
        << L" --zerocopy-pipe " << QuoteArg(m_vm.ZeroCopyPipe());
    if (openLauncher)
    {
        cmd << L" --launcher";
    }
    if (openSettings)
    {
        cmd << L" --settings";
        if (!settingsTab.empty())
        {
            cmd << L" --settings-tab " << QuoteArg(Widen(settingsTab));
        }
    }
    std::wstring cmdLine = cmd.str();

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const BOOL ok = ::CreateProcessW(
        m_windowHostExe.c_str(),
        cmdLine.data(),
        nullptr,
        nullptr,
        FALSE,
        0,
        nullptr,
        m_windowHostExe.parent_path().c_str(),
        &si,
        &pi);
    if (!ok)
    {
        throw std::runtime_error(
            "CreateProcessW(wsa-window-host.exe) failed err=" + std::to_string(::GetLastError()));
    }
    ::CloseHandle(pi.hThread);
    m_uiProc = pi.hProcess;
    m_uiPid = pi.dwProcessId;
    std::cout << "daemon_spawned_window_host pid=" << pi.dwProcessId
              << " ui_pipe=" << Narrow(UiPipePath()) << '\n';

    // Wait for wsa-window-host UI RPC server to become ready
    DaemonRpcClient uiClient(UiPipePath());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (!IsWindowHostAliveLocked())
        {
            throw std::runtime_error("wsa-window-host.exe exited prematurely during startup");
        }
        if (uiClient.Ping(std::chrono::milliseconds(500)))
        {
            return;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    throw std::runtime_error("timed out waiting for wsa-window-host UI RPC server");
}

void BridgeGateway::StopWindowHost()
{
    HANDLE proc = nullptr;
    {
        std::lock_guard lk(m_uiProcMutex);
        if (IsWindowHostAliveLocked())
        {
            try
            {
                DaemonRpcClient uiClient(UiPipePath());
                JsonObject req;
                req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"quit"));
                uiClient.Call(req, std::chrono::seconds(5));
            }
            catch (...)
            {
            }
        }
        proc = m_uiProc;
        m_uiProc = nullptr;
        m_uiPid = 0;
    }
    if (proc)
    {
        if (::WaitForSingleObject(proc, 5000) != WAIT_OBJECT_0)
        {
            ::TerminateProcess(proc, 0);
            ::WaitForSingleObject(proc, 2000);
        }
        ::CloseHandle(proc);
    }
}

JsonObject BridgeGateway::HandleRpc(const JsonObject& req)
{
    const std::string cmd = ToUtf8(req.GetNamedString(L"cmd", L"").c_str());
    if (cmd == "status") return HandleStatus();
    if (cmd == "mem") return HandleMem();
    if (cmd == "reclaim") return HandleReclaim(req);
    if (cmd == "deflate") return HandleDeflate();
    if (cmd == "list_apps") return HandleListApps();
    if (cmd == "install") return HandleInstall(req);
    if (cmd == "uninstall") return HandleUninstall(req);
    if (cmd == "launch") return HandleLaunch(req);
    if (cmd == "launcher") return HandleOpenLauncher();
    if (cmd == "close_window") return HandleCloseWindow(req);
    if (cmd == "screenshot_window") return HandleScreenshotWindow(req);
    if (cmd == "resize_window") return HandleResizeWindow(req);
    if (cmd == "window_mode") return HandleWindowMode(req);
    if (cmd == "ctl_input") return HandleCtlInput(req);
    if (cmd == "win_prepare_scanout") return HandleWinPrepareScanout(req);
    if (cmd == "win_open_app") return HandleWinOpenApp(req);
    if (cmd == "win_resize") return HandleWinResize(req);
    if (cmd == "win_focus") return HandleWinFocus(req);
    if (cmd == "win_close") return HandleWinClose(req);
    if (cmd == "win_input") return HandleWinInput(req);
    if (cmd == "win_fast_input") return HandleWinFastInput(req);
    if (cmd == "win_fast_touch_move") return HandleWinFastTouchMove(req);
    if (cmd == "net_status") return HandleNetStatus();
    if (cmd == "net_set_link") return HandleNetSetLink(req);
    if (cmd == "net_pulse_link") return HandleNetPulseLink(req);
    if (cmd == "net_set_dns") return HandleNetSetDns(req);
    if (cmd == "net_set_proxy") return HandleNetSetProxy(req);
    if (cmd == "clipboard_status") return HandleClipboardStatus();
    if (cmd == "clipboard_get") return HandleClipboardGet();
    if (cmd == "clipboard_set") return HandleClipboardSet(req);
    if (cmd == "clipboard_sync") return HandleClipboardSync();
    if (cmd == "shared_status") return HandleSharedStatus();
    if (cmd == "shared_sync") return HandleSharedSync();
    if (cmd == "audio_status") return HandleAudioStatus();
    if (cmd == "audio_rebind") return HandleAudioRebind();
    if (cmd == "audio_set_mode") return HandleAudioSetMode(req);
    if (cmd == "desktop_status") return HandleDesktopStatus();
    if (cmd == "desktop_sync") return HandleDesktopSync(req);
    if (cmd == "desktop_register") return HandleDesktopRegister();
    if (cmd == "desktop_unregister") return HandleDesktopUnregister();
    if (cmd == "notifications_status") return HandleNotificationsStatus();
    if (cmd == "notifications_sync") return HandleNotificationsSync();
    if (cmd == "notifications_activate") return HandleNotificationsActivate(req);
    if (cmd == "notifications_dismiss") return HandleNotificationsDismiss(req);
    if (cmd == "gms_status") return HandleGmsStatus(req);
    if (cmd == "gms_control") return HandleGmsControl(req);
    if (cmd == "settings") return HandleOpenSettings(req);
    if (cmd == "settings_screenshot") return HandleSettingsScreenshot(req);
    if (cmd == "close_settings") return HandleCloseSettings();
    if (cmd == "settings_get") return HandleSettingsGet();
    if (cmd == "settings_set") return HandleSettingsSet(req);
    if (cmd == "addon_list") return HandleAddonList();
    if (cmd == "addon_progress") return HandleAddonProgress();
    if (cmd == "export_diagnostics") return HandleExportDiagnostics(req);
    if (cmd == "media_status") return HandleMediaStatus();
    if (cmd == "media_reset_stats") return HandleMediaResetStats();
    if (cmd == "camera_status") return HandleCameraStatus();
    if (cmd == "camera_set_mode") return HandleCameraSetMode(req);
    if (cmd == "gamepad_status") return HandleGamepadStatus();
    if (cmd == "gamepad_button") return HandleGamepadButton(req);
    if (cmd == "gamepad_axes") return HandleGamepadAxes(req);
    if (cmd == "shutdown")
    {
        auto resp = MakeOk();
        resp.SetNamedValue(L"shuttingDown", JsonValue::CreateBooleanValue(true));
        if (m_onShutdown)
        {
            std::thread([cb = m_onShutdown] {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                cb();
            }).detach();
        }
        return resp;
    }
    return MakeErr("unknown daemon cmd: " + cmd);
}

JsonObject BridgeGateway::HandleStatus()
{
    auto obj = MakeOk();
    obj.SetNamedValue(L"ready", JsonValue::CreateBooleanValue(IsReady()));
    obj.SetNamedValue(L"vmRunning", JsonValue::CreateBooleanValue(m_vm.IsRunning()));
    obj.SetNamedValue(L"crosvmPid", JsonValue::CreateNumberValue(m_vm.CrosvmPid()));
    obj.SetNamedValue(L"mediaBridgePid", JsonValue::CreateNumberValue(m_vm.MediaBridgePid()));
    obj.SetNamedValue(L"hostGuid", JsonValue::CreateStringValue(winrt::to_hstring(m_vm.HostGuid())));
    obj.SetNamedValue(L"sessionId", JsonValue::CreateStringValue(winrt::to_hstring(SessionId())));
    obj.SetNamedValue(L"protocolMinor", JsonValue::CreateNumberValue(NegotiatedMinor()));
    obj.SetNamedValue(L"windowMode", JsonValue::CreateStringValue(winrt::to_hstring(GetWindowMode())));
    {
        std::lock_guard lk(m_bridgeMutex);
        if (m_control && !m_control->GuestCharacteristics().empty())
        {
            obj.SetNamedValue(
                L"guestCharacteristics",
                JsonValue::CreateStringValue(winrt::to_hstring(m_control->GuestCharacteristics())));
            obj.SetNamedValue(
                L"guestLargeScreenOpt",
                JsonValue::CreateBooleanValue(m_control->GuestLargeScreenOpt()));
            obj.SetNamedValue(
                L"guestWindowExtensionsEnabled",
                JsonValue::CreateBooleanValue(m_control->GuestWindowExtensionsEnabled()));
        }
        if (m_control && !m_control->GuestSupportedAbis().empty())
        {
            obj.SetNamedValue(
                L"guestSupportedAbis",
                JsonValue::CreateStringValue(winrt::to_hstring(m_control->GuestSupportedAbis())));
            obj.SetNamedValue(
                L"guestNativeBridge",
                JsonValue::CreateStringValue(winrt::to_hstring(m_control->GuestNativeBridge())));
        }
        if (m_control && m_control->NegotiatedMinor() >= 11u)
        {
            obj.SetNamedValue(
                L"guestGmsInstalled",
                JsonValue::CreateBooleanValue(m_control->GuestGmsInstalled()));
            obj.SetNamedValue(
                L"guestGmsState",
                JsonValue::CreateStringValue(winrt::to_hstring(m_control->GuestGmsState())));
        }
    }
    obj.SetNamedValue(
        L"activeWindows", JsonValue::CreateNumberValue(static_cast<double>(ActiveWindowCount())));
    obj.SetNamedValue(
        L"idleReclaimed", JsonValue::CreateBooleanValue(m_memGov.IsIdleReclaimed()));
    obj.SetNamedValue(L"zeroCopyPipe", JsonValue::CreateStringValue(m_vm.ZeroCopyPipe()));
    obj.SetNamedValue(L"vmControlPipe", JsonValue::CreateStringValue(m_vm.VmControlPipe()));
    const bool isPackaged = wsa::pkg::IsRunningPackaged();
    obj.SetNamedValue(L"packaged", JsonValue::CreateBooleanValue(isPackaged));
    if (isPackaged)
    {
        obj.SetNamedValue(
            L"packageFullName",
            JsonValue::CreateStringValue(winrt::hstring(wsa::pkg::CurrentPackageFullName())));
        obj.SetNamedValue(
            L"installedLocation",
            JsonValue::CreateStringValue(
                winrt::hstring(wsa::pkg::PackagedInstalledLocation().wstring())));
        obj.SetNamedValue(
            L"localStateDir",
            JsonValue::CreateStringValue(winrt::hstring(wsa::pkg::PackagedLocalFolder().wstring())));
    }
    obj.SetNamedValue(
        L"osImgPath",
        JsonValue::CreateStringValue(winrt::hstring(m_vm.ActiveOsImgPath().wstring())));
    obj.SetNamedValue(
        L"osReadOnly", JsonValue::CreateBooleanValue(m_vm.IsOsMountedReadOnly()));
    obj.SetNamedValue(
        L"userdataImgPath",
        JsonValue::CreateStringValue(winrt::hstring(m_vm.ActiveUserdataImgPath().wstring())));
    obj.SetNamedValue(
        L"deviceSerial",
        JsonValue::CreateStringValue(winrt::hstring(Widen(m_vm.DeviceSerial()))));
    obj.SetNamedValue(
        L"userdataInitSource",
        JsonValue::CreateStringValue(winrt::hstring(Widen(m_vm.UserdataInitSource()))));
    obj.SetNamedValue(
        L"userdataInitElapsedMs",
        JsonValue::CreateNumberValue(static_cast<double>(m_vm.UserdataInitElapsedMs())));
    obj.SetNamedValue(
        L"userdataInitSparseWrittenBytes",
        JsonValue::CreateNumberValue(static_cast<double>(m_vm.UserdataInitSparseWrittenBytes())));
    obj.SetNamedValue(
        L"addonsDir",
        JsonValue::CreateStringValue(winrt::hstring(m_vm.Config().addonsDir.wstring())));
    obj.SetNamedValue(
        L"activeAddonImgPath",
        JsonValue::CreateStringValue(winrt::hstring(m_vm.ActiveAddonImgPath().wstring())));
    {
        JsonArray activeAddons;
        for (const auto& aid : m_vm.ActiveAddonIds())
        {
            activeAddons.Append(JsonValue::CreateStringValue(winrt::hstring(Widen(aid))));
        }
        obj.SetNamedValue(L"activeAddons", activeAddons);
    }
    obj.SetNamedValue(
        L"audioEnabled", JsonValue::CreateBooleanValue(m_vm.Config().enableAudio));
    obj.SetNamedValue(
        L"audioCaptureEnabled",
        JsonValue::CreateBooleanValue(
            m_vm.Config().enableAudio && m_vm.Config().enableAudioCapture));
    if (m_sharedSync)
    {
        obj.SetNamedValue(
            L"sharedHostRoot",
            JsonValue::CreateStringValue(winrt::hstring(m_sharedSync->HostRootDir().wstring())));
    }
    if (m_desktop)
    {
        obj.SetNamedValue(
            L"shortcutsDir",
            JsonValue::CreateStringValue(winrt::hstring(m_desktop->ShortcutsDir().wstring())));
    }
    const auto ram = m_vm.QueryCrosvmRam();
    obj.SetNamedValue(L"crosvmWorkingSetMb", JsonValue::CreateNumberValue(ram.workingSetMb));
    obj.SetNamedValue(L"crosvmPrivateMb", JsonValue::CreateNumberValue(ram.privateCommitMb));

    JsonArray wins;
    {
        std::lock_guard lk(m_windowsMutex);
        for (const auto& [id, rec] : m_windows)
        {
            JsonObject w;
            w.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(rec.windowId));
            w.SetNamedValue(L"scanoutId", JsonValue::CreateNumberValue(rec.scanoutId));
            w.SetNamedValue(
                L"displayId", JsonValue::CreateNumberValue(static_cast<double>(rec.displayId)));
            w.SetNamedValue(L"width", JsonValue::CreateNumberValue(rec.width));
            w.SetNamedValue(L"height", JsonValue::CreateNumberValue(rec.height));
            w.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(rec.geometryVersion));
            w.SetNamedValue(L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(rec.packageName)));
            wins.Append(w);
        }
    }
    obj.SetNamedValue(L"windows", wins);
    return obj;
}

JsonObject BridgeGateway::HandleMem()
{
    return BalloonToJson(m_memGov.QueryStats(), m_memGov.IsIdleReclaimed());
}

JsonObject BridgeGateway::HandleReclaim(const JsonObject& req)
{
    if (ActiveWindowCount() > 0 && !req.GetNamedBoolean(L"force", false))
    {
        return MakeErr("cannot reclaim idle memory while Android windows are open");
    }
    const uint32_t targetMb = static_cast<uint32_t>(req.GetNamedNumber(L"targetMb", 0));
    const auto snap = m_memGov.ReclaimIdle(targetMb);
    return BalloonToJson(snap, m_memGov.IsIdleReclaimed());
}

JsonObject BridgeGateway::HandleDeflate()
{
    const auto snap = m_memGov.DeflateForActivity();
    return BalloonToJson(snap, m_memGov.IsIdleReclaimed());
}

JsonObject BridgeGateway::ListGuestAppsRaw()
{
    if (!IsReady()) throw std::runtime_error("daemon bridge is not ready yet");
    std::lock_guard lk(m_bridgeMutex);
    return m_control->ListApps();
}

std::vector<uint8_t> BridgeGateway::GetGuestAppIcon(
    std::string_view packageName, std::string_view activity, uint32_t size)
{
    if (!IsReady()) throw std::runtime_error("daemon bridge is not ready yet");
    std::lock_guard lk(m_bridgeMutex);
    if (!m_control || m_control->NegotiatedMinor() < 10u)
    {
        throw std::runtime_error("guest protocol < 1.10 does not support GetAppIcon");
    }
    return m_control->GetAppIcon(packageName, activity, size);
}

JsonObject BridgeGateway::GetGuestNotifications(uint64_t afterSeq)
{
    if (!IsReady()) throw std::runtime_error("daemon bridge is not ready yet");
    std::lock_guard lk(m_bridgeMutex);
    if (!m_control || m_control->NegotiatedMinor() < 10u)
    {
        throw std::runtime_error("guest protocol < 1.10 does not support GetNotifications");
    }
    return m_control->GetNotifications(afterSeq);
}

JsonObject BridgeGateway::SendGuestNotificationAction(
    std::string_view action, std::string_view key, uint64_t displayId)
{
    if (!IsReady()) throw std::runtime_error("daemon bridge is not ready yet");
    std::lock_guard lk(m_bridgeMutex);
    if (!m_control || m_control->NegotiatedMinor() < 10u)
    {
        throw std::runtime_error("guest protocol < 1.10 does not support NotificationAction");
    }
    return m_control->NotificationAction(action, key, displayId);
}

JsonObject BridgeGateway::HandleListApps()
{
    if (!IsReady()) return MakeErr("daemon bridge is not ready yet");
    JsonObject resp;
    {
        std::lock_guard lk(m_bridgeMutex);
        resp = m_control->ListApps();
    }
    if (m_desktop)
    {
        try
        {
            m_desktop->EnrichAppsListJson(resp);
        }
        catch (...)
        {
        }
    }
    resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    return resp;
}

JsonObject BridgeGateway::HandleInstall(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("daemon bridge is not ready yet");
    const std::wstring apkPathW = req.GetNamedString(L"apkPath", L"").c_str();
    const std::string requestedPkg = ToUtf8(req.GetNamedString(L"packageName", L"").c_str());
    const bool launchAfter = req.GetNamedBoolean(L"launchAfter", false);
    if (apkPathW.empty())
    {
        return MakeErr("install requires apkPath");
    }
    const std::filesystem::path apkPath(apkPathW);
    if (!std::filesystem::is_regular_file(apkPath))
    {
        return MakeErr("APK file not found: " + apkPath.string());
    }
    if (requestedPkg.empty() && NegotiatedMinor() < 10u)
    {
        return MakeErr("guest protocol < 1.10 requires explicit packageName");
    }

    m_memGov.DeflateForActivity();

    // Compute SHA-256 and open APK stream BEFORE sending InstallFileBegin so an unreadable file
    // never leaves a half-started PendingInstall on the persistent guest BridgeSession.
    const uint64_t size = std::filesystem::file_size(apkPath);
    const std::string sha = Sha256(apkPath);
    std::ifstream input(apkPath, std::ios::binary);
    if (!input)
    {
        return MakeErr("cannot open APK for reading: " + apkPath.string());
    }

    uint32_t requestId = 0;
    {
        std::lock_guard lk(m_bridgeMutex);
        if (!m_control) return MakeErr("bridge disconnected");
        requestId = m_control->InstallFileBegin(size, sha, requestedPkg);
    }

    auto abortGuestInstall = [this, requestId, &requestedPkg]() noexcept {
        try
        {
            std::lock_guard lk(m_bridgeMutex);
            if (m_control)
            {
                // Calling InstallFileCommit with incomplete bytes makes WsaBridge clear
                // BridgeSession.install = null, abandon staged temp files, and return INSTALL_FAILED.
                (void)m_control->InstallFileCommit(requestId, requestedPkg);
            }
        }
        catch (...)
        {
        }
    };

    std::vector<uint8_t> chunk(256 * 1024);
    uint64_t sent = 0;
    try
    {
        while (input)
        {
            input.read(reinterpret_cast<char*>(chunk.data()), static_cast<std::streamsize>(chunk.size()));
            const auto count = static_cast<size_t>(input.gcount());
            if (count > 0)
            {
                std::lock_guard lk(m_bridgeMutex);
                if (!m_control) return MakeErr("bridge disconnected during InstallFileChunk");
                m_control->InstallFileChunk(requestId, std::span<const uint8_t>(chunk.data(), count));
                sent += count;
            }
        }
    }
    catch (const std::exception& e)
    {
        abortGuestInstall();
        return MakeErr(std::string("APK streaming failed: ") + e.what());
    }
    if (input.bad() || sent != size)
    {
        abortGuestInstall();
        return MakeErr("APK file read failed or size changed during install");
    }

    JsonObject commitResp;
    {
        std::lock_guard lk(m_bridgeMutex);
        if (!m_control) return MakeErr("bridge disconnected before InstallFileCommit");
        commitResp = m_control->InstallFileCommit(requestId, requestedPkg);
    }

    const std::wstring installedPkgW = commitResp.GetNamedString(L"packageName", L"").c_str();
    const std::string installedPkg = ToUtf8(installedPkgW);
    const double versionCode = commitResp.GetNamedNumber(L"versionCode", 0);
    const std::wstring labelW = commitResp.GetNamedString(L"label", installedPkgW).c_str();

    auto resp = MakeOk();
    resp.SetNamedValue(L"packageName", JsonValue::CreateStringValue(installedPkgW));
    resp.SetNamedValue(L"versionCode", JsonValue::CreateNumberValue(versionCode));
    resp.SetNamedValue(L"label", JsonValue::CreateStringValue(labelW));

    if (m_desktop)
    {
        try
        {
            m_desktop->SyncShortcuts(false);
            const auto dstatus = m_desktop->GetDesktopStatusJson();
            if (dstatus.HasKey(L"shortcuts"))
            {
                const auto sarr = dstatus.GetNamedArray(L"shortcuts");
                for (uint32_t i = 0; i < sarr.Size(); ++i)
                {
                    const auto s = sarr.GetObjectAt(i);
                    if (s.GetNamedString(L"packageName", L"") == installedPkgW)
                    {
                        resp.SetNamedValue(
                            L"shortcutPath", s.GetNamedValue(L"shortcutPath"));
                        resp.SetNamedValue(
                            L"iconIcoPath", s.GetNamedValue(L"iconIcoPath"));
                        resp.SetNamedValue(
                            L"iconPngPath", s.GetNamedValue(L"iconPngPath"));
                        break;
                    }
                }
            }
        }
        catch (const std::exception& e)
        {
            resp.SetNamedValue(
                L"shortcutSyncWarning", JsonValue::CreateStringValue(winrt::to_hstring(e.what())));
        }
    }

    if (launchAfter && !installedPkg.empty())
    {
        JsonObject launchReq;
        launchReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"launch"));
        launchReq.SetNamedValue(L"packageName", JsonValue::CreateStringValue(installedPkgW));
        launchReq.SetNamedValue(L"autoDensity", JsonValue::CreateBooleanValue(true));
        launchReq.SetNamedValue(L"autoFps", JsonValue::CreateBooleanValue(true));
        launchReq.SetNamedValue(
            L"waitForFrame",
            JsonValue::CreateBooleanValue(req.GetNamedBoolean(L"waitForFrame", true)));
        const auto launchResp = HandleLaunch(launchReq);
        const bool launchedOk = launchResp.GetNamedBoolean(L"ok", false);
        resp.SetNamedValue(L"launched", JsonValue::CreateBooleanValue(launchedOk));
        if (!launchedOk && launchResp.HasKey(L"error"))
        {
            resp.SetNamedValue(L"launchError", launchResp.GetNamedValue(L"error"));
        }
        if (launchResp.HasKey(L"windowId"))
        {
            resp.SetNamedValue(L"windowId", launchResp.GetNamedValue(L"windowId"));
        }
        if (launchResp.HasKey(L"displayId"))
        {
            resp.SetNamedValue(L"displayId", launchResp.GetNamedValue(L"displayId"));
        }
    }

    return resp;
}

JsonObject BridgeGateway::HandleUninstall(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("daemon bridge is not ready yet");
    if (NegotiatedMinor() < 10u) return MakeErr("guest protocol < 1.10 does not support uninstall");
    const std::string pkg = ToUtf8(req.GetNamedString(L"packageName", L"").c_str());
    if (pkg.empty())
    {
        return MakeErr("uninstall requires packageName");
    }

    m_memGov.DeflateForActivity();

    // Close any open WSA windows belonging to this package before uninstalling
    std::vector<uint32_t> openWins;
    {
        std::lock_guard lk(m_windowsMutex);
        for (const auto& [wid, rec] : m_windows)
        {
            if (rec.packageName == pkg)
            {
                openWins.push_back(wid);
            }
        }
    }
    for (uint32_t wid : openWins)
    {
        JsonObject closeReq;
        closeReq.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(wid));
        try
        {
            HandleCloseWindow(closeReq);
        }
        catch (...)
        {
        }
    }

    JsonObject uninstResp;
    {
        std::lock_guard lk(m_bridgeMutex);
        if (!m_control) return MakeErr("bridge disconnected");
        uninstResp = m_control->UninstallApp(pkg);
    }

    uint32_t removedShortcuts = 0;
    if (m_desktop)
    {
        try
        {
            const auto syncOut = m_desktop->SyncShortcuts(false);
            removedShortcuts = static_cast<uint32_t>(syncOut.GetNamedNumber(L"removed", 0));
        }
        catch (...)
        {
        }
    }

    auto resp = MakeOk();
    resp.SetNamedValue(L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(pkg)));
    resp.SetNamedValue(
        L"uninstalled",
        JsonValue::CreateBooleanValue(uninstResp.GetNamedBoolean(L"uninstalled", true)));
    resp.SetNamedValue(
        L"closedWindows", JsonValue::CreateNumberValue(static_cast<double>(openWins.size())));
    resp.SetNamedValue(L"removedShortcuts", JsonValue::CreateNumberValue(removedShortcuts));
    return resp;
}

JsonObject BridgeGateway::HandleLaunch(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("daemon bridge is not ready yet");
    const std::string pkg = ToUtf8(req.GetNamedString(L"packageName", L"").c_str());
    const std::string act = ToUtf8(req.GetNamedString(L"activity", L"").c_str());
    if (pkg.empty())
    {
        return MakeErr("launch requires packageName");
    }
    const bool hasWidth = req.HasKey(L"width");
    const bool hasHeight = req.HasKey(L"height");
    if (hasWidth != hasHeight)
    {
        return MakeErr("launch requires both width and height when specifying explicit dimensions");
    }
    std::string effectiveMode = GetWindowMode();
    if (req.HasKey(L"windowMode"))
    {
        effectiveMode = ToUtf8(req.GetNamedString(L"windowMode", L"").c_str());
        for (char& c : effectiveMode)
        {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        if (effectiveMode != "tablet" && effectiveMode != "phone")
        {
            return MakeErr("invalid windowMode '" + effectiveMode + "' (expected tablet or phone)");
        }
    }

    // Always restore full VM RAM before opening an Android window
    m_memGov.DeflateForActivity();
    m_memGov.NotifyWindowActivity();

    // Preflight package/launcher check on Protocol >= 1.10 BEFORE spawning wsa-window-host or
    // hotplugging a crosvm hardware scanout (avoids empty window flash and rapid add/remove races).
    if (NegotiatedMinor() >= 10u)
    {
        if (act.empty())
        {
            bool hasLauncher = false;
            try
            {
                const auto appsObj = ListGuestAppsRaw();
                if (appsObj.HasKey(L"apps"))
                {
                    const auto arr = appsObj.GetNamedArray(L"apps");
                    for (uint32_t i = 0; i < arr.Size(); ++i)
                    {
                        if (ToUtf8(arr.GetObjectAt(i).GetNamedString(L"packageName", L"").c_str())
                            == pkg)
                        {
                            hasLauncher = true;
                            break;
                        }
                    }
                }
            }
            catch (...)
            {
                hasLauncher = true; // fallback to guest OpenApp if ListApps transient error
            }
            if (!hasLauncher)
            {
                try
                {
                    (void)GetGuestAppIcon(pkg, "", 32);
                    return MakeErr("guest error LAUNCH_FAILED fatal=false: no launchable activity in " + pkg);
                }
                catch (...)
                {
                    return MakeErr("guest error LAUNCH_FAILED fatal=false: package not installed: " + pkg);
                }
            }
        }
        else
        {
            try
            {
                (void)GetGuestAppIcon(pkg, "", 32);
            }
            catch (const std::exception& e)
            {
                const std::string msg = e.what();
                if (msg.find("PACKAGE_NOT_FOUND") != std::string::npos)
                {
                    return MakeErr("guest error LAUNCH_FAILED fatal=false: package not installed: " + pkg);
                }
            }
        }
    }

    const uint32_t winId = m_nextWindowId.fetch_add(1, std::memory_order_acq_rel);
    JsonObject uiReq = JsonObject::Parse(req.Stringify());
    uiReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"open_window"));
    uiReq.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
    uiReq.SetNamedValue(L"windowMode", JsonValue::CreateStringValue(winrt::to_hstring(effectiveMode)));
    uiReq.SetNamedValue(L"useModePreset", JsonValue::CreateBooleanValue(!hasWidth && !hasHeight));
    if (!hasWidth && !hasHeight)
    {
        if (!req.HasKey(L"densityDpi") && !req.HasKey(L"autoDensity"))
        {
            uiReq.SetNamedValue(L"autoDensity", JsonValue::CreateBooleanValue(true));
        }
        if (!req.HasKey(L"fps") && !req.HasKey(L"autoFps"))
        {
            uiReq.SetNamedValue(L"autoFps", JsonValue::CreateBooleanValue(true));
        }
    }

    for (int attempt = 0; attempt < 2; ++attempt)
    {
        EnsureWindowHostRunning(false);
        DaemonRpcClient uiClient(UiPipePath());
        try
        {
            return uiClient.Call(uiReq, std::chrono::seconds(90));
        }
        catch (const std::exception&)
        {
            if (attempt == 1)
            {
                throw;
            }
            // Retry once if wsa-window-host auto-exited on idle right before open_window arrived.
            std::this_thread::sleep_for(std::chrono::milliseconds(150));
        }
    }
    return MakeErr("launch failed after retry");
}

JsonObject BridgeGateway::HandleOpenLauncher()
{
    if (!IsReady()) return MakeErr("daemon bridge is not ready yet");
    m_memGov.NotifyWindowActivity();
    EnsureWindowHostRunning(true);
    DaemonRpcClient uiClient(UiPipePath());
    JsonObject req;
    req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"open_launcher"));
    return uiClient.Call(req, std::chrono::seconds(15));
}

JsonObject BridgeGateway::HandleCloseWindow(const JsonObject& req)
{
    const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    if (winId == 0)
    {
        return MakeErr("close_window requires windowId");
    }
    bool uiAlive = false;
    {
        std::lock_guard lk(m_uiProcMutex);
        uiAlive = IsWindowHostAliveLocked();
    }
    if (uiAlive)
    {
        DaemonRpcClient uiClient(UiPipePath());
        JsonObject uiReq;
        uiReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"close_window"));
        uiReq.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
        auto resp = uiClient.Call(uiReq, std::chrono::seconds(20));
        m_memGov.NotifyWindowActivity();
        return resp;
    }
    // Fallback if UI already exited
    return HandleWinClose(req);
}

JsonObject BridgeGateway::HandleScreenshotWindow(const JsonObject& req)
{
    bool uiAlive = false;
    {
        std::lock_guard lk(m_uiProcMutex);
        uiAlive = IsWindowHostAliveLocked();
    }
    if (!uiAlive)
    {
        return MakeErr("wsa-window-host is not running");
    }
    DaemonRpcClient uiClient(UiPipePath());
    JsonObject uiReq = JsonObject::Parse(req.Stringify());
    uiReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"screenshot_window"));
    return uiClient.Call(uiReq, std::chrono::seconds(20));
}

JsonObject BridgeGateway::HandleResizeWindow(const JsonObject& req)
{
    bool uiAlive = false;
    {
        std::lock_guard lk(m_uiProcMutex);
        uiAlive = IsWindowHostAliveLocked();
    }
    if (!uiAlive)
    {
        return MakeErr("wsa-window-host is not running");
    }
    DaemonRpcClient uiClient(UiPipePath());
    JsonObject uiReq = JsonObject::Parse(req.Stringify());
    uiReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"resize_window"));
    return uiClient.Call(uiReq, std::chrono::seconds(35));
}

void BridgeGateway::SetWindowModeConfig(
    std::string initialMode, std::filesystem::path stateFile, bool explicitOverride)
{
    auto normalize = [](std::string s) -> std::string {
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ' || s.back() == '\t'))
        {
            s.pop_back();
        }
        for (char& c : s)
        {
            if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
        }
        return (s == "phone") ? "phone" : "tablet";
    };

    std::lock_guard lk(m_windowModeMutex);
    m_windowModeStateFile = std::move(stateFile);
    if (explicitOverride)
    {
        m_windowMode = normalize(std::move(initialMode));
        if (!m_windowModeStateFile.empty())
        {
            std::error_code ec;
            if (m_windowModeStateFile.has_parent_path())
            {
                std::filesystem::create_directories(m_windowModeStateFile.parent_path(), ec);
            }
            std::ofstream out(m_windowModeStateFile, std::ios::binary | std::ios::trunc);
            if (out)
            {
                out << m_windowMode << '\n';
            }
        }
        return;
    }

    if (!m_windowModeStateFile.empty() && std::filesystem::is_regular_file(m_windowModeStateFile))
    {
        std::ifstream in(m_windowModeStateFile, std::ios::binary);
        std::string saved;
        if (in && std::getline(in, saved))
        {
            m_windowMode = normalize(std::move(saved));
            return;
        }
    }
    m_windowMode = normalize(std::move(initialMode));
}

std::string BridgeGateway::GetWindowMode() const
{
    std::lock_guard lk(m_windowModeMutex);
    return m_windowMode;
}

JsonObject BridgeGateway::SetWindowMode(std::string_view mode, bool applyOpen, bool syncSettingsJson)
{
    std::string norm(mode);
    for (char& c : norm)
    {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    if (norm != "tablet" && norm != "phone")
    {
        return MakeErr("windowMode must be 'tablet' or 'phone'");
    }

    std::string prevMode;
    {
        std::lock_guard lk(m_windowModeMutex);
        prevMode = m_windowMode;
        m_windowMode = norm;
        if (!m_windowModeStateFile.empty())
        {
            std::error_code ec;
            if (m_windowModeStateFile.has_parent_path())
            {
                std::filesystem::create_directories(m_windowModeStateFile.parent_path(), ec);
            }
            std::ofstream out(m_windowModeStateFile, std::ios::binary | std::ios::trunc);
            if (out)
            {
                out << m_windowMode << '\n';
            }
        }
    }
    if (syncSettingsJson)
    {
        std::lock_guard slk(m_settingsMutex);
        if (!m_settingsPath.empty() && std::filesystem::is_regular_file(m_settingsPath))
        {
            try
            {
                auto saved = wsa::settings::LoadSettings(m_settingsPath);
                saved.windowMode = norm;
                wsa::settings::SaveSettings(m_settingsPath, saved);
            }
            catch (...)
            {
            }
        }
    }

    uint32_t appliedCount = 0;
    bool uiAlive = false;
    {
        std::lock_guard lk(m_uiProcMutex);
        uiAlive = IsWindowHostAliveLocked();
    }
    if (uiAlive)
    {
        try
        {
            // Always notify live wsa-window-host so an open App Launcher refreshes its Mode: button
            // immediately even when applyOpen == false, and resizes open windows when applyOpen == true.
            DaemonRpcClient uiClient(UiPipePath());
            JsonObject uiReq;
            uiReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"apply_window_mode"));
            uiReq.SetNamedValue(L"windowMode", JsonValue::CreateStringValue(winrt::to_hstring(norm)));
            uiReq.SetNamedValue(L"applyOpen", JsonValue::CreateBooleanValue(applyOpen));
            const auto uiResp = uiClient.Call(
                uiReq, applyOpen ? std::chrono::seconds(45) : std::chrono::seconds(5));
            if (applyOpen && uiResp.GetNamedBoolean(L"ok", false))
            {
                appliedCount = static_cast<uint32_t>(uiResp.GetNamedNumber(L"appliedWindows", 0));
            }
        }
        catch (...)
        {
        }
    }

    auto resp = MakeOk();
    resp.SetNamedValue(L"windowMode", JsonValue::CreateStringValue(winrt::to_hstring(norm)));
    resp.SetNamedValue(L"previousMode", JsonValue::CreateStringValue(winrt::to_hstring(prevMode)));
    resp.SetNamedValue(L"applyOpen", JsonValue::CreateBooleanValue(applyOpen));
    resp.SetNamedValue(L"appliedWindows", JsonValue::CreateNumberValue(appliedCount));
    resp.SetNamedValue(
        L"activeWindows", JsonValue::CreateNumberValue(static_cast<double>(ActiveWindowCount())));
    return resp;
}

JsonObject BridgeGateway::HandleWindowMode(const JsonObject& req)
{
    const std::string op = ToUtf8(req.GetNamedString(L"op", L"status").c_str());
    if (op == "set")
    {
        const std::string mode = ToUtf8(req.GetNamedString(L"mode", L"").c_str());
        const bool applyOpen = req.GetNamedBoolean(L"applyOpen", false);
        return SetWindowMode(mode, applyOpen);
    }

    auto resp = MakeOk();
    resp.SetNamedValue(
        L"windowMode", JsonValue::CreateStringValue(winrt::to_hstring(GetWindowMode())));
    JsonObject tabDp;
    tabDp.SetNamedValue(L"width", JsonValue::CreateNumberValue(1120));
    tabDp.SetNamedValue(L"height", JsonValue::CreateNumberValue(760));
    resp.SetNamedValue(L"tabletPresetDp", tabDp);
    JsonObject phDp;
    phDp.SetNamedValue(L"width", JsonValue::CreateNumberValue(412));
    phDp.SetNamedValue(L"height", JsonValue::CreateNumberValue(840));
    resp.SetNamedValue(L"phonePresetDp", phDp);
    resp.SetNamedValue(
        L"activeWindows", JsonValue::CreateNumberValue(static_cast<double>(ActiveWindowCount())));
    return resp;
}

JsonObject BridgeGateway::HandleCtlInput(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("bridge not ready");
    const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    uint32_t geomVer = 1;
    {
        std::lock_guard lk(m_windowsMutex);
        const auto it = m_windows.find(winId);
        if (it == m_windows.end())
        {
            return MakeErr("windowId not open: " + std::to_string(winId));
        }
        geomVer = it->second.geometryVersion;
    }

    // Ensure target window is focused in WsaBridge (also flushes host->guest clipboard on focus)
    JsonObject focReq;
    focReq.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
    focReq.SetNamedValue(L"focused", JsonValue::CreateBooleanValue(true));
    HandleWinFocus(focReq);

    const std::string op = ToUtf8(req.GetNamedString(L"op", L"").c_str());
    auto sendPayload = [&](JsonObject payload) -> JsonObject {
        payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
        payload.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(geomVer));
        JsonObject wrap;
        wrap.SetNamedValue(L"payload", payload);
        return HandleWinInput(wrap);
    };

    if (op == "tap")
    {
        const double x = req.GetNamedNumber(L"x", 0.0);
        const double y = req.GetNamedNumber(L"y", 0.0);
        JsonObject down;
        down.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
        down.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
        down.SetNamedValue(L"x", JsonValue::CreateNumberValue(x));
        down.SetNamedValue(L"y", JsonValue::CreateNumberValue(y));
        sendPayload(down);
        std::this_thread::sleep_for(std::chrono::milliseconds(45));
        JsonObject up;
        up.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
        up.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
        up.SetNamedValue(L"x", JsonValue::CreateNumberValue(x));
        up.SetNamedValue(L"y", JsonValue::CreateNumberValue(y));
        return sendPayload(up);
    }
    if (op == "drag")
    {
        const double x1 = req.GetNamedNumber(L"x1", 0.0);
        const double y1 = req.GetNamedNumber(L"y1", 0.0);
        const double x2 = req.GetNamedNumber(L"x2", 0.0);
        const double y2 = req.GetNamedNumber(L"y2", 0.0);
        const uint32_t steps = std::clamp<uint32_t>(
            static_cast<uint32_t>(req.GetNamedNumber(L"steps", 8.0)), 1u, 60u);

        JsonObject down;
        down.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
        down.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
        down.SetNamedValue(L"x", JsonValue::CreateNumberValue(x1));
        down.SetNamedValue(L"y", JsonValue::CreateNumberValue(y1));
        sendPayload(down);
        std::this_thread::sleep_for(std::chrono::milliseconds(16));

        for (uint32_t i = 1; i <= steps; ++i)
        {
            const double t = static_cast<double>(i) / static_cast<double>(steps);
            const double cx = x1 + (x2 - x1) * t;
            const double cy = y1 + (y2 - y1) * t;
            JsonObject mv;
            mv.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
            mv.SetNamedValue(L"action", JsonValue::CreateStringValue(L"move"));
            mv.SetNamedValue(L"x", JsonValue::CreateNumberValue(cx));
            mv.SetNamedValue(L"y", JsonValue::CreateNumberValue(cy));
            sendPayload(mv);
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }

        JsonObject up;
        up.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"pointer"));
        up.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
        up.SetNamedValue(L"x", JsonValue::CreateNumberValue(x2));
        up.SetNamedValue(L"y", JsonValue::CreateNumberValue(y2));
        return sendPayload(up);
    }
    if (op == "text")
    {
        JsonObject p;
        p.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"text"));
        p.SetNamedValue(L"text", JsonValue::CreateStringValue(req.GetNamedString(L"text", L"")));
        return sendPayload(p);
    }
    if (op == "key")
    {
        const uint32_t keyCode = static_cast<uint32_t>(req.GetNamedNumber(L"keyCode", 0));
        const uint32_t meta = static_cast<uint32_t>(req.GetNamedNumber(L"metaState", 0));
        JsonObject down;
        down.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
        down.SetNamedValue(L"action", JsonValue::CreateStringValue(L"down"));
        down.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
        down.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(meta));
        sendPayload(down);
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
        JsonObject up;
        up.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"key"));
        up.SetNamedValue(L"action", JsonValue::CreateStringValue(L"up"));
        up.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
        up.SetNamedValue(L"metaState", JsonValue::CreateNumberValue(meta));
        return sendPayload(up);
    }
    if (op == "scroll")
    {
        JsonObject p;
        p.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"scroll"));
        p.SetNamedValue(L"x", JsonValue::CreateNumberValue(req.GetNamedNumber(L"x", 0.0)));
        p.SetNamedValue(L"y", JsonValue::CreateNumberValue(req.GetNamedNumber(L"y", 0.0)));
        p.SetNamedValue(L"vScroll", JsonValue::CreateNumberValue(req.GetNamedNumber(L"vScroll", 0.0)));
        p.SetNamedValue(L"hScroll", JsonValue::CreateNumberValue(req.GetNamedNumber(L"hScroll", 0.0)));
        return sendPayload(p);
    }
    return MakeErr("unknown ctl_input op: " + op);
}

JsonObject BridgeGateway::HandleWinPrepareScanout(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("bridge not ready");
    const uint32_t w = static_cast<uint32_t>(req.GetNamedNumber(L"width", 720));
    const uint32_t h = static_cast<uint32_t>(req.GetNamedNumber(L"height", 1080));
    const uint32_t dpi = static_cast<uint32_t>(req.GetNamedNumber(L"densityDpi", 320));
    const uint32_t fps = static_cast<uint32_t>(req.GetNamedNumber(L"fps", 60));

    uint32_t scanoutId = 0;
    {
        std::lock_guard lk(m_bridgeMutex);
        if (m_lastScanoutRemovedAt.time_since_epoch().count() != 0)
        {
            const auto sinceRemove = std::chrono::steady_clock::now() - m_lastScanoutRemovedAt;
            if (sinceRemove < std::chrono::milliseconds(700))
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(700) - sinceRemove);
            }
        }
        try
        {
            m_displayCtrl->ResizeDisplay(0, 256, 256, 160, fps);
        }
        catch (...)
        {
        }
        scanoutId = m_displayCtrl->AddDisplay(w, h, dpi, fps);
        m_scanoutAddedAt[scanoutId] = std::chrono::steady_clock::now();
    }
    auto resp = MakeOk();
    resp.SetNamedValue(L"scanoutId", JsonValue::CreateNumberValue(scanoutId));
    return resp;
}

JsonObject BridgeGateway::HandleWinOpenApp(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("bridge not ready");
    const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    const uint32_t scanoutId = static_cast<uint32_t>(req.GetNamedNumber(L"scanoutId", 0));
    const uint32_t w = static_cast<uint32_t>(req.GetNamedNumber(L"width", 720));
    const uint32_t h = static_cast<uint32_t>(req.GetNamedNumber(L"height", 1080));
    const uint32_t dpi = static_cast<uint32_t>(req.GetNamedNumber(L"densityDpi", 320));
    const uint32_t fps = static_cast<uint32_t>(req.GetNamedNumber(L"fps", 60));
    const std::string pkg = ToUtf8(req.GetNamedString(L"packageName", L"").c_str());
    const std::string act = ToUtf8(req.GetNamedString(L"activity", L"").c_str());
    std::map<std::string, std::string> extras;
    if (req.HasKey(L"stringExtras"))
    {
        const auto exObj = req.GetNamedObject(L"stringExtras");
        for (const auto& pair : exObj)
        {
            extras[ToUtf8(pair.Key().c_str())] = ToUtf8(pair.Value().GetString().c_str());
        }
    }

    auto settleAndRemoveScanoutLocked = [this](uint32_t sid) noexcept {
        if (!m_displayCtrl || sid == 0)
        {
            return;
        }
        const auto it = m_scanoutAddedAt.find(sid);
        if (it != m_scanoutAddedAt.end())
        {
            const auto elapsed = std::chrono::steady_clock::now() - it->second;
            // Let guest virtio-gpu DRM + HWC3 finish processing hotplug-add (GET_DISPLAY_INFO +
            // GET_EDID) before sending hotplug-remove so rapid add->remove never tears EDID probing.
            if (elapsed < std::chrono::milliseconds(450))
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(450) - elapsed);
            }
            m_scanoutAddedAt.erase(it);
        }
        try
        {
            m_displayCtrl->RemoveDisplay(sid);
            m_lastScanoutRemovedAt = std::chrono::steady_clock::now();
        }
        catch (...)
        {
        }
    };

    JsonObject opened;
    {
        std::lock_guard lk(m_bridgeMutex);
        if (!m_control)
        {
            settleAndRemoveScanoutLocked(scanoutId);
            return MakeErr("bridge disconnected");
        }
        try
        {
            opened = m_control->OpenApp(winId, pkg, act, scanoutId, w, h, dpi, fps, extras);
        }
        catch (...)
        {
            settleAndRemoveScanoutLocked(scanoutId);
            throw;
        }
    }
    const uint64_t displayId = static_cast<uint64_t>(opened.GetNamedNumber(L"displayId", 0));
    const uint32_t actualW = static_cast<uint32_t>(opened.GetNamedNumber(L"width", w));
    const uint32_t actualH = static_cast<uint32_t>(opened.GetNamedNumber(L"height", h));
    const uint32_t geomVer = static_cast<uint32_t>(opened.GetNamedNumber(L"geometryVersion", 1));
    {
        std::lock_guard lk(m_windowsMutex);
        m_windows[winId] = DaemonWindowRecord{
            winId, scanoutId, displayId, actualW, actualH, geomVer, pkg, act};
    }
    m_memGov.NotifyWindowActivity();
    opened.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    return opened;
}

JsonObject BridgeGateway::HandleWinResize(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("bridge not ready");
    const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    const uint32_t scanoutId = static_cast<uint32_t>(req.GetNamedNumber(L"scanoutId", 0));
    const uint32_t w = static_cast<uint32_t>(req.GetNamedNumber(L"width", 720));
    const uint32_t h = static_cast<uint32_t>(req.GetNamedNumber(L"height", 1080));
    const uint32_t dpi = static_cast<uint32_t>(req.GetNamedNumber(L"densityDpi", 320));
    const uint32_t fps = static_cast<uint32_t>(req.GetNamedNumber(L"fps", 60));
    const uint32_t expectedVer =
        static_cast<uint32_t>(req.GetNamedNumber(L"expectedGeometryVersion", 1));

    GeometryTxResult tx{};
    {
        std::lock_guard lk(m_bridgeMutex);
        tx = m_geometryTx->Resize(winId, scanoutId, w, h, dpi, fps, expectedVer);
    }
    {
        std::lock_guard lk(m_windowsMutex);
        const auto it = m_windows.find(winId);
        if (it != m_windows.end())
        {
            it->second.width = tx.width;
            it->second.height = tx.height;
            it->second.geometryVersion = tx.geometryVersion;
        }
    }
    auto resp = MakeOk();
    resp.SetNamedValue(L"width", JsonValue::CreateNumberValue(tx.width));
    resp.SetNamedValue(L"height", JsonValue::CreateNumberValue(tx.height));
    resp.SetNamedValue(L"densityDpi", JsonValue::CreateNumberValue(tx.densityDpi));
    resp.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(tx.geometryVersion));
    resp.SetNamedValue(L"streamReset", JsonValue::CreateBooleanValue(tx.streamReset));
    return resp;
}

JsonObject BridgeGateway::HandleWinFocus(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("bridge not ready");
    const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    const bool focused = req.GetNamedBoolean(L"focused", false);
    if (focused && m_clipboardSync && NegotiatedMinor() >= 9u)
    {
        try
        {
            m_clipboardSync->PushHostToGuestIfChanged(false);
        }
        catch (...)
        {
        }
    }
    std::lock_guard lk(m_bridgeMutex);
    uint32_t nextFocused = 0;
    if (m_gamepad)
    {
        // Release held gamepad buttons & non-neutral axes on the previously focused window
        // BEFORE switching guest focus, without re-entering m_bridgeMutex.
        const auto releasePlans = m_gamepad->BeginFocusTransition(winId, focused, nextFocused);
        FlushGamepadReleasesLocked(releasePlans);
    }
    JsonObject resp;
    try
    {
        resp = m_control->SetFocus(winId, focused);
    }
    catch (...)
    {
        if (m_gamepad)
        {
            m_gamepad->CompleteFocusTransition(0);
        }
        throw;
    }
    if (m_gamepad)
    {
        m_gamepad->CompleteFocusTransition(nextFocused);
    }
    resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    return resp;
}

JsonObject BridgeGateway::HandleWinClose(const JsonObject& req)
{
    const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    uint32_t scanoutId = static_cast<uint32_t>(req.GetNamedNumber(L"scanoutId", 0));
    {
        std::lock_guard lk(m_windowsMutex);
        const auto it = m_windows.find(winId);
        if (it != m_windows.end())
        {
            if (scanoutId == 0)
            {
                scanoutId = it->second.scanoutId;
            }
            m_windows.erase(it);
        }
    }
    if (m_gamepad)
    {
        m_gamepad->ClearWindowState(winId);
    }
    bool taskRemoved = false;
    {
        std::lock_guard lk(m_bridgeMutex);
        if (m_control)
        {
            try
            {
                const auto resp = m_control->CloseWindow(winId);
                taskRemoved = resp.GetNamedBoolean(L"taskRemoved", false);
            }
            catch (...)
            {
            }
        }
        if (scanoutId >= 1 && m_displayCtrl)
        {
            m_scanoutAddedAt.erase(scanoutId);
            try
            {
                m_displayCtrl->RemoveDisplay(scanoutId);
                m_lastScanoutRemovedAt = std::chrono::steady_clock::now();
            }
            catch (...)
            {
            }
        }
    }
    m_memGov.NotifyWindowActivity();
    auto resp = MakeOk();
    resp.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
    resp.SetNamedValue(L"taskRemoved", JsonValue::CreateBooleanValue(taskRemoved));
    resp.SetNamedValue(
        L"activeWindows", JsonValue::CreateNumberValue(static_cast<double>(ActiveWindowCount())));
    return resp;
}

JsonObject BridgeGateway::HandleWinInput(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("bridge not ready");
    if (!req.HasKey(L"payload")) return MakeErr("win_input requires payload");
    const auto payload = req.GetNamedObject(L"payload");

    bool scheduleClipPull = false;
    if (m_clipboardSync && NegotiatedMinor() >= 9u
        && payload.GetNamedString(L"kind", L"") == L"key")
    {
        const auto action = payload.GetNamedString(L"action", L"");
        const uint32_t keyCode = static_cast<uint32_t>(payload.GetNamedNumber(L"keyCode", 0));
        const uint32_t meta = static_cast<uint32_t>(payload.GetNamedNumber(L"metaState", 0));
        const bool ctrlHeld = (meta & 0x1000u) != 0u;
        // Ensure freshest host clipboard before Android processes Ctrl+V (KEYCODE_V=50) or KEYCODE_PASTE=279
        if (action == L"down" && ((ctrlHeld && keyCode == 50u) || keyCode == 279u))
        {
            try
            {
                m_clipboardSync->PushHostToGuestIfChanged(false);
            }
            catch (...)
            {
            }
        }
        // Pull guest clipboard promptly after Ctrl+C (31), Ctrl+X (52), KEYCODE_COPY (278), KEYCODE_CUT (277)
        if (action == L"up"
            && ((ctrlHeld && (keyCode == 31u || keyCode == 52u))
                || keyCode == 278u || keyCode == 277u))
        {
            scheduleClipPull = true;
        }
    }

    JsonObject resp;
    {
        std::lock_guard lk(m_bridgeMutex);
        resp = m_control->Input(payload);
    }
    if (scheduleClipPull && m_clipboardSync)
    {
        m_clipboardSync->ScheduleFastGuestPull(80);
    }
    resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    return resp;
}

JsonObject BridgeGateway::HandleWinFastInput(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("bridge not ready");
    FastInputPacket pkt{};
    pkt.windowId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    pkt.geometryVersion = static_cast<uint32_t>(req.GetNamedNumber(L"geometryVersion", 0));
    pkt.kind = static_cast<uint8_t>(req.GetNamedNumber(L"kind", 0));
    pkt.x = static_cast<float>(req.GetNamedNumber(L"x", 0.0));
    pkt.y = static_cast<float>(req.GetNamedNumber(L"y", 0.0));
    pkt.vScroll = static_cast<float>(req.GetNamedNumber(L"vScroll", 0.0));
    pkt.hScroll = static_cast<float>(req.GetNamedNumber(L"hScroll", 0.0));
    pkt.metaState = static_cast<uint32_t>(req.GetNamedNumber(L"metaState", 0));
    std::lock_guard lk(m_bridgeMutex);
    m_control->SendFastInput(pkt);
    return MakeOk();
}

JsonObject BridgeGateway::HandleWinFastTouchMove(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("bridge not ready");
    if (!req.HasKey(L"pointers")) return MakeErr("win_fast_touch_move requires pointers");
    const auto arr = req.GetNamedArray(L"pointers");
    const uint32_t count = std::min<uint32_t>(arr.Size(), static_cast<uint32_t>(kMaxTouchPointers));
    if (count == 0) return MakeErr("pointers empty");
    FastTouchMovePacket pkt{};
    pkt.header.windowId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    pkt.header.geometryVersion = static_cast<uint32_t>(req.GetNamedNumber(L"geometryVersion", 0));
    pkt.header.kind = kFastInputTouchMove;
    pkt.header.source = static_cast<uint8_t>(req.GetNamedNumber(L"source", 0));
    pkt.header.pointerCount = static_cast<uint8_t>(count);
    pkt.header.metaState = static_cast<uint32_t>(req.GetNamedNumber(L"metaState", 0));
    for (uint32_t i = 0; i < count; ++i)
    {
        const auto p = arr.GetObjectAt(i);
        pkt.pointers[i].pointerId = static_cast<uint16_t>(p.GetNamedNumber(L"id", 0));
        pkt.pointers[i].toolType = static_cast<uint8_t>(p.GetNamedNumber(L"toolType", 1));
        pkt.pointers[i].x = static_cast<float>(p.GetNamedNumber(L"x", 0.0));
        pkt.pointers[i].y = static_cast<float>(p.GetNamedNumber(L"y", 0.0));
        pkt.pointers[i].pressure = static_cast<float>(p.GetNamedNumber(L"pressure", 1.0));
        pkt.pointers[i].touchMajor = static_cast<float>(p.GetNamedNumber(L"touchMajor", 0.0));
        pkt.pointers[i].touchMinor = static_cast<float>(p.GetNamedNumber(L"touchMinor", 0.0));
        pkt.pointers[i].tilt = static_cast<float>(p.GetNamedNumber(L"tilt", 0.0));
    }
    std::lock_guard lk(m_bridgeMutex);
    m_control->SendFastTouchMove(pkt);
    return MakeOk();
}

JsonObject BridgeGateway::SetGuestNetworkConfig(const JsonObject& payload)
{
    if (!IsReady())
    {
        return MakeErr("bridge not ready");
    }
    std::lock_guard lk(m_bridgeMutex);
    if (!m_control)
    {
        return MakeErr("bridge disconnected");
    }
    if (m_control->NegotiatedMinor() < 8u)
    {
        return MakeErr(
            "guest WsaBridge protocol 1." + std::to_string(m_control->NegotiatedMinor())
            + " does not support SetNetworkConfig (requires 1.8)");
    }
    auto resp = m_control->SetNetworkConfig(payload);
    resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    return resp;
}

JsonObject BridgeGateway::HandleNetStatus()
{
    if (!m_netMon) return MakeErr("network monitor not initialized");
    auto resp = m_netMon->GetStatusJson();
    resp.SetNamedValue(L"protocolMinor", JsonValue::CreateNumberValue(NegotiatedMinor()));
    return resp;
}

JsonObject BridgeGateway::HandleNetSetLink(const JsonObject& req)
{
    if (!m_netMon) return MakeErr("network monitor not initialized");
    const bool up = req.GetNamedBoolean(L"up", true);
    return m_netMon->SetLinkManual(up);
}

JsonObject BridgeGateway::HandleNetPulseLink(const JsonObject& req)
{
    if (!m_netMon) return MakeErr("network monitor not initialized");
    const uint32_t downMs = static_cast<uint32_t>(req.GetNamedNumber(L"downMs", 300));
    return m_netMon->PulseLinkManual(downMs);
}

JsonObject BridgeGateway::HandleNetSetDns(const JsonObject& req)
{
    if (!m_netMon) return MakeErr("network monitor not initialized");
    std::vector<std::string> servers;
    if (req.HasKey(L"servers"))
    {
        const auto arr = req.GetNamedArray(L"servers");
        for (uint32_t i = 0; i < arr.Size(); ++i)
        {
            const std::string s = ToUtf8(arr.GetStringAt(i).c_str());
            if (!s.empty())
            {
                servers.push_back(s);
            }
        }
    }
    return m_netMon->SetDnsOverride(servers);
}

JsonObject BridgeGateway::HandleNetSetProxy(const JsonObject& req)
{
    if (!m_netMon) return MakeErr("network monitor not initialized");
    const std::string mode = ToUtf8(req.GetNamedString(L"mode", L"auto").c_str());
    const std::string host = ToUtf8(req.GetNamedString(L"host", L"").c_str());
    const uint16_t port = static_cast<uint16_t>(req.GetNamedNumber(L"port", 0));
    const std::string exclusions = ToUtf8(req.GetNamedString(L"exclusions", L"").c_str());
    return m_netMon->SetProxyMode(mode, host, port, exclusions);
}

JsonObject BridgeGateway::GetGuestClipboard(uint64_t knownSeq)
{
    if (!IsReady()) throw std::runtime_error("bridge not ready");
    std::lock_guard lk(m_bridgeMutex);
    if (!m_control || m_control->NegotiatedMinor() < 9u)
    {
        throw std::runtime_error("guest protocol < 1.9 does not support GetClipboard");
    }
    return m_control->GetClipboard(knownSeq);
}

JsonObject BridgeGateway::SetGuestClipboard(std::wstring_view text)
{
    if (!IsReady()) throw std::runtime_error("bridge not ready");
    std::lock_guard lk(m_bridgeMutex);
    if (!m_control || m_control->NegotiatedMinor() < 9u)
    {
        throw std::runtime_error("guest protocol < 1.9 does not support SetClipboard");
    }
    return m_control->SetClipboard(text);
}

JsonObject BridgeGateway::ListGuestShared(std::string_view afterPath)
{
    if (!IsReady()) throw std::runtime_error("bridge not ready");
    std::lock_guard lk(m_bridgeMutex);
    if (!m_control || m_control->NegotiatedMinor() < 9u)
    {
        throw std::runtime_error("guest protocol < 1.9 does not support SharedList");
    }
    return m_control->SharedList(afterPath);
}

JsonObject BridgeGateway::PutGuestSharedDir(std::string_view relPath, uint64_t mtimeMs)
{
    if (!IsReady()) throw std::runtime_error("bridge not ready");
    std::lock_guard lk(m_bridgeMutex);
    if (!m_control || m_control->NegotiatedMinor() < 9u)
    {
        throw std::runtime_error("guest protocol < 1.9 does not support SharedPutDir");
    }
    return m_control->SharedPutDir(relPath, mtimeMs);
}

JsonObject BridgeGateway::PutGuestSharedFile(
    std::string_view relPath,
    const std::filesystem::path& hostPath,
    uint64_t mtimeMs)
{
    if (!IsReady()) throw std::runtime_error("bridge not ready");
    const auto size = std::filesystem::file_size(hostPath);
    if (size > kMaxSharedFileSize)
    {
        throw std::runtime_error("shared file exceeds 512 MiB cap");
    }
    // Compute SHA-256 and read disk chunks OUTSIDE m_bridgeMutex so interactive window input
    // (Input / FastInput / UpdateGeometry) never stalls during large file uploads!
    const std::string sha = Sha256(hostPath);
    std::ifstream input;
    if (size > 0)
    {
        input.open(hostPath, std::ios::binary);
        if (!input)
        {
            throw std::runtime_error("cannot open host file for PutGuestSharedFile");
        }
    }

    uint32_t requestId = 0;
    {
        std::lock_guard lk(m_bridgeMutex);
        if (!m_control || m_control->NegotiatedMinor() < 9u)
        {
            throw std::runtime_error("guest protocol < 1.9 does not support SharedPutFile");
        }
        requestId = m_control->SharedPutFileBegin(relPath, size, mtimeMs, sha);
    }

    try
    {
        if (size > 0)
        {
            constexpr size_t kStreamChunkBytes = 256 * 1024;
            std::vector<uint8_t> chunk(kStreamChunkBytes);
            uint64_t sent = 0;
            while (input)
            {
                input.read(
                    reinterpret_cast<char*>(chunk.data()),
                    static_cast<std::streamsize>(chunk.size()));
                const auto count = static_cast<size_t>(input.gcount());
                if (count > 0)
                {
                    std::lock_guard lk(m_bridgeMutex);
                    if (!m_control)
                    {
                        throw std::runtime_error("bridge disconnected during PutGuestSharedFile");
                    }
                    m_control->SharedPutFileChunk(
                        requestId, std::span<const uint8_t>(chunk.data(), count));
                    sent += count;
                }
            }
            if (sent != size)
            {
                throw std::runtime_error("host file size changed during PutGuestSharedFile");
            }
        }

        std::lock_guard lk(m_bridgeMutex);
        if (!m_control)
        {
            throw std::runtime_error("bridge disconnected before SharedPutFileCommit");
        }
        return m_control->SharedPutFileCommit(requestId);
    }
    catch (...)
    {
        std::lock_guard lk(m_bridgeMutex);
        if (m_control)
        {
            m_control->SharedPutFileAbort(requestId);
        }
        throw;
    }
}

void BridgeGateway::GetGuestSharedFile(
    std::string_view relPath,
    const std::filesystem::path& destTempPath,
    uint64_t* totalSizeOut,
    uint64_t* guestMtimeMsOut)
{
    if (!IsReady()) throw std::runtime_error("bridge not ready");
    std::ofstream out(destTempPath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        throw std::runtime_error("cannot create temp file for GetGuestSharedFile");
    }

    uint64_t offset = 0;
    uint64_t expectedTotal = 0;
    uint64_t reportedMtime = 0;
    constexpr uint32_t maxChunk = 256 * 1024;

    auto readU32 = [](const uint8_t* p) -> uint32_t {
        return static_cast<uint32_t>(p[0])
            | (static_cast<uint32_t>(p[1]) << 8)
            | (static_cast<uint32_t>(p[2]) << 16)
            | (static_cast<uint32_t>(p[3]) << 24);
    };
    auto readU64 = [](const uint8_t* p) -> uint64_t {
        uint64_t v = 0;
        for (size_t i = 0; i < 8; ++i)
        {
            v |= static_cast<uint64_t>(p[i]) << (i * 8);
        }
        return v;
    };

    for (;;)
    {
        std::vector<uint8_t> bin;
        {
            std::lock_guard lk(m_bridgeMutex);
            if (!m_control || m_control->NegotiatedMinor() < 9u)
            {
                throw std::runtime_error("guest protocol < 1.9 does not support SharedGet");
            }
            bin = m_control->SharedGetChunk(relPath, offset, maxChunk);
        }
        if (bin.size() < kSharedGetHeaderSize)
        {
            throw std::runtime_error("SharedGet response smaller than 20-byte header");
        }
        const uint32_t flags = readU32(bin.data());
        const uint64_t totalSize = readU64(bin.data() + 4);
        const uint64_t mtimeMs = readU64(bin.data() + 12);
        if (totalSize > kMaxSharedFileSize)
        {
            throw std::runtime_error("guest shared file exceeds 512 MiB cap");
        }
        expectedTotal = totalSize;
        reportedMtime = mtimeMs;

        const size_t dataLen = bin.size() - kSharedGetHeaderSize;
        if (dataLen > 0)
        {
            out.write(
                reinterpret_cast<const char*>(bin.data() + kSharedGetHeaderSize),
                static_cast<std::streamsize>(dataLen));
            if (!out)
            {
                throw std::runtime_error("failed writing temp file during GetGuestSharedFile");
            }
            offset += dataLen;
        }
        const bool eof = (flags & 1u) != 0 || offset >= totalSize || dataLen == 0;
        if (eof)
        {
            break;
        }
    }
    out.flush();
    out.close();

    if (totalSizeOut) *totalSizeOut = expectedTotal;
    if (guestMtimeMsOut) *guestMtimeMsOut = reportedMtime;
}

JsonObject BridgeGateway::DeleteGuestShared(std::string_view relPath)
{
    if (!IsReady()) throw std::runtime_error("bridge not ready");
    std::lock_guard lk(m_bridgeMutex);
    if (!m_control || m_control->NegotiatedMinor() < 9u)
    {
        throw std::runtime_error("guest protocol < 1.9 does not support SharedDelete");
    }
    return m_control->SharedDelete(relPath);
}

JsonObject BridgeGateway::HandleClipboardStatus()
{
    if (!m_clipboardSync) return MakeErr("clipboard sync not initialized");
    auto resp = m_clipboardSync->GetStatusJson();
    resp.SetNamedValue(L"protocolMinor", JsonValue::CreateNumberValue(NegotiatedMinor()));
    return resp;
}

JsonObject BridgeGateway::HandleClipboardGet()
{
    if (!m_clipboardSync) return MakeErr("clipboard sync not initialized");
    return m_clipboardSync->SyncNow();
}

JsonObject BridgeGateway::HandleClipboardSet(const JsonObject& req)
{
    if (!m_clipboardSync) return MakeErr("clipboard sync not initialized");
    if (!req.HasKey(L"text")) return MakeErr("clipboard_set requires text");
    m_memGov.DeflateForActivity();
    const std::wstring text = req.GetNamedString(L"text", L"").c_str();
    return m_clipboardSync->SetBothSides(text);
}

JsonObject BridgeGateway::HandleClipboardSync()
{
    if (!m_clipboardSync) return MakeErr("clipboard sync not initialized");
    m_memGov.DeflateForActivity();
    return m_clipboardSync->SyncNow();
}

JsonObject BridgeGateway::HandleSharedStatus()
{
    if (!m_sharedSync) return MakeErr("shared folder sync not initialized");
    auto resp = m_sharedSync->GetStatusJson();
    resp.SetNamedValue(L"protocolMinor", JsonValue::CreateNumberValue(NegotiatedMinor()));
    return resp;
}

JsonObject BridgeGateway::HandleSharedSync()
{
    if (!m_sharedSync) return MakeErr("shared folder sync not initialized");
    m_memGov.DeflateForActivity();
    return m_sharedSync->SyncNow();
}

JsonObject BridgeGateway::HandleAudioStatus()
{
    if (!m_vm.IsRunning()) return MakeErr("vm not running");
    if (!m_vm.Config().enableAudio)
    {
        auto obj = MakeOk();
        obj.SetNamedValue(L"backend", JsonValue::CreateStringValue(L"null"));
        obj.SetNamedValue(L"audioEnabled", JsonValue::CreateBooleanValue(false));
        obj.SetNamedValue(L"audioCaptureEnabled", JsonValue::CreateBooleanValue(false));
        return obj;
    }
    try
    {
        DaemonRpcClient sndClient(m_vm.SndCtrlPipe());
        JsonObject req;
        req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"status"));
        auto resp = sndClient.Call(req, std::chrono::seconds(5));
        resp.SetNamedValue(L"audioEnabled", JsonValue::CreateBooleanValue(true));
        resp.SetNamedValue(
            L"audioCaptureEnabled",
            JsonValue::CreateBooleanValue(m_vm.Config().enableAudioCapture));
        return resp;
    }
    catch (const std::exception& e)
    {
        return MakeErr(std::string("wsa-snd-ctrl error: ") + e.what());
    }
}

JsonObject BridgeGateway::HandleAudioRebind()
{
    if (!m_vm.IsRunning()) return MakeErr("vm not running");
    if (!m_vm.Config().enableAudio) return MakeErr("audio backend is disabled (--no-audio)");
    try
    {
        DaemonRpcClient sndClient(m_vm.SndCtrlPipe());
        JsonObject req;
        req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"rebind"));
        return sndClient.Call(req, std::chrono::seconds(5));
    }
    catch (const std::exception& e)
    {
        return MakeErr(std::string("wsa-snd-ctrl rebind error: ") + e.what());
    }
}

JsonObject BridgeGateway::HandleAudioSetMode(const JsonObject& req)
{
    if (!m_vm.IsRunning()) return MakeErr("vm not running");
    if (!m_vm.Config().enableAudio) return MakeErr("audio backend is disabled (--no-audio)");
    try
    {
        DaemonRpcClient sndClient(m_vm.SndCtrlPipe());
        JsonObject out;
        out.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"set_mode"));
        if (req.HasKey(L"render"))
        {
            out.SetNamedValue(L"render", req.GetNamedValue(L"render"));
        }
        if (req.HasKey(L"capture"))
        {
            out.SetNamedValue(L"capture", req.GetNamedValue(L"capture"));
        }
        return sndClient.Call(out, std::chrono::seconds(5));
    }
    catch (const std::exception& e)
    {
        return MakeErr(std::string("wsa-snd-ctrl set_mode error: ") + e.what());
    }
}

JsonObject BridgeGateway::HandleDesktopStatus()
{
    if (!m_desktop) return MakeErr("desktop integration not initialized");
    auto resp = m_desktop->GetDesktopStatusJson();
    resp.SetNamedValue(L"protocolMinor", JsonValue::CreateNumberValue(NegotiatedMinor()));
    return resp;
}

JsonObject BridgeGateway::HandleDesktopSync(const JsonObject& req)
{
    if (!m_desktop) return MakeErr("desktop integration not initialized");
    m_memGov.DeflateForActivity();
    const bool forceIcons = req.GetNamedBoolean(L"forceIcons", false);
    return m_desktop->SyncShortcuts(forceIcons);
}

JsonObject BridgeGateway::HandleDesktopRegister()
{
    if (!m_desktop) return MakeErr("desktop integration not initialized");
    return m_desktop->RegisterAssociations();
}

JsonObject BridgeGateway::HandleDesktopUnregister()
{
    if (!m_desktop) return MakeErr("desktop integration not initialized");
    return m_desktop->UnregisterAssociations();
}

JsonObject BridgeGateway::HandleNotificationsStatus()
{
    if (!m_desktop) return MakeErr("desktop integration not initialized");
    auto resp = m_desktop->GetNotificationsStatusJson();
    resp.SetNamedValue(L"protocolMinor", JsonValue::CreateNumberValue(NegotiatedMinor()));
    return resp;
}

JsonObject BridgeGateway::HandleNotificationsSync()
{
    if (!m_desktop) return MakeErr("desktop integration not initialized");
    m_memGov.DeflateForActivity();
    return m_desktop->SyncNotificationsNow();
}

JsonObject BridgeGateway::HandleNotificationsActivate(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("daemon bridge is not ready yet");
    if (NegotiatedMinor() < 10u) return MakeErr("guest protocol < 1.10 does not support notifications");

    const std::string key = ToUtf8(req.GetNamedString(L"key", L"").c_str());
    std::string pkg = ToUtf8(req.GetNamedString(L"packageName", L"").c_str());
    if (key.empty())
    {
        return MakeErr("notifications_activate requires key");
    }
    if (pkg.empty() && m_desktop)
    {
        pkg = m_desktop->LookupPackageForNotificationKey(key);
    }

    m_memGov.DeflateForActivity();
    m_memGov.NotifyWindowActivity();

    uint32_t targetWinId = 0;
    uint64_t targetDisplayId = 0;
    bool reusedWindow = false;

    if (!pkg.empty())
    {
        std::lock_guard lk(m_windowsMutex);
        for (const auto& [wid, rec] : m_windows)
        {
            if (rec.packageName == pkg)
            {
                targetWinId = wid;
                targetDisplayId = rec.displayId;
                reusedWindow = true;
                break;
            }
        }
    }

    if (reusedWindow)
    {
        // Bring existing zero-copy WSA window to the foreground on Windows
        bool uiAlive = false;
        {
            std::lock_guard lk(m_uiProcMutex);
            uiAlive = IsWindowHostAliveLocked();
        }
        if (uiAlive)
        {
            try
            {
                DaemonRpcClient uiClient(UiPipePath());
                JsonObject focusReq;
                focusReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"focus_window"));
                focusReq.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(targetWinId));
                uiClient.Call(focusReq, std::chrono::seconds(5));
            }
            catch (...)
            {
            }
        }
    }
    else if (!pkg.empty())
    {
        // Open a fresh zero-copy WSA window for this app so the notification PendingIntent lands inside it
        JsonObject launchReq;
        launchReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"launch"));
        launchReq.SetNamedValue(L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(pkg)));
        launchReq.SetNamedValue(L"autoDensity", JsonValue::CreateBooleanValue(true));
        launchReq.SetNamedValue(L"autoFps", JsonValue::CreateBooleanValue(true));
        launchReq.SetNamedValue(
            L"waitForFrame",
            JsonValue::CreateBooleanValue(req.GetNamedBoolean(L"waitForFrame", true)));
        const auto launchResp = HandleLaunch(launchReq);
        if (!launchResp.GetNamedBoolean(L"ok", false))
        {
            return launchResp;
        }
        targetWinId = static_cast<uint32_t>(launchResp.GetNamedNumber(L"windowId", 0));
        targetDisplayId = static_cast<uint64_t>(launchResp.GetNamedNumber(L"displayId", 0));
    }

    const auto actResp = SendGuestNotificationAction("activate", key, targetDisplayId);
    if (pkg.empty())
    {
        pkg = ToUtf8(actResp.GetNamedString(L"packageName", L"").c_str());
    }
    if (m_desktop)
    {
        m_desktop->RecordToastActivation(key, pkg);
    }

    auto out = MakeOk();
    out.SetNamedValue(L"key", JsonValue::CreateStringValue(winrt::to_hstring(key)));
    out.SetNamedValue(L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(pkg)));
    out.SetNamedValue(L"reusedWindow", JsonValue::CreateBooleanValue(reusedWindow));
    out.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(targetWinId));
    out.SetNamedValue(
        L"displayId", JsonValue::CreateNumberValue(static_cast<double>(targetDisplayId)));
    out.SetNamedValue(
        L"activated", JsonValue::CreateBooleanValue(actResp.GetNamedBoolean(L"activated", false)));
    out.SetNamedValue(
        L"intentSent", JsonValue::CreateBooleanValue(actResp.GetNamedBoolean(L"intentSent", false)));
    out.SetNamedValue(
        L"autoCancelled",
        JsonValue::CreateBooleanValue(actResp.GetNamedBoolean(L"autoCancelled", false)));
    return out;
}

JsonObject BridgeGateway::HandleNotificationsDismiss(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("daemon bridge is not ready yet");
    if (NegotiatedMinor() < 10u) return MakeErr("guest protocol < 1.10 does not support notifications");
    if (!m_desktop) return MakeErr("desktop integration not initialized");
    const std::string key = ToUtf8(req.GetNamedString(L"key", L"").c_str());
    const std::string pkg = ToUtf8(req.GetNamedString(L"packageName", L"").c_str());
    if (key.empty())
    {
        return MakeErr("notifications_dismiss requires key");
    }
    m_memGov.DeflateForActivity();
    return m_desktop->DismissNotification(key, pkg);
}

JsonObject BridgeGateway::HandleGmsStatus(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("daemon bridge is not ready yet");
    if (NegotiatedMinor() < 11u) return MakeErr("guest protocol < 1.11 does not support GMS governance");
    JsonObject guestReq;
    if (req.HasKey(L"includeApps"))
    {
        guestReq.SetNamedValue(
            L"includeApps", JsonValue::CreateBooleanValue(req.GetNamedBoolean(L"includeApps", false)));
    }
    if (req.HasKey(L"packageName"))
    {
        guestReq.SetNamedValue(
            L"packageName", JsonValue::CreateStringValue(req.GetNamedString(L"packageName", L"")));
    }
    JsonObject resp;
    {
        std::lock_guard lk(m_bridgeMutex);
        resp = m_control->GetGmsStatus(guestReq);
    }
    const auto ram = m_vm.QueryCrosvmRam();
    resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    resp.SetNamedValue(L"hostWorkingSetMb", JsonValue::CreateNumberValue(ram.workingSetMb));
    resp.SetNamedValue(L"hostPrivateMb", JsonValue::CreateNumberValue(ram.privateCommitMb));
    return resp;
}

JsonObject BridgeGateway::HandleGmsControl(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("daemon bridge is not ready yet");
    if (NegotiatedMinor() < 11u) return MakeErr("guest protocol < 1.11 does not support GMS governance");
    JsonObject guestReq;
    std::string action;
    if (req.HasKey(L"action"))
    {
        action = ToUtf8(req.GetNamedString(L"action", L"").c_str());
        guestReq.SetNamedValue(
            L"action", JsonValue::CreateStringValue(winrt::to_hstring(action)));
    }
    if (req.HasKey(L"packageName"))
    {
        guestReq.SetNamedValue(
            L"packageName", JsonValue::CreateStringValue(req.GetNamedString(L"packageName", L"")));
    }
    if (req.HasKey(L"policy"))
    {
        guestReq.SetNamedValue(
            L"policy", JsonValue::CreateStringValue(req.GetNamedString(L"policy", L"")));
    }
    if (req.HasKey(L"stage1FreezeDelaySec"))
    {
        guestReq.SetNamedValue(
            L"stage1FreezeDelaySec",
            JsonValue::CreateNumberValue(req.GetNamedNumber(L"stage1FreezeDelaySec", 30.0)));
    }
    if (req.HasKey(L"stage2DisableDelaySec"))
    {
        guestReq.SetNamedValue(
            L"stage2DisableDelaySec",
            JsonValue::CreateNumberValue(req.GetNamedNumber(L"stage2DisableDelaySec", 300.0)));
    }

    const auto ramBefore = m_vm.QueryCrosvmRam();
    JsonObject resp;
    {
        std::lock_guard lk(m_bridgeMutex);
        resp = m_control->SetGmsControl(guestReq);
    }

    // When transitioning to Stage 1 (frozen) or Stage 2 (disabled), also trim crosvm.exe host
    // working set via EmptyWorkingSet so swapped-out/freed pages move off physical host RAM.
    const std::string newState = ToUtf8(resp.GetNamedString(L"gmsState", L"").c_str());
    uint32_t trimmedProcs = 0;
    if (action == "freeze" || action == "disable" || newState == "frozen" || newState == "disabled")
    {
        trimmedProcs = m_vm.TrimCrosvmWorkingSets();
    }
    const auto ramAfter = m_vm.QueryCrosvmRam();
    resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    resp.SetNamedValue(L"hostWorkingSetBeforeMb", JsonValue::CreateNumberValue(ramBefore.workingSetMb));
    resp.SetNamedValue(L"hostWorkingSetAfterMb", JsonValue::CreateNumberValue(ramAfter.workingSetMb));
    resp.SetNamedValue(L"hostTrimmedProcs", JsonValue::CreateNumberValue(static_cast<double>(trimmedProcs)));
    return resp;
}

void BridgeGateway::SetSettingsPath(std::filesystem::path settingsPath)
{
    std::lock_guard lk(m_settingsMutex);
    m_settingsPath = std::move(settingsPath);
}

JsonObject BridgeGateway::HandleOpenSettings(const JsonObject& req)
{
    const std::string tab = ToUtf8(req.GetNamedString(L"tab", L"addons").c_str());
    EnsureWindowHostRunning(false, true, tab);
    DaemonRpcClient uiClient(UiPipePath());
    JsonObject uiReq;
    uiReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"open_settings"));
    uiReq.SetNamedValue(L"tab", JsonValue::CreateStringValue(winrt::to_hstring(tab)));
    const auto uiResp = uiClient.Call(uiReq, std::chrono::seconds(15));
    if (!uiResp.GetNamedBoolean(L"ok", false))
    {
        return uiResp;
    }
    auto resp = MakeOk();
    resp.SetNamedValue(L"settingsOpened", JsonValue::CreateBooleanValue(true));
    resp.SetNamedValue(L"tab", JsonValue::CreateStringValue(winrt::to_hstring(tab)));
    return resp;
}

JsonObject BridgeGateway::HandleSettingsScreenshot(const JsonObject& req)
{
    const std::string tab = ToUtf8(req.GetNamedString(L"tab", L"addons").c_str());
    const std::wstring outPath = req.GetNamedString(L"outPath", L"").c_str();
    if (outPath.empty())
    {
        return MakeErr("settings_screenshot requires outPath");
    }
    EnsureWindowHostRunning(false, true, tab);
    DaemonRpcClient uiClient(UiPipePath());
    JsonObject uiReq;
    uiReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"settings_screenshot"));
    uiReq.SetNamedValue(L"tab", JsonValue::CreateStringValue(winrt::to_hstring(tab)));
    uiReq.SetNamedValue(L"outPath", JsonValue::CreateStringValue(outPath));
    return uiClient.Call(uiReq, std::chrono::seconds(30));
}

JsonObject BridgeGateway::HandleCloseSettings()
{
    bool uiAlive = false;
    {
        std::lock_guard lk(m_uiProcMutex);
        uiAlive = IsWindowHostAliveLocked();
    }
    if (!uiAlive)
    {
        auto resp = MakeOk();
        resp.SetNamedValue(L"closed", JsonValue::CreateBooleanValue(false));
        return resp;
    }
    DaemonRpcClient uiClient(UiPipePath());
    JsonObject uiReq;
    uiReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"close_settings"));
    return uiClient.Call(uiReq, std::chrono::seconds(10));
}

JsonObject BridgeGateway::HandleSettingsGet()
{
    std::filesystem::path sp;
    {
        std::lock_guard lk(m_settingsMutex);
        sp = m_settingsPath;
    }
    auto saved = sp.empty() ? wsa::settings::WsaSettings{} : wsa::settings::LoadSettings(sp);
    // Keep windowMode & idleReclaimSeconds aligned with live runtime state if no settings file exists yet.
    if (sp.empty() || !std::filesystem::is_regular_file(sp))
    {
        saved.cpus = m_vm.Config().cpus;
        saved.memMb = m_vm.Config().memMb;
        saved.idleReclaimSeconds = m_memGov.IdleReclaimSeconds();
        saved.minGuestHeadroomMb = m_memGov.MinGuestHeadroomMb();
        saved.windowMode = GetWindowMode();
        if (m_sharedSync)
        {
            saved.sharedDir = Narrow(m_sharedSync->HostRootDir().wstring());
        }
    }
    else
    {
        saved.windowMode = GetWindowMode();
    }

    const std::string activeSharedDir =
        m_sharedSync ? Narrow(m_sharedSync->HostRootDir().wstring()) : std::string{};
    const std::string effectiveSavedShared =
        saved.sharedDir.empty() ? Narrow(SharedFolderSync::DefaultHostSharedDir().wstring()) : saved.sharedDir;
    const bool restartReq = (saved.cpus != m_vm.Config().cpus)
        || (saved.memMb != m_vm.Config().memMb)
        || (!activeSharedDir.empty() && effectiveSavedShared != activeSharedDir);

    auto resp = MakeOk();
    resp.SetNamedValue(L"cpus", JsonValue::CreateNumberValue(saved.cpus));
    resp.SetNamedValue(L"memMb", JsonValue::CreateNumberValue(saved.memMb));
    resp.SetNamedValue(L"activeCpus", JsonValue::CreateNumberValue(m_vm.Config().cpus));
    resp.SetNamedValue(L"activeMemMb", JsonValue::CreateNumberValue(m_vm.Config().memMb));
    resp.SetNamedValue(L"idleReclaimSeconds", JsonValue::CreateNumberValue(m_memGov.IdleReclaimSeconds()));
    resp.SetNamedValue(L"savedIdleReclaimSeconds", JsonValue::CreateNumberValue(saved.idleReclaimSeconds));
    resp.SetNamedValue(L"minGuestHeadroomMb", JsonValue::CreateNumberValue(saved.minGuestHeadroomMb));
    resp.SetNamedValue(L"windowMode", JsonValue::CreateStringValue(winrt::to_hstring(saved.windowMode)));
    resp.SetNamedValue(L"sharedDir", JsonValue::CreateStringValue(winrt::to_hstring(saved.sharedDir)));
    resp.SetNamedValue(L"activeSharedDir", JsonValue::CreateStringValue(winrt::to_hstring(activeSharedDir)));
    resp.SetNamedValue(L"restartRequired", JsonValue::CreateBooleanValue(restartReq));
    resp.SetNamedValue(L"settingsPath", JsonValue::CreateStringValue(winrt::hstring(sp.wstring())));
    resp.SetNamedValue(
        L"addonsDir", JsonValue::CreateStringValue(winrt::hstring(m_vm.Config().addonsDir.wstring())));
    resp.SetNamedValue(
        L"logDir", JsonValue::CreateStringValue(winrt::hstring(m_vm.Config().logDir.wstring())));

    // Query live GPU VRAM & adapter from wsa-window-host if running
    bool uiAlive = false;
    {
        std::lock_guard lk(m_uiProcMutex);
        uiAlive = IsWindowHostAliveLocked();
    }
    if (uiAlive)
    {
        try
        {
            DaemonRpcClient uiClient(UiPipePath());
            JsonObject uiReq;
            uiReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"status"));
            const auto uiResp = uiClient.Call(uiReq, std::chrono::seconds(3));
            if (uiResp.GetNamedBoolean(L"ok", false))
            {
                resp.SetNamedValue(L"uiVramMb", JsonValue::CreateNumberValue(uiResp.GetNamedNumber(L"vramMb", 0)));
                resp.SetNamedValue(L"uiAdapter", JsonValue::CreateStringValue(uiResp.GetNamedString(L"adapter", L"")));
                resp.SetNamedValue(
                    L"uiLuidMatched",
                    JsonValue::CreateBooleanValue(uiResp.GetNamedBoolean(L"luidMatched", false)));
            }
        }
        catch (...)
        {
        }
    }
    return resp;
}

JsonObject BridgeGateway::HandleSettingsSet(const JsonObject& req)
{
    wsa::settings::WsaSettings next{};
    bool hasWindowMode = false;
    {
        std::lock_guard lk(m_settingsMutex);
        if (m_settingsPath.empty())
        {
            return MakeErr("settings path is not configured");
        }

        // Phase A: load current state, overlay candidate updates into local copy, validate ALL fields atomically!
        next = std::filesystem::is_regular_file(m_settingsPath)
            ? wsa::settings::LoadSettings(m_settingsPath)
            : wsa::settings::WsaSettings{
                  m_vm.Config().cpus,
                  m_vm.Config().memMb,
                  m_memGov.IdleReclaimSeconds(),
                  m_memGov.MinGuestHeadroomMb(),
                  GetWindowMode(),
                  m_sharedSync ? Narrow(m_sharedSync->HostRootDir().wstring()) : std::string{}};

        auto readStrictU32 = [&](const wchar_t* key, uint32_t& target) -> bool {
            if (!req.HasKey(key)) return true;
            const auto val = req.GetNamedValue(key);
            if (val.ValueType() != winrt::Windows::Data::Json::JsonValueType::Number)
            {
                return false;
            }
            const double d = val.GetNumber();
            if (!std::isfinite(d) || d < 0.0 || d > 1e9 || std::floor(d) != d)
            {
                return false;
            }
            target = static_cast<uint32_t>(d);
            return true;
        };

        if (!readStrictU32(L"cpus", next.cpus)) return MakeErr("invalid cpus value");
        if (!readStrictU32(L"memMb", next.memMb)) return MakeErr("invalid memMb value");
        if (!readStrictU32(L"idleReclaimSeconds", next.idleReclaimSeconds))
            return MakeErr("invalid idleReclaimSeconds value");
        if (!readStrictU32(L"minGuestHeadroomMb", next.minGuestHeadroomMb))
            return MakeErr("invalid minGuestHeadroomMb value");

        if (req.HasKey(L"windowMode"))
        {
            hasWindowMode = true;
            next.windowMode = ToUtf8(req.GetNamedString(L"windowMode", L"").c_str());
            for (char& c : next.windowMode)
            {
                if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
            }
        }
        if (req.HasKey(L"sharedDir"))
        {
            next.sharedDir = ToUtf8(req.GetNamedString(L"sharedDir", L"").c_str());
        }

        std::string err;
        if (!wsa::settings::ValidateSettings(next, err))
        {
            return MakeErr(err);
        }

        // Phase B: all fields validated — persist atomically under m_settingsMutex!
        wsa::settings::SaveSettings(m_settingsPath, next);
        m_memGov.SetIdleReclaimSeconds(next.idleReclaimSeconds);
    }

    if (hasWindowMode)
    {
        const bool applyOpen = req.GetNamedBoolean(L"applyOpen", false);
        SetWindowMode(next.windowMode, applyOpen, false);
    }

    return HandleSettingsGet();
}

JsonObject BridgeGateway::HandleAddonList()
{
    const auto addonsDir = m_vm.Config().addonsDir;
    wsa::addon::AddonManager mgr(addonsDir);
    const auto list = mgr.ListAddons();

    auto resp = MakeOk();
    resp.SetNamedValue(
        L"addonsDir", JsonValue::CreateStringValue(winrt::hstring(addonsDir.wstring())));

    uint64_t totalDiskBytes = 0;
    std::error_code ec;
    if (std::filesystem::is_directory(addonsDir, ec))
    {
        for (const auto& de : std::filesystem::directory_iterator(addonsDir, ec))
        {
            if (de.is_regular_file(ec))
            {
                totalDiskBytes += de.file_size(ec);
            }
        }
    }
    resp.SetNamedValue(
        L"totalDiskBytes", JsonValue::CreateNumberValue(static_cast<double>(totalDiskBytes)));

    JsonArray arr;
    for (const auto& r : list)
    {
        JsonObject o;
        o.SetNamedValue(L"id", JsonValue::CreateStringValue(winrt::hstring(Widen(r.id))));
        o.SetNamedValue(L"installed", JsonValue::CreateBooleanValue(r.installed));
        o.SetNamedValue(L"enabled", JsonValue::CreateBooleanValue(r.enabled));
        o.SetNamedValue(L"version", JsonValue::CreateStringValue(winrt::hstring(Widen(r.version))));
        o.SetNamedValue(L"sourceSdk", JsonValue::CreateStringValue(winrt::hstring(Widen(r.sourceSdk))));
        o.SetNamedValue(L"sourceUrl", JsonValue::CreateStringValue(winrt::hstring(Widen(r.sourceUrl))));
        o.SetNamedValue(L"imagePath", JsonValue::CreateStringValue(winrt::hstring(Widen(r.imagePath))));
        o.SetNamedValue(L"imageSha256", JsonValue::CreateStringValue(winrt::hstring(Widen(r.imageSha256))));
        o.SetNamedValue(
            L"imageSizeBytes", JsonValue::CreateNumberValue(static_cast<double>(r.imageSizeBytes)));
        o.SetNamedValue(L"fileCount", JsonValue::CreateNumberValue(static_cast<double>(r.fileCount)));
        o.SetNamedValue(
            L"installedUtc", JsonValue::CreateStringValue(winrt::hstring(Widen(r.installedUtc))));
        arr.Append(o);
    }
    resp.SetNamedValue(L"addons", arr);

    JsonArray activeArr;
    for (const auto& aid : m_vm.ActiveAddonIds())
    {
        activeArr.Append(JsonValue::CreateStringValue(winrt::hstring(Widen(aid))));
    }
    resp.SetNamedValue(L"activeAddons", activeArr);
    resp.SetNamedValue(
        L"progressJson", JsonValue::CreateStringValue(winrt::to_hstring(mgr.ReadProgressJson())));
    return resp;
}

JsonObject BridgeGateway::HandleAddonProgress()
{
    wsa::addon::AddonManager mgr(m_vm.Config().addonsDir);
    auto resp = MakeOk();
    const std::string raw = mgr.ReadProgressJson();
    try
    {
        const auto obj = JsonObject::Parse(winrt::to_hstring(raw));
        resp.SetNamedValue(L"progress", obj);
    }
    catch (...)
    {
        resp.SetNamedValue(L"progress", JsonObject());
    }
    return resp;
}

JsonObject BridgeGateway::HandleExportDiagnostics(const JsonObject& req)
{
    std::filesystem::path outPath;
    const std::wstring reqPath = req.GetNamedString(L"outputPath", L"").c_str();
    if (!reqPath.empty())
    {
        outPath = std::filesystem::path(reqPath);
    }
    else
    {
        SYSTEMTIME st{};
        ::GetLocalTime(&st);
        wchar_t fname[96]{};
        swprintf_s(
            fname,
            L"wsa-diagnostics-%04u%02u%02u-%02u%02u%02u.zip",
            st.wYear,
            st.wMonth,
            st.wDay,
            st.wHour,
            st.wMinute,
            st.wSecond);
        outPath = m_vm.Config().logDir / fname;
    }

    wsa::settings::DiagnosticsExportOptions opts;
    opts.outputZipPath = outPath;
    opts.logDir = m_vm.Config().logDir;
    auto addSnap = [&](const std::string& name, const JsonObject& j) {
        opts.inlineJsonEntries.emplace_back(name, ToUtf8(j.Stringify().c_str()) + "\n");
    };
    addSnap("status.json", HandleStatus());
    addSnap("settings.json", HandleSettingsGet());
    addSnap("addons.json", HandleAddonList());
    addSnap("mem.json", HandleMem());
    addSnap("net.json", HandleNetStatus());
    addSnap("audio.json", HandleAudioStatus());
    addSnap("media.json", HandleMediaStatus());
    addSnap("gamepad.json", HandleGamepadStatus());
    if (IsReady() && NegotiatedMinor() >= 11u)
    {
        try
        {
            addSnap("gms.json", HandleGmsStatus(JsonObject()));
        }
        catch (...)
        {
        }
    }

    const auto exported = wsa::settings::ExportDiagnosticsZip(opts);
    auto resp = MakeOk();
    resp.SetNamedValue(
        L"zipPath", JsonValue::CreateStringValue(winrt::hstring(exported.zipPath.wstring())));
    resp.SetNamedValue(
        L"zipBytes", JsonValue::CreateNumberValue(static_cast<double>(exported.zipBytes)));
    resp.SetNamedValue(
        L"entryCount", JsonValue::CreateNumberValue(static_cast<double>(exported.entryCount)));
    JsonArray names;
    for (const auto& n : exported.entryNames)
    {
        names.Append(JsonValue::CreateStringValue(winrt::to_hstring(n)));
    }
    resp.SetNamedValue(L"entries", names);
    return resp;
}

void BridgeGateway::FlushGamepadReleasesLocked(const std::vector<GamepadReleasePlan>& plans)
{
    if (!m_control || m_control->NegotiatedMinor() < 12u || plans.empty())
    {
        return;
    }
    for (const auto& plan : plans)
    {
        if (plan.windowId == 0) continue;
        uint32_t geomVer = 0;
        {
            std::lock_guard lk(m_windowsMutex);
            const auto it = m_windows.find(plan.windowId);
            if (it == m_windows.end()) continue;
            geomVer = it->second.geometryVersion;
        }
        for (const auto& [cid, kc] : plan.buttonsToRelease)
        {
            JsonObject payload;
            payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(plan.windowId));
            payload.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(geomVer));
            payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"gamepad"));
            payload.SetNamedValue(L"action", JsonValue::CreateStringValue(L"button_up"));
            payload.SetNamedValue(L"controllerId", JsonValue::CreateNumberValue(cid));
            payload.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(kc));
            payload.SetNamedValue(L"repeatCount", JsonValue::CreateNumberValue(0));
            try
            {
                m_control->Input(payload);
                if (m_gamepad) m_gamepad->NoteExternalButtonDispatch();
            }
            catch (...)
            {
            }
        }
        for (uint8_t cid : plan.axesToReset)
        {
            JsonObject payload;
            payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(plan.windowId));
            payload.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(geomVer));
            payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"gamepad"));
            payload.SetNamedValue(L"action", JsonValue::CreateStringValue(L"motion"));
            payload.SetNamedValue(L"controllerId", JsonValue::CreateNumberValue(cid));
            payload.SetNamedValue(L"axisX", JsonValue::CreateNumberValue(0.0));
            payload.SetNamedValue(L"axisY", JsonValue::CreateNumberValue(0.0));
            payload.SetNamedValue(L"axisZ", JsonValue::CreateNumberValue(0.0));
            payload.SetNamedValue(L"axisRz", JsonValue::CreateNumberValue(0.0));
            payload.SetNamedValue(L"axisLTrigger", JsonValue::CreateNumberValue(0.0));
            payload.SetNamedValue(L"axisRTrigger", JsonValue::CreateNumberValue(0.0));
            payload.SetNamedValue(L"axisHatX", JsonValue::CreateNumberValue(0.0));
            payload.SetNamedValue(L"axisHatY", JsonValue::CreateNumberValue(0.0));
            try
            {
                m_control->Input(payload);
                if (m_gamepad) m_gamepad->NoteExternalMotionDispatch();
            }
            catch (...)
            {
            }
        }
    }
}

void BridgeGateway::DispatchGamepadButton(
    uint32_t windowId, uint8_t controllerId, int32_t keyCode, bool down)
{
    if (!IsReady() || windowId == 0 || keyCode <= 0) return;
    uint32_t geomVer = 0;
    {
        std::lock_guard lk(m_windowsMutex);
        const auto it = m_windows.find(windowId);
        if (it == m_windows.end()) return;
        geomVer = it->second.geometryVersion;
    }
    JsonObject payload;
    payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
    payload.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(geomVer));
    payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"gamepad"));
    payload.SetNamedValue(L"action", JsonValue::CreateStringValue(down ? L"button_down" : L"button_up"));
    payload.SetNamedValue(L"controllerId", JsonValue::CreateNumberValue(controllerId));
    payload.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
    payload.SetNamedValue(L"repeatCount", JsonValue::CreateNumberValue(0));
    try
    {
        std::lock_guard lk(m_bridgeMutex);
        if (m_control && m_control->NegotiatedMinor() >= 12u)
        {
            m_control->Input(payload);
        }
    }
    catch (...)
    {
    }
}

void BridgeGateway::DispatchGamepadAxes(
    uint32_t windowId, const GamepadAxesState& axes, bool fast)
{
    if (!IsReady() || windowId == 0) return;
    uint32_t geomVer = 0;
    {
        std::lock_guard lk(m_windowsMutex);
        const auto it = m_windows.find(windowId);
        if (it == m_windows.end()) return;
        geomVer = it->second.geometryVersion;
    }
    try
    {
        std::lock_guard lk(m_bridgeMutex);
        if (!m_control || m_control->NegotiatedMinor() < 12u) return;
        if (fast)
        {
            FastGamepadPacket pkt{};
            pkt.windowId = windowId;
            pkt.geometryVersion = geomVer;
            pkt.kind = kFastInputGamepad;
            pkt.controllerId = axes.controllerId;
            pkt.axisX = axes.axisX;
            pkt.axisY = axes.axisY;
            pkt.axisZ = axes.axisZ;
            pkt.axisRz = axes.axisRz;
            pkt.axisLTrigger = axes.axisLTrigger;
            pkt.axisRTrigger = axes.axisRTrigger;
            pkt.axisHatX = axes.axisHatX;
            pkt.axisHatY = axes.axisHatY;
            m_control->SendFastGamepad(pkt);
        }
        else
        {
            JsonObject payload;
            payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(windowId));
            payload.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(geomVer));
            payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"gamepad"));
            payload.SetNamedValue(L"action", JsonValue::CreateStringValue(L"motion"));
            payload.SetNamedValue(L"controllerId", JsonValue::CreateNumberValue(axes.controllerId));
            payload.SetNamedValue(L"axisX", JsonValue::CreateNumberValue(axes.axisX));
            payload.SetNamedValue(L"axisY", JsonValue::CreateNumberValue(axes.axisY));
            payload.SetNamedValue(L"axisZ", JsonValue::CreateNumberValue(axes.axisZ));
            payload.SetNamedValue(L"axisRz", JsonValue::CreateNumberValue(axes.axisRz));
            payload.SetNamedValue(L"axisLTrigger", JsonValue::CreateNumberValue(axes.axisLTrigger));
            payload.SetNamedValue(L"axisRTrigger", JsonValue::CreateNumberValue(axes.axisRTrigger));
            payload.SetNamedValue(L"axisHatX", JsonValue::CreateNumberValue(axes.axisHatX));
            payload.SetNamedValue(L"axisHatY", JsonValue::CreateNumberValue(axes.axisHatY));
            m_control->Input(payload);
        }
    }
    catch (...)
    {
    }
}

JsonObject BridgeGateway::HandleMediaStatus()
{
    std::string raw;
    if (!m_vm.QueryMediaBridgeControl("{\"cmd\":\"status\"}", raw, 3000))
    {
        return MakeErr("wsa-media-bridge control pipe unavailable");
    }
    JsonObject parsed;
    if (!JsonObject::TryParse(winrt::to_hstring(raw), parsed))
    {
        return MakeErr("invalid JSON from wsa-media-bridge");
    }
    parsed.SetNamedValue(L"mediaBridgePid", JsonValue::CreateNumberValue(m_vm.MediaBridgePid()));
    return parsed;
}

JsonObject BridgeGateway::HandleMediaResetStats()
{
    std::string raw;
    if (!m_vm.QueryMediaBridgeControl("{\"cmd\":\"reset_stats\"}", raw, 3000))
    {
        return MakeErr("wsa-media-bridge control pipe unavailable");
    }
    JsonObject parsed;
    if (!JsonObject::TryParse(winrt::to_hstring(raw), parsed))
    {
        return MakeErr("invalid JSON from wsa-media-bridge");
    }
    return parsed;
}

JsonObject BridgeGateway::HandleCameraStatus()
{
    auto media = HandleMediaStatus();
    if (!media.GetNamedBoolean(L"ok", false)) return media;
    if (media.HasKey(L"camera"))
    {
        auto cam = media.GetNamedObject(L"camera");
        cam.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
        cam.SetNamedValue(L"mediaBridgePid", JsonValue::CreateNumberValue(m_vm.MediaBridgePid()));
        return cam;
    }
    return media;
}

JsonObject BridgeGateway::HandleCameraSetMode(const JsonObject& req)
{
    const std::string mode = ToUtf8(req.GetNamedString(L"mode", L"").c_str());
    if (mode != "auto" && mode != "physical" && mode != "synthetic" && mode != "disabled")
    {
        return MakeErr("camera mode must be auto|physical|synthetic|disabled");
    }
    std::string raw;
    if (!m_vm.QueryMediaBridgeControl(
            "{\"cmd\":\"camera_set_mode\",\"mode\":\"" + mode + "\"}", raw, 3000))
    {
        return MakeErr("wsa-media-bridge control pipe unavailable");
    }
    JsonObject parsed;
    if (!JsonObject::TryParse(winrt::to_hstring(raw), parsed))
    {
        return MakeErr("invalid JSON from wsa-media-bridge");
    }
    if (parsed.GetNamedBoolean(L"ok", false) && parsed.HasKey(L"camera"))
    {
        auto cam = parsed.GetNamedObject(L"camera");
        cam.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
        return cam;
    }
    return parsed;
}

JsonObject BridgeGateway::HandleGamepadStatus()
{
    if (!m_gamepad)
    {
        return MakeErr("gamepad monitor not initialized");
    }
    auto resp = m_gamepad->StatusJson();
    resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    resp.SetNamedValue(L"protocolMinor", JsonValue::CreateNumberValue(NegotiatedMinor()));
    return resp;
}

JsonObject BridgeGateway::HandleGamepadButton(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("bridge not ready");
    if (NegotiatedMinor() < 12u)
    {
        return MakeErr("guest WsaBridge protocol < 1.12 does not support gamepad input");
    }
    const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    const uint32_t controllerId = static_cast<uint32_t>(req.GetNamedNumber(L"controllerId", 0));
    const std::string action = ToUtf8(req.GetNamedString(L"action", L"tap").c_str());
    int32_t keyCode = static_cast<int32_t>(req.GetNamedNumber(L"keyCode", 0));
    if (keyCode == 0 && req.HasKey(L"button"))
    {
        keyCode = GamepadMonitor::ParseButtonNameToKeyCode(
            ToUtf8(req.GetNamedString(L"button", L"").c_str()));
    }
    if (winId == 0 || keyCode <= 0 || controllerId > 3u)
    {
        return MakeErr("gamepad_button requires valid windowId, button/keyCode, controllerId 0..3");
    }
    uint32_t geomVer = 0;
    {
        std::lock_guard lk(m_windowsMutex);
        const auto it = m_windows.find(winId);
        if (it == m_windows.end()) return MakeErr("unknown windowId");
        geomVer = it->second.geometryVersion;
    }

    auto sendOne = [&](const wchar_t* act) -> JsonObject {
        JsonObject payload;
        payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
        payload.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(geomVer));
        payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"gamepad"));
        payload.SetNamedValue(L"action", JsonValue::CreateStringValue(act));
        payload.SetNamedValue(L"controllerId", JsonValue::CreateNumberValue(controllerId));
        payload.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
        payload.SetNamedValue(L"repeatCount", JsonValue::CreateNumberValue(0));
        std::lock_guard lk(m_bridgeMutex);
        return m_control->Input(payload);
    };

    try
    {
        JsonObject out;
        if (action == "down" || action == "button_down")
        {
            out = sendOne(L"button_down");
            if (m_gamepad)
            {
                m_gamepad->RecordExternalButton(
                    winId, static_cast<uint8_t>(controllerId), keyCode, true);
            }
        }
        else if (action == "up" || action == "button_up")
        {
            out = sendOne(L"button_up");
            if (m_gamepad)
            {
                m_gamepad->RecordExternalButton(
                    winId, static_cast<uint8_t>(controllerId), keyCode, false);
            }
        }
        else if (action == "tap")
        {
            sendOne(L"button_down");
            if (m_gamepad)
            {
                m_gamepad->RecordExternalButton(
                    winId, static_cast<uint8_t>(controllerId), keyCode, true);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(30));
            out = sendOne(L"button_up");
            if (m_gamepad)
            {
                m_gamepad->RecordExternalButton(
                    winId, static_cast<uint8_t>(controllerId), keyCode, false);
            }
        }
        else
        {
            return MakeErr("gamepad_button action must be down|up|tap");
        }
        out.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
        out.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
        out.SetNamedValue(L"keyCode", JsonValue::CreateNumberValue(keyCode));
        return out;
    }
    catch (const std::exception& e)
    {
        return MakeErr(e.what());
    }
}

JsonObject BridgeGateway::HandleGamepadAxes(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("bridge not ready");
    if (NegotiatedMinor() < 12u)
    {
        return MakeErr("guest WsaBridge protocol < 1.12 does not support gamepad input");
    }
    const uint32_t winId = static_cast<uint32_t>(req.GetNamedNumber(L"windowId", 0));
    const uint32_t controllerId = static_cast<uint32_t>(req.GetNamedNumber(L"controllerId", 0));
    const bool fast = req.GetNamedBoolean(L"fast", false);
    if (winId == 0 || controllerId > 3u)
    {
        return MakeErr("gamepad_axes requires valid windowId and controllerId 0..3");
    }
    uint32_t geomVer = 0;
    {
        std::lock_guard lk(m_windowsMutex);
        const auto it = m_windows.find(winId);
        if (it == m_windows.end()) return MakeErr("unknown windowId");
        geomVer = it->second.geometryVersion;
    }

    GamepadAxesState axes{};
    axes.controllerId = static_cast<uint8_t>(controllerId);
    axes.axisX = static_cast<float>(req.GetNamedNumber(L"axisX", 0.0));
    axes.axisY = static_cast<float>(req.GetNamedNumber(L"axisY", 0.0));
    axes.axisZ = static_cast<float>(req.GetNamedNumber(L"axisZ", 0.0));
    axes.axisRz = static_cast<float>(req.GetNamedNumber(L"axisRz", 0.0));
    axes.axisLTrigger = static_cast<float>(req.GetNamedNumber(L"axisLTrigger", 0.0));
    axes.axisRTrigger = static_cast<float>(req.GetNamedNumber(L"axisRTrigger", 0.0));
    axes.axisHatX = static_cast<float>(req.GetNamedNumber(L"axisHatX", 0.0));
    axes.axisHatY = static_cast<float>(req.GetNamedNumber(L"axisHatY", 0.0));

    try
    {
        std::lock_guard lk(m_bridgeMutex);
        if (fast)
        {
            FastGamepadPacket pkt{};
            pkt.windowId = winId;
            pkt.geometryVersion = geomVer;
            pkt.kind = kFastInputGamepad;
            pkt.controllerId = axes.controllerId;
            pkt.axisX = axes.axisX;
            pkt.axisY = axes.axisY;
            pkt.axisZ = axes.axisZ;
            pkt.axisRz = axes.axisRz;
            pkt.axisLTrigger = axes.axisLTrigger;
            pkt.axisRTrigger = axes.axisRTrigger;
            pkt.axisHatX = axes.axisHatX;
            pkt.axisHatY = axes.axisHatY;
            m_control->SendFastGamepad(pkt);
            if (m_gamepad)
            {
                const uint32_t curFocus = m_gamepad->FocusedWindow();
                if (curFocus == 0 || curFocus == winId)
                {
                    m_gamepad->RecordExternalAxes(winId, axes);
                }
                else
                {
                    m_gamepad->NoteExternalMotionDispatch();
                }
            }
            auto resp = MakeOk();
            resp.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
            resp.SetNamedValue(L"fast", JsonValue::CreateBooleanValue(true));
            return resp;
        }
        JsonObject payload;
        payload.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
        payload.SetNamedValue(L"geometryVersion", JsonValue::CreateNumberValue(geomVer));
        payload.SetNamedValue(L"kind", JsonValue::CreateStringValue(L"gamepad"));
        payload.SetNamedValue(L"action", JsonValue::CreateStringValue(L"motion"));
        payload.SetNamedValue(L"controllerId", JsonValue::CreateNumberValue(axes.controllerId));
        payload.SetNamedValue(L"axisX", JsonValue::CreateNumberValue(axes.axisX));
        payload.SetNamedValue(L"axisY", JsonValue::CreateNumberValue(axes.axisY));
        payload.SetNamedValue(L"axisZ", JsonValue::CreateNumberValue(axes.axisZ));
        payload.SetNamedValue(L"axisRz", JsonValue::CreateNumberValue(axes.axisRz));
        payload.SetNamedValue(L"axisLTrigger", JsonValue::CreateNumberValue(axes.axisLTrigger));
        payload.SetNamedValue(L"axisRTrigger", JsonValue::CreateNumberValue(axes.axisRTrigger));
        payload.SetNamedValue(L"axisHatX", JsonValue::CreateNumberValue(axes.axisHatX));
        payload.SetNamedValue(L"axisHatY", JsonValue::CreateNumberValue(axes.axisHatY));
        auto resp = m_control->Input(payload);
        if (m_gamepad) m_gamepad->RecordExternalAxes(winId, axes);
        resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
        resp.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));
        return resp;
    }
    catch (const std::exception& e)
    {
        return MakeErr(e.what());
    }
}
