#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <winrt/Windows.Data.Json.h>

#include "../core/NetControl.h"
#include "VmSupervisor.h"

struct HostNetworkSnapshot
{
    bool online = false;
    uint32_t bestIfIndex = 0;
    std::vector<std::string> activeDnsServers;
    bool proxyEnabled = false;
    std::string proxyHost;
    uint16_t proxyPort = 0;
    std::string proxyExclusions;
};

/**
 * Monitors Windows host network interfaces, active IPv4 default route, DNS servers, and per-user
 * HTTP proxy settings under Medium Integrity, coordinating:
 *  1) Active-route DNS self-healing in crosvm's slirp worker (WSA_SLIRP_CTRL_PIPE)
 *  2) Instant VirtIO-Net carrier link down/up/pulse notifications (WSA_NET_CTRL_PIPE)
 *  3) Scoped allowlisted guest->host proxy tunnel over \\.\pipe\<host-guid>\vsock-22357
 *     synchronized to WsaBridge via Protocol v1.8 SetNetworkConfig (zero host loopback exposure).
 */
class NetworkMonitor
{
public:
    using SetGuestNetConfigFn =
        std::function<winrt::Windows::Data::Json::JsonObject(const winrt::Windows::Data::Json::JsonObject&)>;

    NetworkMonitor(VmSupervisor& vm, SetGuestNetConfigFn setGuestNetConfigFn);
    ~NetworkMonitor();

    void Start();
    void Stop();

    static HostNetworkSnapshot QueryHostNetwork();

    winrt::Windows::Data::Json::JsonObject GetStatusJson();
    winrt::Windows::Data::Json::JsonObject SetLinkManual(bool up);
    winrt::Windows::Data::Json::JsonObject PulseLinkManual(uint32_t downMs = 300);
    winrt::Windows::Data::Json::JsonObject SetDnsOverride(const std::vector<std::string>& servers);
    /**
     * mode == "auto": follow Windows system proxy;
     * mode == "off": disable guest proxy;
     * mode == "manual": forward strictly to (host, port) via scoped AF_VSOCK 22357 tunnel.
     */
    winrt::Windows::Data::Json::JsonObject SetProxyMode(
        const std::string& mode,
        const std::string& host = "",
        uint16_t port = 0,
        const std::string& exclusions = "");

private:
    class ScopedProxyForwarder;

    VmSupervisor& m_vm;
    SetGuestNetConfigFn m_setGuestNetConfig;
    std::unique_ptr<NetControlClient> m_netCtrl;
    std::unique_ptr<SlirpControlClient> m_slirpCtrl;
    std::unique_ptr<ScopedProxyForwarder> m_proxyForwarder;

    std::mutex m_stateMutex;
    HostNetworkSnapshot m_lastHost{};
    bool m_haveBaseline = false;
    bool m_dnsManualOverride = false;
    bool m_linkManualOverride = false;
    std::string m_proxyMode = "auto";  // "auto", "off", "manual"
    std::string m_manualProxyHost;
    uint16_t m_manualProxyPort = 0;
    std::string m_manualProxyExclusions;
    bool m_appliedProxyEnabled = false;
    std::string m_appliedProxyTarget;
    uint32_t m_appliedTunnelPort = 0;
    uint64_t m_routeChangeEvents = 0;

    std::atomic<bool> m_stop{false};
    HANDLE m_wakeEvent = nullptr;
    std::thread m_monitorThread;
    std::thread m_regWatchThread;

    void SignalChange();
    void MonitorLoop();
    void RegWatchLoop();
    void ReconcileHostChange(bool forceProxySync);
    winrt::Windows::Data::Json::JsonObject ApplyProxyLocked(
        bool enabled,
        const std::string& host,
        uint16_t port,
        const std::string& exclusions);

    static void WINAPI OnRouteChange(PVOID ctx, void* row, int notifType);
    static void WINAPI OnInterfaceChange(PVOID ctx, void* row, int notifType);
};
