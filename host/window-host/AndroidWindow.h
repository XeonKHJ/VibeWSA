#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

#include "../core/ZeroCopyCore.h"

struct WindowHostApp;

struct WindowConfig
{
    std::string packageName;
    std::string activity;
    std::map<std::string, std::string> stringExtras;
    std::filesystem::path screenshotPath;
    uint32_t screenshotDelaySeconds = 0;
    uint32_t width = 720;
    uint32_t height = 1080;
    uint32_t densityDpi = 320;
    uint32_t fps = 60;
    bool autoDensity = false;
    bool autoFps = false;
    bool useModePreset = false;
    std::string windowMode = "tablet";
    std::wstring title;
};

struct ActiveTouchContact
{
    uint32_t pointerId{};
    uint16_t androidId{};
    uint8_t toolCode{1};  // 1=finger, 2=stylus, 3=mouse, 4=eraser
    std::wstring toolType{L"finger"};
    double x{};
    double y{};
    float pressure{1.0f};
    float touchMajor{};
    float touchMinor{};
    float orientation{};
    float tilt{};
};

/**
 * Owns ONE native WinUI 3 top-level window presenting one Android hardware display via
 * ZeroCopyWindowSurface, with independent PMv2 DPI, debounced resize, keyboard/pointer/wheel,
 * native multi-touch/stylus pen (Protocol v1.7), Back key, and Windows TSF IME handling.
 */
struct AndroidWindow : std::enable_shared_from_this<AndroidWindow>
{
    WindowHostApp* app{};
    uint32_t windowId{};
    WindowConfig config;

    winrt::Microsoft::UI::Xaml::Window window{nullptr};
    winrt::Microsoft::UI::Windowing::AppWindow appWindow{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::Grid root{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel panel{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBox imeBox{nullptr};
    winrt::Microsoft::UI::Xaml::Controls::TextBlock statistics{nullptr};
    winrt::Microsoft::UI::Dispatching::DispatcherQueue dispatcher{nullptr};
    HWND hwnd{};

    uint32_t baseAndroidDpi = 320;
    mutable int32_t cachedBorderWidth = 0;
    mutable int32_t cachedBorderHeight = 0;
    std::mutex geometryMutex;
    winrt::Windows::Graphics::RectInt32 savedOuterRect{};
    bool haveSavedOuterRect{};
    bool imeComposing{};
    bool clearingImeBox{};
    uint64_t imeFlushGen{};
    std::wstring lastImeCompositionText;
    winrt::Microsoft::UI::Dispatching::DispatcherQueueTimer imeFlushTimer{nullptr};
    bool pointerDown{};
    std::vector<ActiveTouchContact> touchContacts;
    std::wstring activeTouchSource{L"touchscreen"};
    uint16_t nextTouchAndroidId{};
    std::unordered_map<uint32_t, uint32_t> pressedKeyCodes;

    PerformanceCounters counters;
    std::shared_ptr<ZeroCopyWindowSurface> surface;

    std::atomic<uint32_t> scanoutId{0};
    std::atomic<uint64_t> displayId{0};
    std::atomic<uint32_t> width{0};
    std::atomic<uint32_t> height{0};
    std::atomic<uint32_t> densityDpi{0};
    std::atomic<uint32_t> geometryVersion{1};
    std::atomic<uint64_t> queuedGeometryKey{0};
    std::atomic<uint64_t> geometryRequestToken{0};
    std::atomic<bool> remoteOpen{false};
    std::atomic<bool> surfaceReady{false};
    std::atomic<bool> geometryEventsArmed{false};
    std::atomic<bool> geometryTransition{false};
    std::atomic<bool> geometryPending{false};
    std::atomic<bool> closed{false};
    std::atomic<bool> focused{false};

    // Acceptance metrics populated by AcceptanceSuite
    double benchmarkFps{};
    double benchmarkDropRate{};
    double benchmarkP50Ms{};
    double benchmarkP95Ms{};

    AndroidWindow(WindowHostApp* owner, uint32_t id, WindowConfig cfg);

    void Initialize(std::optional<winrt::Windows::Graphics::PointInt32> initialPosition);
    void ConfigureEvents();
    void RequestGeometry();
    HostOutputSize ComputeModePresetPixels(std::string_view mode, uint32_t targetAndroidDpi) const;
    void ResizeClient(uint32_t targetWidth, uint32_t targetHeight);
    void SaveOuterRect();
    void Maximize();
    void EnterFullScreen();
    void Restore();
    void Minimize();
    void CloseFromUi();
    void FocusImeBox();
    void ResetInputState();
    void UpdateStatusText(const std::string& text);

    void SendPointer(
        winrt::Windows::Foundation::IInspectable const& sender,
        winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args,
        winrt::hstring phase);
    void HandleTouchPointer(
        winrt::Windows::Foundation::IInspectable const& sender,
        winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args,
        winrt::hstring phase);
    void CancelActiveTouches();
    void SendTouchSnapshot(winrt::hstring action, uint32_t actionIndex, bool coalescableMove);
    void SendScroll(
        winrt::Windows::Foundation::IInspectable const& sender,
        winrt::Microsoft::UI::Xaml::Input::PointerRoutedEventArgs const& args);
    void SendBackKey();
    void ResetImeCompositionState(bool clearUncommittedText);
    void ScheduleImeFlush(bool afterCompositionEnd);
    void FlushImeBox();
    void SendText(winrt::hstring const& text);
    void SendKey(winrt::Windows::System::VirtualKey key, bool down, uint32_t repeat);
};

uint32_t AndroidKeyCodeFromVirtualKey(winrt::Windows::System::VirtualKey key);
bool IsControlOrShortcutVirtualKey(winrt::Windows::System::VirtualKey key);
