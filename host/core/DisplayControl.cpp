#include "DisplayControl.h"
#include "TextUtil.h"

#include <iostream>
#include <stdexcept>
#include <thread>
#include <winrt/Windows.Foundation.Collections.h>

using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

DisplayControlClient::DisplayControlClient(std::wstring pipePath)
    : m_pipePath(std::move(pipePath))
{
}

void DisplayControlClient::WaitReady(std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    for (;;)
    {
        try
        {
            JsonObject cmd;
            cmd.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"list"));
            const auto resp = SendCommand(cmd, std::chrono::seconds(3));
            if (resp.GetNamedBoolean(L"ok"))
            {
                return;
            }
        }
        catch (...)
        {
        }
        if (std::chrono::steady_clock::now() >= deadline)
        {
            throw std::runtime_error(
                "timed out waiting for crosvm WSA_DISPLAY_CTRL_PIPE: " + Narrow(m_pipePath));
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
}

uint32_t DisplayControlClient::AddDisplay(
    uint32_t width, uint32_t height, uint32_t dpi, uint32_t refreshRate)
{
    JsonObject cmd;
    cmd.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"add"));
    cmd.SetNamedValue(L"width", JsonValue::CreateNumberValue(width));
    cmd.SetNamedValue(L"height", JsonValue::CreateNumberValue(height));
    cmd.SetNamedValue(L"dpi", JsonValue::CreateNumberValue(dpi));
    cmd.SetNamedValue(L"refresh_rate", JsonValue::CreateNumberValue(refreshRate));
    const auto resp = SendCommand(cmd);
    if (!resp.GetNamedBoolean(L"ok"))
    {
        throw std::runtime_error(
            "crosvm display add failed: " + ToUtf8(resp.Stringify().c_str()));
    }
    const auto scanoutId = static_cast<uint32_t>(resp.GetNamedNumber(L"scanout_id"));
    std::cout << "crosvm_display_add scanout_id=" << scanoutId
              << " size=" << width << "x" << height
              << " dpi=" << dpi << " rr=" << refreshRate << '\n';
    return scanoutId;
}

void DisplayControlClient::ResizeDisplay(
    uint32_t scanoutId, uint32_t width, uint32_t height, uint32_t dpi, uint32_t refreshRate)
{
    JsonObject cmd;
    cmd.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"resize"));
    cmd.SetNamedValue(L"scanout_id", JsonValue::CreateNumberValue(scanoutId));
    cmd.SetNamedValue(L"width", JsonValue::CreateNumberValue(width));
    cmd.SetNamedValue(L"height", JsonValue::CreateNumberValue(height));
    cmd.SetNamedValue(L"dpi", JsonValue::CreateNumberValue(dpi));
    cmd.SetNamedValue(L"refresh_rate", JsonValue::CreateNumberValue(refreshRate));
    const auto resp = SendCommand(cmd);
    if (!resp.GetNamedBoolean(L"ok"))
    {
        throw std::runtime_error(
            "crosvm display resize failed: " + ToUtf8(resp.Stringify().c_str()));
    }
    std::cout << "crosvm_display_resize scanout_id=" << scanoutId
              << " size=" << width << "x" << height
              << " dpi=" << dpi << " rr=" << refreshRate << '\n';
}

void DisplayControlClient::RemoveDisplay(uint32_t scanoutId)
{
    JsonObject cmd;
    cmd.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"remove"));
    cmd.SetNamedValue(L"scanout_id", JsonValue::CreateNumberValue(scanoutId));
    const auto resp = SendCommand(cmd);
    if (!resp.GetNamedBoolean(L"ok"))
    {
        throw std::runtime_error(
            "crosvm display remove failed: " + ToUtf8(resp.Stringify().c_str()));
    }
    std::cout << "crosvm_display_remove scanout_id=" << scanoutId << '\n';
}

JsonObject DisplayControlClient::ListDisplays()
{
    JsonObject cmd;
    cmd.SetNamedValue(L"cmd", JsonValue::CreateStringValue(L"list"));
    return SendCommand(cmd);
}

JsonObject DisplayControlClient::SendCommand(
    const JsonObject& command, std::chrono::milliseconds timeout)
{
    std::lock_guard lock(m_mutex);
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (;;)
    {
        pipe = ::CreateFileW(
            m_pipePath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        if (pipe != INVALID_HANDLE_VALUE)
        {
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline)
        {
            throw std::runtime_error(
                "cannot connect to WSA_DISPLAY_CTRL_PIPE (err="
                + std::to_string(::GetLastError()) + ")");
        }
        ::WaitNamedPipeW(m_pipePath.c_str(), 100);
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    auto line = ToUtf8(command.Stringify().c_str()) + "\n";
    DWORD written = 0;
    const BOOL wok = ::WriteFile(
        pipe, line.data(), static_cast<DWORD>(line.size()), &written, nullptr);
    if (!wok || written != line.size())
    {
        const DWORD err = ::GetLastError();
        ::CloseHandle(pipe);
        throw std::runtime_error("WSA_DISPLAY_CTRL_PIPE write failed (err=" + std::to_string(err) + ")");
    }
    std::string response;
    char buf[1024];
    for (;;)
    {
        DWORD got = 0;
        if (!::ReadFile(pipe, buf, sizeof(buf), &got, nullptr) || got == 0)
        {
            break;
        }
        response.append(buf, got);
        if (response.find('\n') != std::string::npos)
        {
            break;
        }
    }
    ::CloseHandle(pipe);
    const auto nl = response.find('\n');
    if (nl != std::string::npos)
    {
        response.resize(nl);
    }
    if (response.empty())
    {
        throw std::runtime_error("empty response from WSA_DISPLAY_CTRL_PIPE");
    }
    return JsonObject::Parse(winrt::to_hstring(response));
}
