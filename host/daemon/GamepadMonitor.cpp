#include "GamepadMonitor.h"

#include "../core/TextUtil.h"
#include <winrt/Windows.Foundation.Collections.h>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <xinput.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <map>

using winrt::Windows::Data::Json::JsonArray;
using winrt::Windows::Data::Json::JsonObject;
using winrt::Windows::Data::Json::JsonValue;

namespace
{

using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using DirectInput8CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);

// Android KeyEvent.KEYCODE_* constants for gamepad & D-Pad
constexpr int32_t kKeyDpadUp = 19;
constexpr int32_t kKeyDpadDown = 20;
constexpr int32_t kKeyDpadLeft = 21;
constexpr int32_t kKeyDpadRight = 22;
constexpr int32_t kKeyButtonA = 96;
constexpr int32_t kKeyButtonB = 97;
constexpr int32_t kKeyButtonX = 99;
constexpr int32_t kKeyButtonY = 100;
constexpr int32_t kKeyButtonL1 = 102;
constexpr int32_t kKeyButtonR1 = 103;
constexpr int32_t kKeyButtonL2 = 104;
constexpr int32_t kKeyButtonR2 = 105;
constexpr int32_t kKeyButtonThumbL = 106;
constexpr int32_t kKeyButtonThumbR = 107;
constexpr int32_t kKeyButtonStart = 108;
constexpr int32_t kKeyButtonSelect = 109;
constexpr int32_t kKeyButtonMode = 110;

struct ButtonMapEntry
{
    uint16_t xinputMask;
    int32_t androidKeyCode;
};

constexpr ButtonMapEntry kXInputButtonMap[] = {
    {XINPUT_GAMEPAD_A, kKeyButtonA},
    {XINPUT_GAMEPAD_B, kKeyButtonB},
    {XINPUT_GAMEPAD_X, kKeyButtonX},
    {XINPUT_GAMEPAD_Y, kKeyButtonY},
    {XINPUT_GAMEPAD_LEFT_SHOULDER, kKeyButtonL1},
    {XINPUT_GAMEPAD_RIGHT_SHOULDER, kKeyButtonR1},
    {XINPUT_GAMEPAD_LEFT_THUMB, kKeyButtonThumbL},
    {XINPUT_GAMEPAD_RIGHT_THUMB, kKeyButtonThumbR},
    {XINPUT_GAMEPAD_START, kKeyButtonStart},
    {XINPUT_GAMEPAD_BACK, kKeyButtonSelect},
    {XINPUT_GAMEPAD_DPAD_UP, kKeyDpadUp},
    {XINPUT_GAMEPAD_DPAD_DOWN, kKeyDpadDown},
    {XINPUT_GAMEPAD_DPAD_LEFT, kKeyDpadLeft},
    {XINPUT_GAMEPAD_DPAD_RIGHT, kKeyDpadRight},
};

float NormalizeStick(SHORT raw, int deadzone)
{
    const int v = static_cast<int>(raw);
    if (std::abs(v) <= deadzone)
    {
        return 0.0f;
    }
    const float sign = (v < 0) ? -1.0f : 1.0f;
    const float mag = static_cast<float>(std::abs(v) - deadzone) /
                      static_cast<float>(32767 - deadzone);
    return std::clamp(sign * mag, -1.0f, 1.0f);
}

float NormalizeTrigger(BYTE raw)
{
    if (raw <= XINPUT_GAMEPAD_TRIGGER_THRESHOLD)
    {
        return 0.0f;
    }
    return std::clamp(
        static_cast<float>(raw - XINPUT_GAMEPAD_TRIGGER_THRESHOLD) /
            static_cast<float>(255 - XINPUT_GAMEPAD_TRIGGER_THRESHOLD),
        0.0f,
        1.0f);
}

bool AxesSignificantlyChanged(const GamepadAxesState& a, const GamepadAxesState& b)
{
    constexpr float kEps = 0.01f;
    return std::fabs(a.axisX - b.axisX) > kEps ||
           std::fabs(a.axisY - b.axisY) > kEps ||
           std::fabs(a.axisZ - b.axisZ) > kEps ||
           std::fabs(a.axisRz - b.axisRz) > kEps ||
           std::fabs(a.axisLTrigger - b.axisLTrigger) > kEps ||
           std::fabs(a.axisRTrigger - b.axisRTrigger) > kEps ||
           std::fabs(a.axisHatX - b.axisHatX) > kEps ||
           std::fabs(a.axisHatY - b.axisHatY) > kEps;
}

bool AxesNonZero(const GamepadAxesState& a)
{
    return std::fabs(a.axisX) > 0.001f || std::fabs(a.axisY) > 0.001f ||
           std::fabs(a.axisZ) > 0.001f || std::fabs(a.axisRz) > 0.001f ||
           std::fabs(a.axisLTrigger) > 0.001f || std::fabs(a.axisRTrigger) > 0.001f ||
           std::fabs(a.axisHatX) > 0.001f || std::fabs(a.axisHatY) > 0.001f;
}

struct DiEnumContext
{
    IDirectInput8W* di8{nullptr};
    std::vector<GamepadControllerInfo>* out{nullptr};
    uint32_t nextSlot{4};
};

bool IsDirectInputDeviceXInput(IDirectInput8W* di8, const GUID& guidInstance)
{
    if (!di8) return false;
    IDirectInputDevice8W* dev = nullptr;
    if (FAILED(di8->CreateDevice(guidInstance, &dev, nullptr)) || !dev)
    {
        return false;
    }
    DIPROPGUIDANDPATH prop{};
    prop.diph.dwSize = sizeof(prop);
    prop.diph.dwHeaderSize = sizeof(DIPROPHEADER);
    prop.diph.dwObj = 0;
    prop.diph.dwHow = DIPH_DEVICE;
    bool isXInput = false;
    if (SUCCEEDED(dev->GetProperty(DIPROP_GUIDANDPATH, &prop.diph)))
    {
        std::wstring path(prop.wszPath);
        for (auto& ch : path)
        {
            if (ch >= L'a' && ch <= L'z')
            {
                ch = static_cast<wchar_t>(ch - L'a' + L'A');
            }
        }
        // Per Microsoft's XInput/DirectInput coexistence specification, all XInput-backed HID
        // paths contain "&IG_xx" and must be excluded from DirectInput to prevent double-counting.
        if (path.find(L"IG_") != std::wstring::npos)
        {
            isXInput = true;
        }
    }
    dev->Release();
    return isXInput;
}

BOOL CALLBACK EnumDirectInputCb(LPCDIDEVICEINSTANCEW inst, LPVOID pvRef)
{
    if (!inst || !pvRef)
    {
        return DIENUM_CONTINUE;
    }
    auto* ctx = static_cast<DiEnumContext*>(pvRef);
    if (IsDirectInputDeviceXInput(ctx->di8, inst->guidInstance))
    {
        return DIENUM_CONTINUE;
    }
    GamepadControllerInfo info;
    info.slot = ctx->nextSlot++;
    info.backend = "directinput";
    info.name = Narrow(inst->tszProductName);
    info.connected = true;
    ctx->out->push_back(std::move(info));
    return DIENUM_CONTINUE;
}

}  // namespace

GamepadMonitor::GamepadMonitor(ButtonCallback onButton, AxesCallback onAxes)
    : m_onButton(std::move(onButton)), m_onAxes(std::move(onAxes))
{
}

GamepadMonitor::~GamepadMonitor()
{
    Stop();
}

void GamepadMonitor::Start()
{
    m_stop.store(false, std::memory_order_release);
    ProbeDirectInputDevices();
    m_pollThread = std::thread([this] { PollLoop(); });
}

void GamepadMonitor::Stop()
{
    m_stop.store(true, std::memory_order_release);
    if (m_pollThread.joinable())
    {
        m_pollThread.join();
    }
}

std::vector<GamepadReleasePlan> GamepadMonitor::BeginFocusTransition(
    uint32_t targetWindowId, bool focused, uint32_t& nextFocusedOut)
{
    std::lock_guard lock(m_stateMutex);
    // Pause physical polling while guest focus transition + release packets are in flight.
    const uint32_t prev = m_focusedWindow.exchange(0, std::memory_order_acq_rel);
    if (focused)
    {
        nextFocusedOut = targetWindowId;
    }
    else
    {
        nextFocusedOut = (prev == targetWindowId) ? 0u : prev;
    }

    struct PendingSets
    {
        std::set<std::pair<uint8_t, int32_t>> buttons;
        std::set<uint8_t> axes;
    };
    std::map<uint32_t, PendingSets> byWin;

    // 1. Drain physical XInput held buttons & non-neutral axes if physical focus leaves prev.
    if (prev != 0 && prev != nextFocusedOut)
    {
        auto& entry = byWin[prev];
        for (uint8_t s = 0; s < 4; ++s)
        {
            auto& slot = m_xinputSlots[s];
            if (slot.buttons != 0)
            {
                for (const auto& m : kXInputButtonMap)
                {
                    if ((slot.buttons & m.xinputMask) != 0)
                    {
                        entry.buttons.emplace(s, m.androidKeyCode);
                    }
                }
                slot.buttons = 0;
            }
            if (AxesNonZero(slot.axes))
            {
                slot.axes = {};
                slot.axes.controllerId = s;
                entry.axes.insert(s);
            }
        }
    }

    // 2. Drain externally injected held buttons & deflected axes for any window losing focus.
    if (focused)
    {
        for (auto it = m_injectedByWindow.begin(); it != m_injectedByWindow.end();)
        {
            if (it->first != targetWindowId)
            {
                auto& entry = byWin[it->first];
                entry.buttons.insert(it->second.heldButtons.begin(), it->second.heldButtons.end());
                entry.axes.insert(
                    it->second.nonNeutralControllers.begin(),
                    it->second.nonNeutralControllers.end());
                it = m_injectedByWindow.erase(it);
            }
            else
            {
                ++it;
            }
        }
    }
    else if (targetWindowId != 0)
    {
        auto it = m_injectedByWindow.find(targetWindowId);
        if (it != m_injectedByWindow.end())
        {
            auto& entry = byWin[it->first];
            entry.buttons.insert(it->second.heldButtons.begin(), it->second.heldButtons.end());
            entry.axes.insert(
                it->second.nonNeutralControllers.begin(),
                it->second.nonNeutralControllers.end());
            m_injectedByWindow.erase(it);
        }
    }

    std::vector<GamepadReleasePlan> plans;
    for (auto& [wid, sets] : byWin)
    {
        if (sets.buttons.empty() && sets.axes.empty())
        {
            continue;
        }
        GamepadReleasePlan plan;
        plan.windowId = wid;
        plan.buttonsToRelease.assign(sets.buttons.begin(), sets.buttons.end());
        plan.axesToReset.assign(sets.axes.begin(), sets.axes.end());
        plans.push_back(std::move(plan));
    }
    return plans;
}

void GamepadMonitor::CompleteFocusTransition(uint32_t nextFocused) noexcept
{
    m_focusedWindow.store(nextFocused, std::memory_order_release);
}

void GamepadMonitor::ClearWindowState(uint32_t windowId)
{
    if (windowId == 0)
    {
        return;
    }
    std::lock_guard lock(m_stateMutex);
    uint32_t expected = windowId;
    if (m_focusedWindow.compare_exchange_strong(expected, 0u, std::memory_order_acq_rel))
    {
        for (uint8_t s = 0; s < 4; ++s)
        {
            m_xinputSlots[s].buttons = 0;
            m_xinputSlots[s].axes = {};
            m_xinputSlots[s].axes.controllerId = s;
        }
    }
    m_injectedByWindow.erase(windowId);
}

void GamepadMonitor::RecordExternalButton(
    uint32_t windowId, uint8_t controllerId, int32_t keyCode, bool down)
{
    ++m_dispatchedButtons;
    if (windowId == 0 || keyCode <= 0)
    {
        return;
    }
    std::lock_guard lock(m_stateMutex);
    if (down)
    {
        m_injectedByWindow[windowId].heldButtons.emplace(controllerId, keyCode);
    }
    else
    {
        auto it = m_injectedByWindow.find(windowId);
        if (it != m_injectedByWindow.end())
        {
            it->second.heldButtons.erase({controllerId, keyCode});
            if (it->second.heldButtons.empty() && it->second.nonNeutralControllers.empty())
            {
                m_injectedByWindow.erase(it);
            }
        }
    }
}

void GamepadMonitor::RecordExternalAxes(uint32_t windowId, const GamepadAxesState& axes)
{
    ++m_dispatchedMotions;
    if (windowId == 0)
    {
        return;
    }
    std::lock_guard lock(m_stateMutex);
    if (AxesNonZero(axes))
    {
        m_injectedByWindow[windowId].nonNeutralControllers.insert(axes.controllerId);
    }
    else
    {
        auto it = m_injectedByWindow.find(windowId);
        if (it != m_injectedByWindow.end())
        {
            it->second.nonNeutralControllers.erase(axes.controllerId);
            if (it->second.heldButtons.empty() && it->second.nonNeutralControllers.empty())
            {
                m_injectedByWindow.erase(it);
            }
        }
    }
}

void GamepadMonitor::ProbeDirectInputDevices()
{
    HMODULE hDi = ::LoadLibraryExW(L"dinput8.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!hDi)
    {
        std::lock_guard lock(m_stateMutex);
        m_directInputAvailable = false;
        m_directInputControllers.clear();
        return;
    }

    auto createFn = reinterpret_cast<DirectInput8CreateFn>(
        ::GetProcAddress(hDi, "DirectInput8Create"));
    std::vector<GamepadControllerInfo> found;
    bool avail = false;
    if (createFn)
    {
        IDirectInput8W* di8 = nullptr;
        const HRESULT hr = createFn(
            ::GetModuleHandleW(nullptr),
            DIRECTINPUT_VERSION,
            IID_IDirectInput8W,
            reinterpret_cast<void**>(&di8),
            nullptr);
        if (SUCCEEDED(hr) && di8)
        {
            avail = true;
            DiEnumContext ctx{di8, &found, 4};
            di8->EnumDevices(DI8DEVCLASS_GAMECTRL, EnumDirectInputCb, &ctx, DIEDFL_ATTACHEDONLY);
            di8->Release();
        }
    }
    ::FreeLibrary(hDi);

    std::lock_guard lock(m_stateMutex);
    m_directInputAvailable = avail;
    m_directInputControllers = std::move(found);
}

void GamepadMonitor::PollLoop()
{
    HMODULE hXInput = ::LoadLibraryExW(L"xinput1_4.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    std::string modName = "xinput1_4.dll";
    if (!hXInput)
    {
        hXInput = ::LoadLibraryExW(L"xinput9_1_0.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        modName = "xinput9_1_0.dll";
    }
    auto getState = hXInput
        ? reinterpret_cast<XInputGetStateFn>(::GetProcAddress(hXInput, "XInputGetState"))
        : nullptr;

    {
        std::lock_guard lock(m_stateMutex);
        m_xinputAvailable = (getState != nullptr);
        m_xinputModule = getState ? modName : "";
    }

    auto lastDiProbe = std::chrono::steady_clock::now();
    while (!m_stop.load(std::memory_order_acquire))
    {
        bool anyConnected = false;
        const uint32_t targetWin = m_focusedWindow.load(std::memory_order_acquire);

        if (getState)
        {
            for (DWORD s = 0; s < XUSER_MAX_COUNT; ++s)
            {
                XINPUT_STATE st{};
                const bool conn = (getState(s, &st) == ERROR_SUCCESS);
                if (conn)
                {
                    anyConnected = true;
                }

                std::vector<std::pair<int32_t, bool>> btnEvents;
                bool sendAxes = false;
                GamepadAxesState nextAxes{};
                nextAxes.controllerId = static_cast<uint8_t>(s);

                {
                    std::lock_guard lock(m_stateMutex);
                    auto& prev = m_xinputSlots[s];
                    if (!conn)
                    {
                        if (prev.connected && targetWin != 0)
                        {
                            for (const auto& entry : kXInputButtonMap)
                            {
                                if ((prev.buttons & entry.xinputMask) != 0)
                                {
                                    btnEvents.emplace_back(entry.androidKeyCode, false);
                                }
                            }
                            if (AxesNonZero(prev.axes))
                            {
                                sendAxes = true;
                            }
                        }
                        prev = {};
                        prev.axes.controllerId = static_cast<uint8_t>(s);
                    }
                    else
                    {
                        prev.connected = true;
                        const uint16_t curButtons = st.Gamepad.wButtons;
                        nextAxes.axisX = NormalizeStick(
                            st.Gamepad.sThumbLX, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
                        // Android AXIS_Y is negative UP, positive DOWN (inverse of XInput thumb Y)
                        nextAxes.axisY = -NormalizeStick(
                            st.Gamepad.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE);
                        nextAxes.axisZ = NormalizeStick(
                            st.Gamepad.sThumbRX, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
                        nextAxes.axisRz = -NormalizeStick(
                            st.Gamepad.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE);
                        nextAxes.axisLTrigger = NormalizeTrigger(st.Gamepad.bLeftTrigger);
                        nextAxes.axisRTrigger = NormalizeTrigger(st.Gamepad.bRightTrigger);
                        nextAxes.axisHatX = ((curButtons & XINPUT_GAMEPAD_DPAD_RIGHT) ? 1.0f : 0.0f) -
                                            ((curButtons & XINPUT_GAMEPAD_DPAD_LEFT) ? 1.0f : 0.0f);
                        nextAxes.axisHatY = ((curButtons & XINPUT_GAMEPAD_DPAD_DOWN) ? 1.0f : 0.0f) -
                                            ((curButtons & XINPUT_GAMEPAD_DPAD_UP) ? 1.0f : 0.0f);

                        if (targetWin != 0)
                        {
                            const uint16_t diff = curButtons ^ prev.buttons;
                            if (diff != 0)
                            {
                                for (const auto& entry : kXInputButtonMap)
                                {
                                    if ((diff & entry.xinputMask) != 0)
                                    {
                                        const bool isDown = (curButtons & entry.xinputMask) != 0;
                                        btnEvents.emplace_back(entry.androidKeyCode, isDown);
                                    }
                                }
                            }
                            if (AxesSignificantlyChanged(nextAxes, prev.axes))
                            {
                                sendAxes = true;
                            }
                            prev.buttons = curButtons;
                            prev.axes = nextAxes;
                        }
                        else
                        {
                            prev.buttons = 0;
                            prev.axes = {};
                            prev.axes.controllerId = static_cast<uint8_t>(s);
                        }
                    }
                }

                if (targetWin != 0)
                {
                    if (m_onButton)
                    {
                        for (const auto& [kc, down] : btnEvents)
                        {
                            m_onButton(targetWin, static_cast<uint8_t>(s), kc, down);
                            ++m_dispatchedButtons;
                        }
                    }
                    if (sendAxes && m_onAxes)
                    {
                        m_onAxes(targetWin, nextAxes);
                        ++m_dispatchedMotions;
                    }
                }
            }
        }

        const auto now = std::chrono::steady_clock::now();
        if (now - lastDiProbe >= std::chrono::seconds(5))
        {
            ProbeDirectInputDevices();
            lastDiProbe = now;
        }

        // Low-overhead polling: 8 ms (~120 Hz) when a controller is active, 250 ms when idle
        std::this_thread::sleep_for(
            anyConnected && targetWin != 0
                ? std::chrono::milliseconds(8)
                : std::chrono::milliseconds(250));
    }

    if (hXInput)
    {
        ::FreeLibrary(hXInput);
    }
}

JsonObject GamepadMonitor::StatusJson() const
{
    JsonObject out;
    JsonArray controllers;
    uint32_t connectedCount = 0;
    {
        std::lock_guard lock(m_stateMutex);
        out.SetNamedValue(L"xinputAvailable", JsonValue::CreateBooleanValue(m_xinputAvailable));
        out.SetNamedValue(L"xinputModule", JsonValue::CreateStringValue(winrt::to_hstring(m_xinputModule)));
        out.SetNamedValue(L"directInputAvailable", JsonValue::CreateBooleanValue(m_directInputAvailable));
        for (uint32_t s = 0; s < 4; ++s)
        {
            if (m_xinputSlots[s].connected)
            {
                ++connectedCount;
                JsonObject c;
                c.SetNamedValue(L"slot", JsonValue::CreateNumberValue(s));
                c.SetNamedValue(L"backend", JsonValue::CreateStringValue(L"xinput"));
                c.SetNamedValue(
                    L"name",
                    JsonValue::CreateStringValue(winrt::to_hstring("XInput Controller #" + std::to_string(s))));
                c.SetNamedValue(L"connected", JsonValue::CreateBooleanValue(true));
                controllers.Append(c);
            }
        }
        for (const auto& di : m_directInputControllers)
        {
            ++connectedCount;
            JsonObject c;
            c.SetNamedValue(L"slot", JsonValue::CreateNumberValue(di.slot));
            c.SetNamedValue(L"backend", JsonValue::CreateStringValue(L"directinput"));
            c.SetNamedValue(L"name", JsonValue::CreateStringValue(winrt::to_hstring(di.name)));
            c.SetNamedValue(L"connected", JsonValue::CreateBooleanValue(di.connected));
            controllers.Append(c);
        }
    }
    out.SetNamedValue(L"connectedCount", JsonValue::CreateNumberValue(connectedCount));
    out.SetNamedValue(L"controllers", controllers);
    out.SetNamedValue(
        L"focusedWindowId",
        JsonValue::CreateNumberValue(m_focusedWindow.load(std::memory_order_acquire)));
    out.SetNamedValue(
        L"dispatchedButtons",
        JsonValue::CreateNumberValue(static_cast<double>(m_dispatchedButtons.load(std::memory_order_acquire))));
    out.SetNamedValue(
        L"dispatchedMotions",
        JsonValue::CreateNumberValue(static_cast<double>(m_dispatchedMotions.load(std::memory_order_acquire))));
    return out;
}

int32_t GamepadMonitor::ParseButtonNameToKeyCode(std::string_view name)
{
    std::string lower;
    lower.reserve(name.size());
    for (char c : name)
    {
        lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    if (lower == "a" || lower == "button_a") return kKeyButtonA;
    if (lower == "b" || lower == "button_b") return kKeyButtonB;
    if (lower == "x" || lower == "button_x") return kKeyButtonX;
    if (lower == "y" || lower == "button_y") return kKeyButtonY;
    if (lower == "l1" || lower == "lb" || lower == "button_l1") return kKeyButtonL1;
    if (lower == "r1" || lower == "rb" || lower == "button_r1") return kKeyButtonR1;
    if (lower == "l2" || lower == "lt" || lower == "button_l2") return kKeyButtonL2;
    if (lower == "r2" || lower == "rt" || lower == "button_r2") return kKeyButtonR2;
    if (lower == "thumbl" || lower == "l3" || lower == "button_thumbl") return kKeyButtonThumbL;
    if (lower == "thumbr" || lower == "r3" || lower == "button_thumbr") return kKeyButtonThumbR;
    if (lower == "start" || lower == "menu" || lower == "button_start") return kKeyButtonStart;
    if (lower == "select" || lower == "back" || lower == "view" || lower == "button_select") return kKeyButtonSelect;
    if (lower == "mode" || lower == "guide" || lower == "button_mode") return kKeyButtonMode;
    if (lower == "dpad_up" || lower == "up") return kKeyDpadUp;
    if (lower == "dpad_down" || lower == "down") return kKeyDpadDown;
    if (lower == "dpad_left" || lower == "left") return kKeyDpadLeft;
    if (lower == "dpad_right" || lower == "right") return kKeyDpadRight;
    return 0;
}
