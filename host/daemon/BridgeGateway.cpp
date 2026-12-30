#include "BridgeGateway.h"
#include "NetworkMonitor.h"
#include "../core/DaemonRpc.h"
#include "../core/TextUtil.h"

#include <winrt/Windows.Foundation.Collections.h>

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

void BridgeGateway::EnsureWindowHostRunning(bool openLauncher)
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
    if (cmd == "launch") return HandleLaunch(req);
    if (cmd == "launcher") return HandleOpenLauncher();
    if (cmd == "close_window") return HandleCloseWindow(req);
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
    obj.SetNamedValue(L"hostGuid", JsonValue::CreateStringValue(winrt::to_hstring(m_vm.HostGuid())));
    obj.SetNamedValue(L"sessionId", JsonValue::CreateStringValue(winrt::to_hstring(SessionId())));
    obj.SetNamedValue(L"protocolMinor", JsonValue::CreateNumberValue(NegotiatedMinor()));
    obj.SetNamedValue(
        L"activeWindows", JsonValue::CreateNumberValue(static_cast<double>(ActiveWindowCount())));
    obj.SetNamedValue(
        L"idleReclaimed", JsonValue::CreateBooleanValue(m_memGov.IsIdleReclaimed()));
    obj.SetNamedValue(L"zeroCopyPipe", JsonValue::CreateStringValue(m_vm.ZeroCopyPipe()));
    obj.SetNamedValue(L"vmControlPipe", JsonValue::CreateStringValue(m_vm.VmControlPipe()));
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

JsonObject BridgeGateway::HandleListApps()
{
    if (!IsReady()) return MakeErr("daemon bridge is not ready yet");
    std::lock_guard lk(m_bridgeMutex);
    auto resp = m_control->ListApps();
    resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    return resp;
}

JsonObject BridgeGateway::HandleInstall(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("daemon bridge is not ready yet");
    const std::wstring apkPath = req.GetNamedString(L"apkPath", L"").c_str();
    const std::string pkg = ToUtf8(req.GetNamedString(L"packageName", L"").c_str());
    if (apkPath.empty() || pkg.empty())
    {
        return MakeErr("install requires apkPath and packageName");
    }
    m_memGov.DeflateForActivity();
    {
        std::lock_guard lk(m_bridgeMutex);
        m_control->Install(std::filesystem::path(apkPath), pkg);
    }
    auto resp = MakeOk();
    resp.SetNamedValue(L"packageName", JsonValue::CreateStringValue(winrt::to_hstring(pkg)));
    return resp;
}

JsonObject BridgeGateway::HandleLaunch(const JsonObject& req)
{
    if (!IsReady()) return MakeErr("daemon bridge is not ready yet");
    const std::string pkg = ToUtf8(req.GetNamedString(L"packageName", L"").c_str());
    if (pkg.empty())
    {
        return MakeErr("launch requires packageName");
    }

    // Always restore full VM RAM before opening an Android window
    m_memGov.DeflateForActivity();
    m_memGov.NotifyWindowActivity();

    const uint32_t winId = m_nextWindowId.fetch_add(1, std::memory_order_acq_rel);
    JsonObject uiReq = JsonObject::Parse(req.Stringify());
    uiReq.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"open_window"));
    uiReq.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(winId));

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
        try
        {
            m_displayCtrl->ResizeDisplay(0, 256, 256, 160, fps);
        }
        catch (...)
        {
        }
        scanoutId = m_displayCtrl->AddDisplay(w, h, dpi, fps);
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

    JsonObject opened;
    {
        std::lock_guard lk(m_bridgeMutex);
        opened = m_control->OpenApp(winId, pkg, act, scanoutId, w, h, dpi, fps, extras);
    }
    const uint64_t displayId = static_cast<uint64_t>(opened.GetNamedNumber(L"displayId", 0));
    {
        std::lock_guard lk(m_windowsMutex);
        m_windows[winId] = DaemonWindowRecord{winId, scanoutId, displayId, pkg, act};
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
    std::lock_guard lk(m_bridgeMutex);
    auto resp = m_control->SetFocus(winId, focused);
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
            try
            {
                m_displayCtrl->RemoveDisplay(scanoutId);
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
    std::lock_guard lk(m_bridgeMutex);
    auto resp = m_control->Input(payload);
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
