#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#ifdef GetCurrentTime
#undef GetCurrentTime
#endif
#include <d3d11_4.h>
#include <dxgi1_6.h>

#include <winrt/base.h>
#include <winrt/Microsoft.UI.Dispatching.h>
#include <winrt/Microsoft.UI.Xaml.Controls.h>

#include "TextUtil.h"

struct PerformanceCounters
{
    std::atomic<uint64_t> framesReceived{};
    std::atomic<uint64_t> framesPresented{};
    std::atomic<uint64_t> framesDropped{};
    std::atomic<uint64_t> renderPathCpuCopyBytes{};
    std::atomic<uint64_t> screenshotNonBlack{};
    std::atomic<uint64_t> screenshotTotalPixels{};
    std::atomic<uint32_t> currentWidth{};
    std::atomic<uint32_t> currentHeight{};
    std::atomic<uint32_t> currentGeneration{};
    std::atomic<bool> benchActive{};
    std::atomic<uint64_t> benchPresented{};
    std::atomic<uint64_t> benchDropped{};
    std::mutex latencyMutex;
    std::vector<double> handoffLatencyMs;
    std::vector<uint64_t> presentTimestampsUs;

    void BeginBenchmark()
    {
        std::lock_guard lock(latencyMutex);
        handoffLatencyMs.clear();
        presentTimestampsUs.clear();
        benchPresented.store(0, std::memory_order_release);
        benchDropped.store(0, std::memory_order_release);
        benchActive.store(true, std::memory_order_release);
    }

    double ComputeBenchFps(double fallbackDurationSec)
    {
        std::lock_guard lock(latencyMutex);
        if (presentTimestampsUs.size() >= 2)
        {
            const double spanSec =
                static_cast<double>(presentTimestampsUs.back() - presentTimestampsUs.front()) / 1e6;
            if (spanSec > 0.2)
            {
                return static_cast<double>(presentTimestampsUs.size() - 1) / spanSec;
            }
        }
        return fallbackDurationSec > 0.0
            ? static_cast<double>(benchPresented.load(std::memory_order_relaxed)) / fallbackDurationSec
            : 0.0;
    }

    std::pair<double, double> ComputeLatencyP50P95()
    {
        std::vector<double> copy;
        {
            std::lock_guard lock(latencyMutex);
            copy = handoffLatencyMs;
        }
        std::erase_if(copy, [](double v) { return !std::isfinite(v) || v < 0.0; });
        if (copy.empty())
        {
            return {0.0, 0.0};
        }
        std::sort(copy.begin(), copy.end());
        const double p50 = copy[copy.size() / 2];
        const double p95 = copy[std::min(copy.size() - 1, (copy.size() - 1) * 95 / 100)];
        return {p50, p95};
    }
};

struct HostOutputSize
{
    uint32_t width{};
    uint32_t height{};
};

HostOutputSize GetHostOutputSize(HWND hwnd, bool log = true);
uint32_t QueryWindowAndroidDpi(HWND hwnd);
uint32_t QueryMonitorMaxRefreshHz(HWND hwnd);
double QueryDwmRefreshHz();
bool IsMediaFoundationCodecLoaded();
double QueryProcessWorkingSetMB();

struct SharedSurfaceSet
{
    static constexpr uint32_t kSlotCount = 3;
    uint32_t generation = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t producerPid = 0;
    std::array<winrt::com_ptr<ID3D11Texture2D>, kSlotCount> slots;
    winrt::com_ptr<ID3D11Fence> vkDoneFence;
    winrt::com_ptr<ID3D11Fence> d3dDoneFence;
};

class ZeroCopyHub;

/** Per-window WinUI 3 SwapChainPanel presenter receiving zero-copy GPU frames for one scanoutId. */
class ZeroCopyWindowSurface
{
public:
    ZeroCopyWindowSurface(
        ZeroCopyHub& hub,
        uint32_t scanoutId,
        winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel,
        winrt::Microsoft::UI::Dispatching::DispatcherQueue const& dispatcher,
        uint32_t initialWidth,
        uint32_t initialHeight,
        PerformanceCounters& counters,
        std::filesystem::path screenshotPath,
        uint32_t screenshotDelaySeconds);
    ~ZeroCopyWindowSurface();

    void UpdateCompositionScale();
    void RunCompositionScaleTest();
    void RecreateSwapChain();
    void ArmScreenshot(uint32_t delaySeconds);
    bool WaitForFirstFrame(std::chrono::seconds timeout);
    bool WaitForSize(uint32_t width, uint32_t height, std::chrono::seconds timeout);
    bool WaitForFramesAfter(uint64_t baseline, std::chrono::seconds timeout);
    bool WaitForScreenshot(std::chrono::seconds timeout);
    bool ScreenshotSaved() const noexcept { return m_screenshotSaved.load(std::memory_order_acquire); }
    void RequestScreenshot(std::filesystem::path path);
    void Stop();

    // Called by ZeroCopyHub pipe thread:
    void AttachSurface(std::shared_ptr<SharedSurfaceSet> surface);
    void EnqueueFrame(uint32_t generation, uint32_t slotIndex, uint64_t frameSeq, uint64_t hostQpcUs);

private:
    struct PendingFrame
    {
        uint32_t generation = 0;
        uint32_t slotIndex = 0;
        uint64_t frameSeq = 0;
        uint64_t hostQpcUs = 0;
    };

    ZeroCopyHub& m_hub;
    uint32_t m_scanoutId{};
    winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel m_panel;
    winrt::Microsoft::UI::Dispatching::DispatcherQueue m_dispatcher;
    PerformanceCounters& m_counters;

    std::mutex m_swapMutex;
    winrt::com_ptr<IDXGISwapChain2> m_swapChain;
    HANDLE m_frameWaitable = nullptr;
    std::atomic<uint32_t> m_swapW{0};
    std::atomic<uint32_t> m_swapH{0};
    std::atomic<double> m_panelDipW{0.0};
    std::atomic<double> m_panelDipH{0.0};

    std::mutex m_surfMutex;
    std::shared_ptr<SharedSurfaceSet> m_surface;

    std::mutex m_d3dSigMutex;
    uint32_t m_d3dSigGen = 0;
    uint64_t m_d3dSigVal = 0;

    std::mutex m_frameMutex;
    std::condition_variable m_frameCv;
    bool m_hasPending = false;
    PendingFrame m_pending{};

    std::mutex m_screenshotMutex;
    std::filesystem::path m_screenshotPath;
    std::chrono::steady_clock::time_point m_screenshotNotBefore;
    std::atomic<bool> m_screenshotArmed{false};
    std::atomic<bool> m_screenshotSaved{false};
    uint32_t m_lastPresentedGen = 0;
    uint32_t m_lastPresentedSlot = 0;
    uint64_t m_lastPresentedSeq = 0;

    std::atomic<bool> m_stop{false};
    std::thread m_presentThread;

    void CreateAndBindSwapChainLocked(uint32_t width, uint32_t height);
    void SetSwapChainTransformLocked(float scaleX, float scaleY);
    void SignalD3dDoneMonotonic(const std::shared_ptr<SharedSurfaceSet>& surf, uint64_t val);
    void PresentLoop();
};

/**
 * Process-wide D3D11.4 + Named Pipe server hosting cross-process zero-copy shared GPU textures
 * and timeline fences for all active scanoutId channels (displayId=0 suppressed with 0 VRAM).
 * Supports multi-GPU AdapterLuid alignment via WsaZcAttachReqV2 ("WSA4") and IDXGIFactory4::EnumAdapterByLuid.
 */
class ZeroCopyHub
{
public:
    explicit ZeroCopyHub(std::wstring pipePath);
    ~ZeroCopyHub();

    void Start();
    void Stop();

    std::shared_ptr<ZeroCopyWindowSurface> RegisterWindow(
        uint32_t scanoutId,
        winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel,
        winrt::Microsoft::UI::Dispatching::DispatcherQueue const& dispatcher,
        uint32_t initialWidth,
        uint32_t initialHeight,
        PerformanceCounters& counters,
        std::filesystem::path screenshotPath,
        uint32_t screenshotDelaySeconds);

    void UnregisterWindow(uint32_t scanoutId);

    ID3D11Device5* Device() const noexcept { return m_device.get(); }
    ID3D11DeviceContext4* Context() const noexcept { return m_context.get(); }
    IDXGIFactory2* Factory() const noexcept { return m_factory.get(); }
    std::mutex& D3dContextMutex() noexcept { return m_d3dContextMutex; }

    HRESULT DeviceRemovedReason() const noexcept;
    double QueryLocalVramUsageMB() const noexcept;
    std::string AdapterDescription() const;
    LUID AdapterLuid() const noexcept;
    bool LuidMatched() const noexcept { return m_luidMatched.load(std::memory_order_acquire); }

private:
    std::wstring m_pipePath;
    winrt::com_ptr<ID3D11Device5> m_device;
    winrt::com_ptr<ID3D11DeviceContext4> m_context;
    winrt::com_ptr<IDXGIFactory2> m_factory;
    winrt::com_ptr<IDXGIAdapter3> m_adapter3;
    LUID m_adapterLuid{};
    std::string m_adapterDesc;
    std::atomic<bool> m_luidMatched{false};
    std::atomic<bool> m_luidLogged{false};
    mutable std::mutex m_d3dContextMutex;

    std::mutex m_channelsMutex;
    std::condition_variable m_channelsCv;
    std::unordered_map<uint32_t, std::shared_ptr<ZeroCopyWindowSurface>> m_channels;
    std::atomic<uint32_t> m_nextGen{1};

    std::atomic<bool> m_stop{false};
    std::atomic<HANDLE> m_activePipe{INVALID_HANDLE_VALUE};
    std::thread m_pipeThread;

    void CreateD3dDeviceLocked(std::optional<LUID> targetLuid);
    bool EnsureAdapterLuid(uint32_t luidLow, int32_t luidHigh, uint32_t luidValid);
    void PipeLoop();
    bool HandleAttach(
        HANDLE pipe,
        uint32_t displayId,
        uint32_t producerPid,
        uint32_t width,
        uint32_t height,
        uint32_t slotCount,
        uint32_t adapterLuidLow,
        int32_t adapterLuidHigh,
        uint32_t adapterLuidValid);
};
