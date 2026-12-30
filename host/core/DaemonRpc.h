#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winrt/Windows.Data.Json.h>

#include "TextUtil.h"

/**
 * Per-user local Named Pipe JSON-lines RPC transport (PIPE_REJECT_REMOTE_CLIENTS, Medium Integrity).
 * Shared by wsa-daemon (server), wsa-ctl (CLI client), and wsa-window-host (daemon-attached UI client).
 */
class DaemonRpcClient
{
public:
    explicit DaemonRpcClient(std::wstring pipePath);

    static std::wstring DefaultPipePath();

    winrt::Windows::Data::Json::JsonObject Call(
        const winrt::Windows::Data::Json::JsonObject& request,
        std::chrono::milliseconds timeout = std::chrono::seconds(30)) const;

    bool Ping(std::chrono::milliseconds timeout = std::chrono::seconds(2)) const;
    const std::wstring& PipePath() const noexcept { return m_pipePath; }

private:
    std::wstring m_pipePath;
};

/**
 * Multi-client local Named Pipe JSON-lines RPC server. Each connected client runs on a worker
 * thread and can issue one or more newline-delimited JSON requests.
 */
class DaemonRpcServer
{
public:
    using Handler = std::function<winrt::Windows::Data::Json::JsonObject(
        const winrt::Windows::Data::Json::JsonObject&)>;

    DaemonRpcServer(std::wstring pipePath, Handler handler);
    ~DaemonRpcServer();

    void Start();
    void Stop();
    const std::wstring& PipePath() const noexcept { return m_pipePath; }

private:
    std::wstring m_pipePath;
    Handler m_handler;
    std::atomic<bool> m_stop{false};
    std::thread m_acceptThread;

    void AcceptLoop();
    void ServeClient(HANDLE pipe);
};
