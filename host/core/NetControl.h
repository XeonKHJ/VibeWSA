#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include <winrt/Windows.Data.Json.h>

/**
 * Local Named Pipe client for crosvm's WSA_NET_CTRL_PIPE (\\.\pipe\<host-guid>\wsa-net-ctrl),
 * driving VirtIO-Net carrier link state (VIRTIO_NET_S_LINK_UP + VHOST_USER_CONFIG_CHANGE_MSG).
 */
class NetControlClient
{
public:
    explicit NetControlClient(std::wstring pipePath);

    bool WaitReady(std::chrono::seconds timeout);
    winrt::Windows::Data::Json::JsonObject Status();
    winrt::Windows::Data::Json::JsonObject SetLink(bool up);
    winrt::Windows::Data::Json::JsonObject PulseLink(uint32_t downMs = 300);

private:
    std::wstring m_pipePath;
    std::mutex m_mutex;

    winrt::Windows::Data::Json::JsonObject SendCommand(
        const std::string& jsonLine, std::chrono::seconds timeout = std::chrono::seconds(10));
};

/**
 * Local Named Pipe client for crosvm's WSA_SLIRP_CTRL_PIPE (\\.\pipe\<host-guid>\wsa-slirp-ctrl),
 * managing active-route Windows DNS self-healing and deterministic DNS override.
 */
class SlirpControlClient
{
public:
    explicit SlirpControlClient(std::wstring pipePath);

    bool WaitReady(std::chrono::seconds timeout);
    winrt::Windows::Data::Json::JsonObject Status();
    winrt::Windows::Data::Json::JsonObject RefreshDns();
    winrt::Windows::Data::Json::JsonObject SetDns(const std::vector<std::string>& servers);

private:
    std::wstring m_pipePath;
    std::mutex m_mutex;

    winrt::Windows::Data::Json::JsonObject SendCommand(
        const std::string& jsonLine, std::chrono::seconds timeout = std::chrono::seconds(10));
};
