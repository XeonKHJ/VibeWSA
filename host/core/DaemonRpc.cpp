#include "DaemonRpc.h"

#include <iostream>
#include <stdexcept>
#include <vector>
#include <winrt/Windows.Foundation.Collections.h>

using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

namespace
{
bool WriteAllSync(HANDLE h, const char* data, size_t len)
{
    size_t sent = 0;
    while (sent < len)
    {
        DWORD chunk = 0;
        const DWORD toSend = static_cast<DWORD>(std::min<size_t>(len - sent, 64 * 1024));
        if (!::WriteFile(h, data + sent, toSend, &chunk, nullptr) || chunk == 0)
        {
            return false;
        }
        sent += chunk;
    }
    return true;
}

bool ReadLineSync(HANDLE h, std::string& outLine, size_t maxBytes = 1024 * 1024)
{
    outLine.clear();
    char ch = 0;
    while (outLine.size() < maxBytes)
    {
        DWORD got = 0;
        if (!::ReadFile(h, &ch, 1, &got, nullptr) || got == 0)
        {
            return !outLine.empty();
        }
        if (ch == '\n')
        {
            if (!outLine.empty() && outLine.back() == '\r')
            {
                outLine.pop_back();
            }
            return true;
        }
        outLine.push_back(ch);
    }
    return false;
}
}  // namespace

std::wstring DaemonRpcClient::DefaultPipePath()
{
    return L"\\\\.\\pipe\\WsaDaemon";
}

DaemonRpcClient::DaemonRpcClient(std::wstring pipePath)
    : m_pipePath(pipePath.empty() ? DefaultPipePath() : std::move(pipePath))
{
}

JsonObject DaemonRpcClient::Call(
    const JsonObject& request, std::chrono::milliseconds timeout) const
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    HANDLE h = INVALID_HANDLE_VALUE;
    while (h == INVALID_HANDLE_VALUE)
    {
        h = ::CreateFileW(
            m_pipePath.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr);
        if (h != INVALID_HANDLE_VALUE)
        {
            break;
        }
        const DWORD err = ::GetLastError();
        if (std::chrono::steady_clock::now() >= deadline)
        {
            throw std::runtime_error(
                "cannot connect to daemon pipe " + Narrow(m_pipePath)
                + " (err=" + std::to_string(err) + ")");
        }
        if (err == ERROR_PIPE_BUSY)
        {
            ::WaitNamedPipeW(m_pipePath.c_str(), 100);
        }
        else
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    }

    struct HandleGuard
    {
        HANDLE h;
        ~HandleGuard()
        {
            if (h != INVALID_HANDLE_VALUE)
            {
                ::CloseHandle(h);
            }
        }
    } guard{h};

    std::string line = ToUtf8(request.Stringify().c_str());
    line.push_back('\n');
    if (!WriteAllSync(h, line.data(), line.size()))
    {
        throw std::runtime_error(
            "failed writing daemon RPC request (err=" + std::to_string(::GetLastError()) + ")");
    }
    ::FlushFileBuffers(h);

    std::string reply;
    if (!ReadLineSync(h, reply) || reply.empty())
    {
        throw std::runtime_error("daemon closed pipe before replying");
    }
    return JsonObject::Parse(winrt::to_hstring(reply));
}

bool DaemonRpcClient::Ping(std::chrono::milliseconds timeout) const
{
    try
    {
        JsonObject req;
        req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"status"));
        const auto resp = Call(req, timeout);
        return resp.GetNamedBoolean(L"ok", false);
    }
    catch (...)
    {
        return false;
    }
}

DaemonRpcServer::DaemonRpcServer(std::wstring pipePath, Handler handler)
    : m_pipePath(pipePath.empty() ? DaemonRpcClient::DefaultPipePath() : std::move(pipePath)),
      m_handler(std::move(handler))
{
}

DaemonRpcServer::~DaemonRpcServer()
{
    Stop();
}

void DaemonRpcServer::Start()
{
    m_stop.store(false, std::memory_order_release);
    m_acceptThread = std::thread([this] { AcceptLoop(); });
}

void DaemonRpcServer::Stop()
{
    if (!m_stop.exchange(true, std::memory_order_acq_rel))
    {
        if (m_acceptThread.joinable())
        {
            ::CancelSynchronousIo(m_acceptThread.native_handle());
        }
        HANDLE wake = ::CreateFileW(
            m_pipePath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (wake != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(wake);
        }
    }
    if (m_acceptThread.joinable())
    {
        ::CancelSynchronousIo(m_acceptThread.native_handle());
        m_acceptThread.join();
    }
}

void DaemonRpcServer::AcceptLoop()
{
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    while (!m_stop.load(std::memory_order_acquire))
    {
        HANDLE pipe = ::CreateNamedPipeW(
            m_pipePath.c_str(),
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES,
            256 * 1024,
            256 * 1024,
            0,
            nullptr);
        if (pipe == INVALID_HANDLE_VALUE)
        {
            std::cerr << "DaemonRpcServer CreateNamedPipeW failed err=" << ::GetLastError() << '\n';
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }
        const BOOL connected = ::ConnectNamedPipe(pipe, nullptr);
        if (!connected && ::GetLastError() != ERROR_PIPE_CONNECTED)
        {
            ::CloseHandle(pipe);
            continue;
        }
        if (m_stop.load(std::memory_order_acquire))
        {
            ::DisconnectNamedPipe(pipe);
            ::CloseHandle(pipe);
            break;
        }
        std::thread([this, pipe] {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            ServeClient(pipe);
            winrt::uninit_apartment();
        }).detach();
    }
    winrt::uninit_apartment();
}

void DaemonRpcServer::ServeClient(HANDLE pipe)
{
    std::string line;
    while (!m_stop.load(std::memory_order_acquire) && ReadLineSync(pipe, line))
    {
        if (line.empty())
        {
            continue;
        }
        JsonObject reply;
        try
        {
            const auto req = JsonObject::Parse(winrt::to_hstring(line));
            reply = m_handler(req);
        }
        catch (const std::exception& e)
        {
            reply.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
            reply.SetNamedValue(L"error", JsonValue::CreateStringValue(winrt::to_hstring(e.what())));
        }
        catch (const winrt::hresult_error& e)
        {
            reply.SetNamedValue(L"ok", JsonValue::CreateBooleanValue(false));
            reply.SetNamedValue(L"error", JsonValue::CreateStringValue(e.message()));
        }
        std::string out = ToUtf8(reply.Stringify().c_str());
        out.push_back('\n');
        if (!WriteAllSync(pipe, out.data(), out.size()))
        {
            break;
        }
        ::FlushFileBuffers(pipe);
    }
    ::DisconnectNamedPipe(pipe);
    ::CloseHandle(pipe);
}
