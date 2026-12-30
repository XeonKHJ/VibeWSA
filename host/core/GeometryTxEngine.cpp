#include "GeometryTxEngine.h"

#include <iostream>
#include <winrt/Windows.Foundation.Collections.h>

GeometryTxEngine::GeometryTxEngine(DisplayControlClient& displayCtrl, ControlClient& control) noexcept
    : m_displayCtrl(displayCtrl), m_control(control)
{
}

GeometryTxResult GeometryTxEngine::Resize(
    uint32_t windowId,
    uint32_t scanoutId,
    uint32_t width,
    uint32_t height,
    uint32_t densityDpi,
    uint32_t refreshRate,
    uint32_t expectedGeometryVersion)
{
    std::lock_guard lock(m_txMutex);
    m_displayCtrl.ResizeDisplay(scanoutId, width, height, densityDpi, refreshRate);
    const auto response =
        m_control.UpdateGeometry(windowId, width, height, densityDpi, expectedGeometryVersion);

    GeometryTxResult result{};
    result.width = static_cast<uint32_t>(response.GetNamedNumber(L"width"));
    result.height = static_cast<uint32_t>(response.GetNamedNumber(L"height"));
    result.densityDpi = static_cast<uint32_t>(response.GetNamedNumber(L"densityDpi"));
    result.geometryVersion = static_cast<uint32_t>(response.GetNamedNumber(L"geometryVersion"));
    result.streamReset = response.GetNamedBoolean(L"streamReset");

    std::cout << "geometry window=" << windowId
              << " scanout=" << scanoutId
              << " width=" << result.width
              << " height=" << result.height
              << " densityDpi=" << result.densityDpi
              << " version=" << result.geometryVersion
              << " streamReset=" << (result.streamReset ? "true" : "false") << '\n';
    return result;
}
