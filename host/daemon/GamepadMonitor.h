#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <winrt/Windows.Data.Json.h>

struct GamepadAxesState
{
    uint8_t controllerId{0};
    float axisX{0.0f};
    float axisY{0.0f};
    float axisZ{0.0f};
    float axisRz{0.0f};
    float axisLTrigger{0.0f};
    float axisRTrigger{0.0f};
    float axisHatX{0.0f};
    float axisHatY{0.0f};
};

struct GamepadReleasePlan
{
    uint32_t windowId{0};
    std::vector<std::pair<uint8_t, int32_t>> buttonsToRelease;  // (controllerId, androidKeyCode)
    std::vector<uint8_t> axesToReset;                           // controllerId
};

struct GamepadControllerInfo
{
    uint32_t slot{0};
    std::string backend;  // "xinput" | "directinput"
    std::string name;
    bool connected{false};
};

/**
 * Polls Windows XInput (xinput1_4.dll / xinput9_1_0.dll) and enumerates/polls DirectInput
 * (dinput8.dll) game controllers at ~120 Hz when connected, routing events strictly to the
 * currently focused Android window. Tracks both physical and externally injected held
 * buttons/axes so focus transitions cleanly release all inputs on the losing window before
 * switching guest focus, without re-entering BridgeGateway's mutex.
 */
class GamepadMonitor
{
public:
    using ButtonCallback = std::function<void(uint32_t windowId, uint8_t controllerId, int32_t keyCode, bool down)>;
    using AxesCallback = std::function<void(uint32_t windowId, const GamepadAxesState& axes)>;

    GamepadMonitor(ButtonCallback onButton, AxesCallback onAxes);
    ~GamepadMonitor();

    GamepadMonitor(const GamepadMonitor&) = delete;
    GamepadMonitor& operator=(const GamepadMonitor&) = delete;

    void Start();
    void Stop();

    /**
     * Phase 1 of a focus transition: atomically pauses physical polling (m_focusedWindow = 0)
     * and collects all held buttons & non-neutral axes (physical + externally injected) for any
     * window losing focus, WITHOUT invoking callbacks (no bridge-mutex re-entry).
     * Caller must dispatch the returned release plans to the guest BEFORE calling SetFocus, then
     * call CompleteFocusTransition(nextFocusedOut).
     */
    std::vector<GamepadReleasePlan> BeginFocusTransition(
        uint32_t targetWindowId, bool focused, uint32_t& nextFocusedOut);

    /** Phase 2 of a focus transition: publishes the new focused window to physical polling. */
    void CompleteFocusTransition(uint32_t nextFocused) noexcept;

    /** Discards tracked injected state & focus when a window is closed. */
    void ClearWindowState(uint32_t windowId);

    uint32_t FocusedWindow() const noexcept { return m_focusedWindow.load(std::memory_order_acquire); }

    /** Tracks externally injected button down/up & increments telemetry counter. */
    void RecordExternalButton(uint32_t windowId, uint8_t controllerId, int32_t keyCode, bool down);

    /** Tracks externally injected axes (non-neutral vs neutral) & increments telemetry counter. */
    void RecordExternalAxes(uint32_t windowId, const GamepadAxesState& axes);

    /** Increments telemetry counters for direct releases or dropped external dispatches. */
    void NoteExternalButtonDispatch() noexcept { ++m_dispatchedButtons; }
    void NoteExternalMotionDispatch() noexcept { ++m_dispatchedMotions; }

    winrt::Windows::Data::Json::JsonObject StatusJson() const;

    /** Maps friendly button names ("a","b","x","y","l1","r1","start","select","dpad_up",...) to Android KEYCODE_*. */
    static int32_t ParseButtonNameToKeyCode(std::string_view name);

private:
    struct SlotState
    {
        bool connected{false};
        uint16_t buttons{0};
        GamepadAxesState axes{};
    };

    struct InjectedWindowState
    {
        std::set<std::pair<uint8_t, int32_t>> heldButtons;
        std::set<uint8_t> nonNeutralControllers;
    };

    void PollLoop();
    void ProbeDirectInputDevices();

    ButtonCallback m_onButton;
    AxesCallback m_onAxes;

    std::atomic<bool> m_stop{false};
    std::atomic<uint32_t> m_focusedWindow{0};
    std::thread m_pollThread;

    mutable std::mutex m_stateMutex;
    bool m_xinputAvailable{false};
    bool m_directInputAvailable{false};
    std::string m_xinputModule;
    SlotState m_xinputSlots[4]{};
    std::unordered_map<uint32_t, InjectedWindowState> m_injectedByWindow;
    std::vector<GamepadControllerInfo> m_directInputControllers;

    std::atomic<uint64_t> m_dispatchedButtons{0};
    std::atomic<uint64_t> m_dispatchedMotions{0};
};
