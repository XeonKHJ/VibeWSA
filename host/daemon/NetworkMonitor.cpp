#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include <winhttp.h>

#include "NetworkMonitor.h"
#include "../core/BridgeProtocol.h"
#include "../core/TextUtil.h"

#include <winrt/Windows.Foundation.Collections.h>

#include <algorithm>
#include <iostream>
#include <sstream>

using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

namespace
{
struct WsaSocketInit
{
    WsaSocketInit()
    {
        WSADATA wsa{};
        ::WSAStartup(MAKEWORD(2, 2), &wsa);
    }
    ~WsaSocketInit() { ::WSACleanup(); }
};

void EnsureWinsock()
{
    static WsaSocketInit init;
    (void)init;
}

bool ParseHostPortToken(const std::string& raw, std::string& outHost, uint16_t& outPort)
{
    std::string s = raw;
    auto trim = [](std::string& v) {
        while (!v.empty() && (v.front() == ' ' || v.front() == '\t')) v.erase(v.begin());
        while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
    };
    trim(s);
    if (s.empty())
    {
        return false;
    }
    // Handle Windows per-protocol syntax: "http=127.0.0.1:1080;https=127.0.0.1:1080"
    if (s.find('=') != std::string::npos)
    {
        std::string chosen;
        std::istringstream ss(s);
        std::string part;
        while (std::getline(ss, part, ';'))
        {
            trim(part);
            if (part.rfind("http=", 0) == 0)
            {
                chosen = part.substr(5);
                break;
            }
            if (chosen.empty() && part.rfind("https=", 0) == 0)
            {
                chosen = part.substr(6);
            }
        }
        s = chosen;
        trim(s);
    }
    // Strip optional scheme prefix ("http://")
    const auto schemePos = s.find("://");
    if (schemePos != std::string::npos)
    {
        s = s.substr(schemePos + 3);
    }
    // Strip trailing path
    const auto slashPos = s.find('/');
    if (slashPos != std::string::npos)
    {
        s = s.substr(0, slashPos);
    }
    const auto colon = s.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= s.size())
    {
        return false;
    }
    const std::string host = s.substr(0, colon);
    uint32_t port = 0;
    try
    {
        port = std::stoul(s.substr(colon + 1));
    }
    catch (...)
    {
        return false;
    }
    if (host.empty() || port == 0 || port > 65535)
    {
        return false;
    }
    outHost = host;
    outPort = static_cast<uint16_t>(port);
    return true;
}

std::string NormalizeExclusionList(const std::string& winOverride)
{
    std::string out;
    std::istringstream ss(winOverride);
    std::string item;
    while (std::getline(ss, item, ';'))
    {
        while (!item.empty() && (item.front() == ' ' || item.front() == '\t')) item.erase(item.begin());
        while (!item.empty() && (item.back() == ' ' || item.back() == '\t')) item.pop_back();
        if (item.empty() || item == "<local>")
        {
            continue;
        }
        if (!out.empty())
        {
            out.push_back(',');
        }
        out += item;
    }
    return out;
}

void QueryWindowsProxy(
    bool& outEnabled, std::string& outHost, uint16_t& outPort, std::string& outExclusions)
{
    outEnabled = false;
    outHost.clear();
    outPort = 0;
    outExclusions.clear();

    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG cfg{};
    if (::WinHttpGetIEProxyConfigForCurrentUser(&cfg))
    {
        if (cfg.lpszProxy && cfg.lpszProxy[0] != L'\0')
        {
            const std::string raw = ToUtf8(cfg.lpszProxy);
            if (ParseHostPortToken(raw, outHost, outPort))
            {
                outEnabled = true;
            }
        }
        if (cfg.lpszProxyBypass && cfg.lpszProxyBypass[0] != L'\0')
        {
            outExclusions = NormalizeExclusionList(ToUtf8(cfg.lpszProxyBypass));
        }
        if (cfg.lpszAutoConfigUrl) ::GlobalFree(cfg.lpszAutoConfigUrl);
        if (cfg.lpszProxy) ::GlobalFree(cfg.lpszProxy);
        if (cfg.lpszProxyBypass) ::GlobalFree(cfg.lpszProxyBypass);
    }
}

bool PipeWriteAllOverlapped(HANDLE pipe, const char* data, size_t len, HANDLE evt)
{
    size_t sent = 0;
    while (sent < len)
    {
        ::ResetEvent(evt);
        OVERLAPPED ov{};
        ov.hEvent = evt;
        DWORD wrote = 0;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - sent, 32 * 1024));
        if (!::WriteFile(pipe, data + sent, chunk, &wrote, &ov))
        {
            const DWORD err = ::GetLastError();
            if (err != ERROR_IO_PENDING)
            {
                return false;
            }
            if (::WaitForSingleObject(evt, 30000) != WAIT_OBJECT_0
                || !::GetOverlappedResult(pipe, &ov, &wrote, FALSE))
            {
                ::CancelIoEx(pipe, &ov);
                return false;
            }
        }
        if (wrote == 0)
        {
            return false;
        }
        sent += wrote;
    }
    return true;
}

int PipeReadSomeOverlapped(HANDLE pipe, char* buf, DWORD cap, HANDLE evt)
{
    ::ResetEvent(evt);
    OVERLAPPED ov{};
    ov.hEvent = evt;
    DWORD got = 0;
    if (!::ReadFile(pipe, buf, cap, &got, &ov))
    {
        const DWORD err = ::GetLastError();
        if (err != ERROR_IO_PENDING)
        {
            return -1;
        }
        if (::WaitForSingleObject(evt, INFINITE) != WAIT_OBJECT_0
            || !::GetOverlappedResult(pipe, &ov, &got, FALSE))
        {
            return -1;
        }
    }
    return static_cast<int>(got);
}

SOCKET ConnectTcpTarget(const std::string& host, uint16_t port)
{
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* res = nullptr;
    const std::string portStr = std::to_string(port);
    if (::getaddrinfo(host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res)
    {
        return INVALID_SOCKET;
    }
    SOCKET sock = INVALID_SOCKET;
    for (addrinfo* cur = res; cur != nullptr; cur = cur->ai_next)
    {
        SOCKET s = ::socket(cur->ai_family, cur->ai_socktype, cur->ai_protocol);
        if (s == INVALID_SOCKET)
        {
            continue;
        }
        const DWORD timeoutMs = 8000;
        ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
        ::setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char*>(&timeoutMs), sizeof(timeoutMs));
        const int nodelay = 1;
        ::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&nodelay), sizeof(nodelay));
        if (::connect(s, cur->ai_addr, static_cast<int>(cur->ai_addrlen)) == 0)
        {
            const DWORD zero = 0;
            ::setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char*>(&zero), sizeof(zero));
            sock = s;
            break;
        }
        ::closesocket(s);
    }
    ::freeaddrinfo(res);
    return sock;
}
}  // namespace

/**
 * Single-target allowlisted Named Pipe server on \\.\pipe\<host-guid>\vsock-22357.
 * Accepts crosvm's guest->host AF_VSOCK(CID=2, port=22357) client pipes and forwards ONLY to
 * the currently configured Windows HTTP proxy (host:port) — never to arbitrary guest-specified hosts.
 */
class NetworkMonitor::ScopedProxyForwarder
{
public:
    explicit ScopedProxyForwarder(std::wstring pipePath) : m_pipePath(std::move(pipePath))
    {
        EnsureWinsock();
    }

    ~ScopedProxyForwarder() { Stop(); }

    void Configure(bool enabled, const std::string& host, uint16_t port)
    {
        {
            std::lock_guard lk(m_targetMutex);
            m_enabled = enabled && !host.empty() && port > 0;
            m_targetHost = host;
            m_targetPort = port;
        }
        if (enabled && !host.empty() && port > 0)
        {
            EnsureStarted();
        }
        else
        {
            Stop();
        }
    }

    uint64_t ConnectionsServed() const noexcept
    {
        return m_connectionsServed.load(std::memory_order_relaxed);
    }

    void Stop()
    {
        if (!m_running.exchange(false, std::memory_order_acq_rel))
        {
            return;
        }
        // Wake blocking ConnectNamedPipe cleanly
        HANDLE wake = ::CreateFileW(
            m_pipePath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (wake != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(wake);
        }
        if (m_acceptThread.joinable())
        {
            m_acceptThread.join();
        }
    }

private:
    std::wstring m_pipePath;
    std::mutex m_targetMutex;
    bool m_enabled = false;
    std::string m_targetHost;
    uint16_t m_targetPort = 0;
    std::atomic<bool> m_running{false};
    std::atomic<uint64_t> m_connectionsServed{0};
    std::thread m_acceptThread;

    void EnsureStarted()
    {
        if (m_running.exchange(true, std::memory_order_acq_rel))
        {
            return;
        }
        m_acceptThread = std::thread([this] { AcceptLoop(); });
    }

    void AcceptLoop()
    {
        while (m_running.load(std::memory_order_acquire))
        {
            HANDLE pipe = ::CreateNamedPipeW(
                m_pipePath.c_str(),
                PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
                PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                PIPE_UNLIMITED_INSTANCES,
                64 * 1024,
                64 * 1024,
                0,
                nullptr);
            if (pipe == INVALID_HANDLE_VALUE)
            {
                std::cerr << "proxy_forwarder CreateNamedPipeW failed err=" << ::GetLastError() << '\n';
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                continue;
            }
            HANDLE connEvt = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
            OVERLAPPED ov{};
            ov.hEvent = connEvt;
            BOOL ok = ::ConnectNamedPipe(pipe, &ov);
            if (!ok)
            {
                const DWORD err = ::GetLastError();
                if (err == ERROR_IO_PENDING)
                {
                    while (m_running.load(std::memory_order_acquire))
                    {
                        const DWORD wr = ::WaitForSingleObject(connEvt, 250);
                        if (wr == WAIT_OBJECT_0)
                        {
                            DWORD dummy = 0;
                            ok = ::GetOverlappedResult(pipe, &ov, &dummy, FALSE);
                            break;
                        }
                    }
                    if (!ok && !m_running.load(std::memory_order_acquire))
                    {
                        ::CancelIoEx(pipe, &ov);
                    }
                }
                else if (err == ERROR_PIPE_CONNECTED)
                {
                    ok = TRUE;
                }
            }
            if (connEvt) ::CloseHandle(connEvt);
            if (!ok || !m_running.load(std::memory_order_acquire))
            {
                ::DisconnectNamedPipe(pipe);
                ::CloseHandle(pipe);
                continue;
            }

            std::string host;
            uint16_t port = 0;
            bool enabled = false;
            {
                std::lock_guard lk(m_targetMutex);
                enabled = m_enabled;
                host = m_targetHost;
                port = m_targetPort;
            }
            if (!enabled || host.empty() || port == 0)
            {
                ::DisconnectNamedPipe(pipe);
                ::CloseHandle(pipe);
                continue;
            }

            m_connectionsServed.fetch_add(1, std::memory_order_relaxed);
            std::thread([pipe, host = std::move(host), port] {
                PumpConnection(pipe, host, port);
            }).detach();
        }
    }

    static void PumpConnection(HANDLE pipe, const std::string& host, uint16_t port)
    {
        SOCKET sock = ConnectTcpTarget(host, port);
        if (sock == INVALID_SOCKET)
        {
            ::DisconnectNamedPipe(pipe);
            ::CloseHandle(pipe);
            return;
        }

        HANDLE readEvt = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE writeEvt = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);

        // Pipe (guest) -> TCP socket (host allowlisted proxy)
        std::thread up([pipe, sock, readEvt] {
            std::vector<char> buf(16 * 1024);
            for (;;)
            {
                const int got = PipeReadSomeOverlapped(
                    pipe, buf.data(), static_cast<DWORD>(buf.size()), readEvt);
                if (got <= 0)
                {
                    break;
                }
                int sent = 0;
                while (sent < got)
                {
                    const int n = ::send(sock, buf.data() + sent, got - sent, 0);
                    if (n <= 0)
                    {
                        ::shutdown(sock, SD_BOTH);
                        return;
                    }
                    sent += n;
                }
            }
            ::shutdown(sock, SD_SEND);
        });

        // TCP socket (host allowlisted proxy) -> Pipe (guest)
        std::vector<char> downBuf(16 * 1024);
        for (;;)
        {
            const int got = ::recv(sock, downBuf.data(), static_cast<int>(downBuf.size()), 0);
            if (got <= 0)
            {
                break;
            }
            if (!PipeWriteAllOverlapped(pipe, downBuf.data(), static_cast<size_t>(got), writeEvt))
            {
                break;
            }
        }
        ::CancelIoEx(pipe, nullptr);
        ::shutdown(sock, SD_BOTH);
        ::closesocket(sock);
        if (up.joinable())
        {
            up.join();
        }
        if (readEvt) ::CloseHandle(readEvt);
        if (writeEvt) ::CloseHandle(writeEvt);
        ::DisconnectNamedPipe(pipe);
        ::CloseHandle(pipe);
    }
};

HostNetworkSnapshot NetworkMonitor::QueryHostNetwork()
{
    HostNetworkSnapshot snap;

    DWORD bestIf = 0;
    if (::GetBestInterface(0x08080808u, &bestIf) != NO_ERROR)
    {
        if (::GetBestInterface(0x01010101u, &bestIf) != NO_ERROR)
        {
            bestIf = 0;
        }
    }
    snap.bestIfIndex = bestIf;

    ULONG bufLen = 32 * 1024;
    std::vector<uint8_t> buf(bufLen);
    const ULONG flags =
        GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_FRIENDLY_NAME;
    ULONG rc = ERROR_BUFFER_OVERFLOW;
    for (int i = 0; i < 3; ++i)
    {
        rc = ::GetAdaptersAddresses(
            AF_INET, flags, nullptr, reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()), &bufLen);
        if (rc == ERROR_BUFFER_OVERFLOW)
        {
            buf.resize(bufLen);
            continue;
        }
        break;
    }

    struct AdapterDns
    {
        bool isBest;
        uint32_t metric;
        std::vector<std::string> servers;
    };
    std::vector<AdapterDns> candidates;

    if (rc == NO_ERROR)
    {
        for (auto* a = reinterpret_cast<PIP_ADAPTER_ADDRESSES>(buf.data()); a != nullptr; a = a->Next)
        {
            if (a->OperStatus != IfOperStatusUp || a->IfType == IF_TYPE_SOFTWARE_LOOPBACK)
            {
                continue;
            }
            if (bestIf != 0 && a->IfIndex == bestIf)
            {
                snap.online = true;
            }
            std::vector<std::string> servers;
            for (auto* dns = a->FirstDnsServerAddress; dns != nullptr; dns = dns->Next)
            {
                if (!dns->Address.lpSockaddr || dns->Address.lpSockaddr->sa_family != AF_INET)
                {
                    continue;
                }
                const auto* sin = reinterpret_cast<const sockaddr_in*>(dns->Address.lpSockaddr);
                char ipBuf[INET_ADDRSTRLEN]{};
                if (::inet_ntop(AF_INET, &sin->sin_addr, ipBuf, sizeof(ipBuf)))
                {
                    const std::string ip(ipBuf);
                    if (ip != "0.0.0.0" && ip.rfind("127.", 0) != 0)
                    {
                        servers.push_back(ip);
                    }
                }
            }
            if (!servers.empty())
            {
                candidates.push_back(
                    AdapterDns{bestIf != 0 && a->IfIndex == bestIf, a->Ipv4Metric, std::move(servers)});
            }
        }
    }

    std::sort(candidates.begin(), candidates.end(), [](const AdapterDns& l, const AdapterDns& r) {
        if (l.isBest != r.isBest) return l.isBest > r.isBest;
        return l.metric < r.metric;
    });
    for (const auto& c : candidates)
    {
        for (const auto& s : c.servers)
        {
            if (std::find(snap.activeDnsServers.begin(), snap.activeDnsServers.end(), s)
                == snap.activeDnsServers.end())
            {
                snap.activeDnsServers.push_back(s);
            }
        }
    }

    QueryWindowsProxy(snap.proxyEnabled, snap.proxyHost, snap.proxyPort, snap.proxyExclusions);
    return snap;
}

NetworkMonitor::NetworkMonitor(VmSupervisor& vm, SetGuestNetConfigFn setGuestNetConfigFn)
    : m_vm(vm),
      m_setGuestNetConfig(std::move(setGuestNetConfigFn)),
      m_netCtrl(std::make_unique<NetControlClient>(vm.NetCtrlPipe())),
      m_slirpCtrl(std::make_unique<SlirpControlClient>(vm.SlirpCtrlPipe())),
      m_proxyForwarder(std::make_unique<ScopedProxyForwarder>(vm.ProxyVsockPipe()))
{
}

NetworkMonitor::~NetworkMonitor()
{
    Stop();
}

void NetworkMonitor::Start()
{
    m_stop.store(false, std::memory_order_release);
    m_wakeEvent = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    m_netCtrl->WaitReady(std::chrono::seconds(10));
    m_slirpCtrl->WaitReady(std::chrono::seconds(10));

    // Initial baseline sync (DNS + link + Windows system proxy)
    ReconcileHostChange(true);

    m_monitorThread = std::thread([this] { MonitorLoop(); });
    m_regWatchThread = std::thread([this] { RegWatchLoop(); });
}

void NetworkMonitor::Stop()
{
    m_stop.store(true, std::memory_order_release);
    if (m_wakeEvent)
    {
        ::SetEvent(m_wakeEvent);
    }
    if (m_monitorThread.joinable())
    {
        m_monitorThread.join();
    }
    if (m_regWatchThread.joinable())
    {
        m_regWatchThread.join();
    }
    if (m_proxyForwarder)
    {
        m_proxyForwarder->Stop();
    }
    if (m_wakeEvent)
    {
        ::CloseHandle(m_wakeEvent);
        m_wakeEvent = nullptr;
    }
}

void NetworkMonitor::SignalChange()
{
    if (m_wakeEvent && !m_stop.load(std::memory_order_acquire))
    {
        ::SetEvent(m_wakeEvent);
    }
}

void WINAPI NetworkMonitor::OnRouteChange(PVOID ctx, void*, int)
{
    if (auto* self = static_cast<NetworkMonitor*>(ctx))
    {
        self->SignalChange();
    }
}

void WINAPI NetworkMonitor::OnInterfaceChange(PVOID ctx, void*, int)
{
    if (auto* self = static_cast<NetworkMonitor*>(ctx))
    {
        self->SignalChange();
    }
}

void NetworkMonitor::MonitorLoop()
{
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    HANDLE routeHandle = nullptr;
    HANDLE ifaceHandle = nullptr;
    ::NotifyRouteChange2(
        AF_INET,
        reinterpret_cast<PIPFORWARD_CHANGE_CALLBACK>(&NetworkMonitor::OnRouteChange),
        this,
        FALSE,
        &routeHandle);
    ::NotifyIpInterfaceChange(
        AF_INET,
        reinterpret_cast<PIPINTERFACE_CHANGE_CALLBACK>(&NetworkMonitor::OnInterfaceChange),
        this,
        FALSE,
        &ifaceHandle);

    while (!m_stop.load(std::memory_order_acquire))
    {
        const DWORD waitRes = ::WaitForSingleObject(m_wakeEvent, 5000);
        if (m_stop.load(std::memory_order_acquire))
        {
            break;
        }
        if (waitRes == WAIT_OBJECT_0)
        {
            // Debounce bursty Windows route/interface/registry notifications
            std::this_thread::sleep_for(std::chrono::milliseconds(350));
            if (m_stop.load(std::memory_order_acquire))
            {
                break;
            }
        }
        ReconcileHostChange(false);
    }

    if (routeHandle) ::CancelMibChangeNotify2(routeHandle);
    if (ifaceHandle) ::CancelMibChangeNotify2(ifaceHandle);
    winrt::uninit_apartment();
}

void NetworkMonitor::RegWatchLoop()
{
    HKEY key = nullptr;
    if (::RegOpenKeyExW(
            HKEY_CURRENT_USER,
            L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings",
            0,
            KEY_NOTIFY,
            &key)
        != ERROR_SUCCESS)
    {
        return;
    }
    HANDLE evt = ::CreateEventW(nullptr, FALSE, FALSE, nullptr);
    while (!m_stop.load(std::memory_order_acquire))
    {
        if (::RegNotifyChangeKeyValue(key, FALSE, REG_NOTIFY_CHANGE_LAST_SET, evt, TRUE)
            != ERROR_SUCCESS)
        {
            break;
        }
        while (!m_stop.load(std::memory_order_acquire))
        {
            const DWORD r = ::WaitForSingleObject(evt, 500);
            if (r == WAIT_OBJECT_0)
            {
                SignalChange();
                break;
            }
        }
    }
    if (evt) ::CloseHandle(evt);
    ::RegCloseKey(key);
}

void NetworkMonitor::ReconcileHostChange(bool forceProxySync)
{
    if (!m_vm.IsRunning())
    {
        return;
    }
    const auto cur = QueryHostNetwork();
    std::lock_guard lk(m_stateMutex);

    if (!m_haveBaseline)
    {
        m_lastHost = cur;
        m_haveBaseline = true;
        if (!m_dnsManualOverride)
        {
            try { m_slirpCtrl->RefreshDns(); } catch (...) {}
        }
        if (!m_linkManualOverride && !cur.online)
        {
            try { m_netCtrl->SetLink(false); } catch (...) {}
        }
        if (forceProxySync && m_proxyMode == "auto")
        {
            try
            {
                ApplyProxyLocked(cur.proxyEnabled, cur.proxyHost, cur.proxyPort, cur.proxyExclusions);
            }
            catch (const std::exception& e)
            {
                std::cerr << "daemon_net initial proxy sync failed: " << e.what() << '\n';
            }
        }
        return;
    }

    const bool onlineChanged = (cur.online != m_lastHost.online);
    const bool routeOrDnsChanged =
        (cur.bestIfIndex != m_lastHost.bestIfIndex)
        || (cur.activeDnsServers != m_lastHost.activeDnsServers);
    const bool proxyChanged =
        (cur.proxyEnabled != m_lastHost.proxyEnabled)
        || (cur.proxyHost != m_lastHost.proxyHost)
        || (cur.proxyPort != m_lastHost.proxyPort)
        || (cur.proxyExclusions != m_lastHost.proxyExclusions);

    if (onlineChanged || routeOrDnsChanged)
    {
        ++m_routeChangeEvents;
        std::cout << "daemon_net_change online=" << (cur.online ? "true" : "false")
                  << " if_index=" << m_lastHost.bestIfIndex << "->" << cur.bestIfIndex
                  << " dns_count=" << cur.activeDnsServers.size() << '\n';
        if (!m_dnsManualOverride)
        {
            try { m_slirpCtrl->RefreshDns(); } catch (...) {}
        }
        if (!m_linkManualOverride)
        {
            try
            {
                if (!cur.online)
                {
                    m_netCtrl->SetLink(false);
                }
                else if (!m_lastHost.online)
                {
                    m_netCtrl->SetLink(true);
                }
                else
                {
                    // Wi-Fi <-> Ethernet / VPN route switch: pulse carrier so Android flushes stale sockets
                    m_netCtrl->PulseLink(300);
                }
            }
            catch (const std::exception& e)
            {
                std::cerr << "daemon_net link update failed: " << e.what() << '\n';
            }
        }
    }

    if ((proxyChanged || forceProxySync) && m_proxyMode == "auto")
    {
        try
        {
            ApplyProxyLocked(cur.proxyEnabled, cur.proxyHost, cur.proxyPort, cur.proxyExclusions);
        }
        catch (const std::exception& e)
        {
            std::cerr << "daemon_net proxy sync failed: " << e.what() << '\n';
        }
    }
    m_lastHost = cur;
}

JsonObject NetworkMonitor::ApplyProxyLocked(
    bool enabled, const std::string& host, uint16_t port, const std::string& exclusions)
{
    m_proxyForwarder->Configure(enabled, host, port);

    JsonObject proxyObj;
    proxyObj.SetNamedValue(L"enabled", JsonValue::CreateBooleanValue(enabled));
    proxyObj.SetNamedValue(L"useVsockTunnel", JsonValue::CreateBooleanValue(enabled));
    if (enabled)
    {
        proxyObj.SetNamedValue(L"host", JsonValue::CreateStringValue(winrt::to_hstring(host)));
        proxyObj.SetNamedValue(L"port", JsonValue::CreateNumberValue(port));
    }
    if (!exclusions.empty())
    {
        proxyObj.SetNamedValue(
            L"exclusionList", JsonValue::CreateStringValue(winrt::to_hstring(exclusions)));
    }
    JsonObject req;
    req.SetNamedValue(L"httpProxy", proxyObj);

    JsonObject guestResp;
    if (m_setGuestNetConfig)
    {
        guestResp = m_setGuestNetConfig(req);
    }
    m_appliedProxyEnabled = enabled;
    m_appliedProxyTarget = enabled ? (host + ":" + std::to_string(port)) : "";
    m_appliedTunnelPort =
        (guestResp && guestResp.HasKey(L"tunnelPort"))
            ? static_cast<uint32_t>(guestResp.GetNamedNumber(L"tunnelPort", 0))
            : 0;

    std::cout << "daemon_net_proxy enabled=" << (enabled ? "true" : "false")
              << " target=" << (m_appliedProxyTarget.empty() ? "none" : m_appliedProxyTarget)
              << " guest_tunnel_port=" << m_appliedTunnelPort << '\n';
    return guestResp;
}

JsonObject NetworkMonitor::GetStatusJson()
{
    std::lock_guard lk(m_stateMutex);
    const auto host = QueryHostNetwork();

    JsonObject obj;
    obj.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
    obj.SetNamedValue(L"hostOnline", JsonValue::CreateBooleanValue(host.online));
    obj.SetNamedValue(L"hostBestIfIndex", JsonValue::CreateNumberValue(host.bestIfIndex));
    JsonArray hostDns;
    for (const auto& d : host.activeDnsServers)
    {
        hostDns.Append(JsonValue::CreateStringValue(winrt::to_hstring(d)));
    }
    obj.SetNamedValue(L"hostDnsServers", hostDns);
    obj.SetNamedValue(L"hostSystemProxyEnabled", JsonValue::CreateBooleanValue(host.proxyEnabled));
    obj.SetNamedValue(
        L"hostSystemProxy",
        JsonValue::CreateStringValue(
            winrt::to_hstring(host.proxyEnabled ? (host.proxyHost + ":" + std::to_string(host.proxyPort)) : "")));
    obj.SetNamedValue(L"proxyMode", JsonValue::CreateStringValue(winrt::to_hstring(m_proxyMode)));
    obj.SetNamedValue(L"appliedProxyEnabled", JsonValue::CreateBooleanValue(m_appliedProxyEnabled));
    obj.SetNamedValue(
        L"appliedProxyTarget", JsonValue::CreateStringValue(winrt::to_hstring(m_appliedProxyTarget)));
    obj.SetNamedValue(L"appliedTunnelPort", JsonValue::CreateNumberValue(m_appliedTunnelPort));
    obj.SetNamedValue(
        L"proxyTunnelConnections",
        JsonValue::CreateNumberValue(static_cast<double>(m_proxyForwarder->ConnectionsServed())));
    obj.SetNamedValue(
        L"routeChangeEvents", JsonValue::CreateNumberValue(static_cast<double>(m_routeChangeEvents)));

    try
    {
        obj.SetNamedValue(L"virtioNet", m_netCtrl->Status());
    }
    catch (const std::exception& e)
    {
        JsonObject err;
        err.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
        err.SetNamedValue(L"error", JsonValue::CreateStringValue(winrt::to_hstring(e.what())));
        obj.SetNamedValue(L"virtioNet", err);
    }
    try
    {
        obj.SetNamedValue(L"slirpDns", m_slirpCtrl->Status());
    }
    catch (const std::exception& e)
    {
        JsonObject err;
        err.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
        err.SetNamedValue(L"error", JsonValue::CreateStringValue(winrt::to_hstring(e.what())));
        obj.SetNamedValue(L"slirpDns", err);
    }
    return obj;
}

JsonObject NetworkMonitor::SetLinkManual(bool up)
{
    std::lock_guard lk(m_stateMutex);
    m_linkManualOverride = !up;
    return m_netCtrl->SetLink(up);
}

JsonObject NetworkMonitor::PulseLinkManual(uint32_t downMs)
{
    std::lock_guard lk(m_stateMutex);
    m_linkManualOverride = false;
    return m_netCtrl->PulseLink(downMs);
}

JsonObject NetworkMonitor::SetDnsOverride(const std::vector<std::string>& servers)
{
    std::lock_guard lk(m_stateMutex);
    m_dnsManualOverride = !servers.empty();
    return m_slirpCtrl->SetDns(servers);
}

JsonObject NetworkMonitor::SetProxyMode(
    const std::string& mode,
    const std::string& host,
    uint16_t port,
    const std::string& exclusions)
{
    std::lock_guard lk(m_stateMutex);
    if (mode == "off")
    {
        m_proxyMode = "off";
        auto resp = ApplyProxyLocked(false, "", 0, "");
        resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
        resp.SetNamedValue(L"proxyMode", JsonValue::CreateStringValue(L"off"));
        return resp;
    }
    if (mode == "auto")
    {
        m_proxyMode = "auto";
        const auto cur = QueryHostNetwork();
        auto resp = ApplyProxyLocked(cur.proxyEnabled, cur.proxyHost, cur.proxyPort, cur.proxyExclusions);
        resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
        resp.SetNamedValue(L"proxyMode", JsonValue::CreateStringValue(L"auto"));
        return resp;
    }
    if (mode == "manual")
    {
        if (host.empty() || port == 0)
        {
            throw std::invalid_argument("manual proxy requires valid host:port");
        }
        m_proxyMode = "manual";
        m_manualProxyHost = host;
        m_manualProxyPort = port;
        m_manualProxyExclusions = exclusions;
        auto resp = ApplyProxyLocked(true, host, port, exclusions);
        resp.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(true));
        resp.SetNamedValue(L"proxyMode", JsonValue::CreateStringValue(L"manual"));
        resp.SetNamedValue(
            L"target", JsonValue::CreateStringValue(winrt::to_hstring(host + ":" + std::to_string(port))));
        return resp;
    }
    throw std::invalid_argument("proxy mode must be auto, off, or manual");
}
