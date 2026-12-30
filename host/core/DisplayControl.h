#pragma once

#include <chrono>
#include <cstdint>
#include <mutex>
#include <string>

#include <winrt/Windows.Data.Json.h>

/** Client for crosvm's WSA_DISPLAY_CTRL_PIPE JSON-lines dynamic display control channel. */
class DisplayControlClient
{
public:
    explicit DisplayControlClient(std::wstring pipePath);

    void WaitReady(std::chrono::seconds timeout);
    uint32_t AddDisplay(uint32_t width, uint32_t height, uint32_t dpi, uint32_t refreshRate);
    void ResizeDisplay(
        uint32_t scanoutId, uint32_t width, uint32_t height, uint32_t dpi, uint32_t refreshRate);
    void RemoveDisplay(uint32_t scanoutId);
    winrt::Windows::Data::Json::JsonObject ListDisplays();

private:
    std::wstring m_pipePath;
    std::mutex m_mutex;

    winrt::Windows::Data::Json::JsonObject SendCommand(
        const winrt::Windows::Data::Json::JsonObject& command,
        std::chrono::milliseconds timeout = std::chrono::seconds(15));
};
