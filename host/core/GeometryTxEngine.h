#pragma once

#include <cstdint>
#include <mutex>

#include "BridgeProtocol.h"
#include "DisplayControl.h"

struct GeometryTxResult
{
    uint32_t width{};
    uint32_t height{};
    uint32_t densityDpi{};
    uint32_t geometryVersion{};
    bool streamReset{};
};

/**
 * Coordinates the atomic cross-channel hardware resize transaction:
 *   1. Update crosvm virtio-gpu scanout EDID & refresh rate via WSA_DISPLAY_CTRL_PIPE.
 *   2. Wait for Android SurfaceFlinger/DisplayManager & sync DPI via WsaBridge UpdateGeometry.
 * Serialized so concurrent window resizes never race on display state (reused by wsa-window-host & wsa-daemon).
 */
class GeometryTxEngine
{
public:
    GeometryTxEngine(DisplayControlClient& displayCtrl, ControlClient& control) noexcept;

    GeometryTxResult Resize(
        uint32_t windowId,
        uint32_t scanoutId,
        uint32_t width,
        uint32_t height,
        uint32_t densityDpi,
        uint32_t refreshRate,
        uint32_t expectedGeometryVersion);

private:
    DisplayControlClient& m_displayCtrl;
    ControlClient& m_control;
    std::mutex m_txMutex;
};
