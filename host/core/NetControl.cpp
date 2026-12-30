#include "NetControl.h"
#include "TextUtil.h"

#include <winrt/Windows.Foundation.Collections.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <sstream>
#include <stdexcept>
#include <thread>

using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

namespace
{
JsonObject CallJsonLinePipe(
    const std::wstring& pipePath, const std::string& jsonLine, std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    while (pipe == INVALID_HANDLE_VALUE)
    {
        pipe = ::CreateFileW(
            pipePath.c_str(),
            GENERIC_READ | GENERIC_WRITE,
            0,
            nullptr,
            OPEN_EXISTING,
            0,
            nullptr);
        if (pipe != INVALID_HANDLE_VALUE)
        {
            break;
        }
        const DWORD err = ::GetLastError();
        if (std::chrono::steady_clock::now() >= deadline)
        {
            throw std::runtime_error(
                "cannot connect to control pipe " + Narrow(pipePath)
                + " (err=" + std::to_string(err) + ")");
        }
        if (err == ERROR_PIPE_BUSY)
        {
            ::WaitNamedPipeW(pipePath.c_str(), 100);
        }
        else
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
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
    } guard{pipe};

    std::string wire = jsonLine;
    if (wire.empty() || wire.back() != '\n')
    {
        wire.push_back('\n');
    }
    size_t sent = 0;
    while (sent < wire.size())
    {
        DWORD wrote = 0;
        if (!::WriteFile(
                pipe, wire.data() + sent, static_cast<DWORD>(wire.size() - sent), &wrote, nullptr)
            || wrote == 0)
        {
            throw std::runtime_error(
                "pipe write failed on " + Narrow(pipePath)
                + " (err=" + std::to_string(::GetLastError()) + ")");
        }
        sent += wrote;
    }
    ::FlushFileBuffers(pipe);

    std::string reply;
    char ch = 0;
    while (reply.size() < 64 * 1024)
    {
        DWORD got = 0;
        if (!::ReadFile(pipe, &ch, 1, &got, nullptr) || got == 0)
        {
            break;
        }
        if (ch == '\n')
        {
            break;
        }
        if (ch != '\r')
        {
            reply.push_back(ch);
        }
    }
    if (reply.empty())
    {
        throw std::runtime_error("empty reply from pipe " + Narrow(pipePath));
    }
    return JsonObject::Parse(winrt::to_hstring(reply));
}
}  // namespace

NetControlClient::NetControlClient(std::wstring pipePath) : m_pipePath(std::move(pipePath)) {}

bool NetControlClient::WaitReady(std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        try
        {
            const auto st = Status();
            if (st.GetNamedBoolean(L"ok", false))
            {
                return true;
            }
        }
        catch (...)
        {
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return false;
}

JsonObject NetControlClient::Status()
{
    return SendCommand(R"({"cmd":"status"})");
}

JsonObject NetControlClient::SetLink(bool up)
{
    return SendCommand(std::string(R"({"cmd":"set_link","up":)") + (up ? "true}" : "false}"));
}

JsonObject NetControlClient::PulseLink(uint32_t downMs)
{
    return SendCommand(
        std::string(R"({"cmd":"pulse_link","down_ms":)") + std::to_string(downMs) + "}",
        std::chrono::seconds(15));
}

JsonObject NetControlClient::SendCommand(const std::string& jsonLine, std::chrono::seconds timeout)
{
    std::lock_guard lk(m_mutex);
    return CallJsonLinePipe(m_pipePath, jsonLine, timeout);
}

SlirpControlClient::SlirpControlClient(std::wstring pipePath) : m_pipePath(std::move(pipePath)) {}

bool SlirpControlClient::WaitReady(std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        try
        {
            const auto st = Status();
            if (st.GetNamedBoolean(L"ok", false))
            {
                return true;
            }
        }
        catch (...)
        {
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return false;
}

JsonObject SlirpControlClient::Status()
{
    return SendCommand(R"({"cmd":"status"})");
}

JsonObject SlirpControlClient::RefreshDns()
{
    return SendCommand(R"({"cmd":"refresh_dns"})");
}

JsonObject SlirpControlClient::SetDns(const std::vector<std::string>& servers)
{
    JsonObject req;
    req.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"set_dns"));
    JsonArray arr;
    for (const auto& s : servers)
    {
        arr.Append(JsonValue::CreateStringValue(winrt::to_hstring(s)));
    }
    req.SetNamedValue(L"servers", arr);
    return SendCommand(ToUtf8(req.Stringify().c_str()));
}

JsonObject SlirpControlClient::SendCommand(
    const std::string& jsonLine, std::chrono::seconds timeout)
{
    std::lock_guard lk(m_mutex);
    return CallJsonLinePipe(m_pipePath, jsonLine, timeout);
}
