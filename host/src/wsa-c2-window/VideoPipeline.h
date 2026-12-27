#pragma once

#include "CliOptions.h"
#include "Protocol.h"

struct StreamMetadata
{
    std::string codec;
    uint32_t width{};
    uint32_t height{};
    uint32_t densityDpi{};
    uint32_t fps{};
    uint64_t displayId{};
    uint32_t geometryVersion{};
    uint64_t guestMonotonicUs{};
    int64_t hostMonotonicUsOffset{};
};

struct VideoFrame
{
    uint64_t presentationTimeUs{};
    uint32_t codecFlags{};
    uint32_t geometryVersion{};
    uint64_t receivedAt{};
    std::vector<uint8_t> bytes;
};

struct PerformanceCounters
{
    std::atomic<uint64_t> framesReceived{};
    std::atomic<uint64_t> framesDecoded{};
    std::atomic<uint64_t> framesPresented{};
    std::atomic<uint64_t> framesDropped{};
    std::atomic<bool> hardwareDecode{};
    std::mutex latencyMutex;
    std::vector<double> endToEndLatencyMs;
    std::vector<double> decodePresentLatencyMs;
    std::vector<uint64_t> receiveTimestampUs;
    std::vector<uint64_t> decodeStartTimestampUs;
    std::vector<uint64_t> presentTimestampUs;
    std::vector<uint64_t> presentationTimeUs;
};

struct HostOutputSize
{
    uint32_t width{};
    uint32_t height{};
};

HostOutputSize GetHostOutputSize(HWND hwnd, bool log = true);

class D3DRenderer
{
public:
    D3DRenderer(
        winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel,
        uint32_t sourceWidth,
        uint32_t sourceHeight,
        uint32_t outputWidth,
        uint32_t outputHeight);
    ~D3DRenderer();

    ID3D11Device* Device() const noexcept { return m_device.get(); }
    ID3D11DeviceContext* Context() const noexcept { return m_context.get(); }
    ID3D11VideoDevice* VideoDevice() const noexcept { return m_videoDevice.get(); }
    ID3D11VideoContext* VideoContext() const noexcept { return m_videoContext.get(); }
    bool Present(
        ID3D11Texture2D* texture,
        uint32_t subresource,
        const std::filesystem::path& screenshotPath);
    void UpdateCompositionScale();
    void RunCompositionScaleTest();
    void Resize(
        uint32_t sourceWidth,
        uint32_t sourceHeight,
        uint32_t outputWidth,
        uint32_t outputHeight);

private:
    winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel m_panel;
    uint32_t m_sourceWidth{};
    uint32_t m_sourceHeight{};
    uint32_t m_outputWidth{};
    uint32_t m_outputHeight{};
    winrt::com_ptr<ID3D11Device> m_device;
    winrt::com_ptr<ID3D11DeviceContext> m_context;
    winrt::com_ptr<ID3D11VideoDevice> m_videoDevice;
    winrt::com_ptr<ID3D11VideoContext> m_videoContext;
    winrt::com_ptr<ID3D11VideoProcessor> m_videoProcessor;
    winrt::com_ptr<ID3D11VideoProcessorEnumerator> m_videoEnumerator;
    winrt::com_ptr<IDXGIFactory2> m_factory;
    winrt::com_ptr<IDXGISwapChain1> m_swapChain;

    void CreateDevice();
    void CreateSwapChain();
    void SetSwapChainTransform();
    void SetSwapChainTransform(float scaleX, float scaleY);
    void CreateVideoProcessor();
};

class HardwareDecoder
{
public:
    HardwareDecoder(
        D3DRenderer& renderer,
        const StreamMetadata& metadata,
        std::filesystem::path screenshotPath,
        uint32_t screenshotDelaySeconds,
        std::atomic<bool>& stopping);
    ~HardwareDecoder();
    void Cancel();
    void DecodeAndPresent(const VideoFrame& frame, PerformanceCounters& counters, int64_t hostGuestOffsetUs);

private:
    D3DRenderer& m_renderer;
    StreamMetadata m_metadata;
    winrt::com_ptr<IMFDXGIDeviceManager> m_dxgiManager;
    winrt::com_ptr<IMFTransform> m_transform;
    winrt::com_ptr<IMFMediaEventGenerator> m_events;
    winrt::com_ptr<ID3D11Texture2D> m_outputTexture;
    winrt::com_ptr<IMFMediaBuffer> m_outputBuffer;
    winrt::com_ptr<IMFSample> m_outputSample;
    std::filesystem::path m_screenshotPath;
    uint32_t m_screenshotDelaySeconds{};
    std::chrono::steady_clock::time_point m_screenshotNotBefore;
    std::atomic<bool>& m_stopping;
    uint32_t m_presentedFrames{};
    bool m_firstScreenshotSaved{};
    UINT m_dxgiToken = 0;
    bool m_async = false;
    bool m_providesSamples = false;
    int m_debugInputCount = 0;
    int m_debugOutputCount = 0;

    void CreateDecoder();
    void CreateOutputSample();
    int ProcessPendingOutputs(
        const VideoFrame& frame,
        PerformanceCounters& counters,
        int64_t hostGuestOffsetUs,
        uint64_t decodeStartedQpc);
};

class VideoPipeline
{
public:
    VideoPipeline(
        const CliOptions& options,
        std::string sessionId,
        uint32_t windowId,
        uint32_t expectedGeometryVersion,
        winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel const& panel,
        uint32_t outputWidth,
        uint32_t outputHeight,
        PerformanceCounters& counters);
    ~VideoPipeline();

    StreamMetadata Start();
    bool WaitForFirstFrame(std::chrono::seconds timeout);
    bool WaitForStreamHealth(std::chrono::seconds duration);
    void BeginBenchmark();
    bool WaitForFrames(std::chrono::seconds duration);
    bool ScreenshotSaved() const noexcept;
    void UpdateCompositionScale();
    void RunCompositionScaleTest();
    void Stop();

private:
    static constexpr size_t kFrameQueueLimit = 16;
    CliOptions m_options;
    std::string m_sessionId;
    uint32_t m_windowId{};
    uint32_t m_expectedGeometryVersion{};
    uint32_t m_outputWidth{};
    uint32_t m_outputHeight{};
    uint64_t m_presentedAtStart{};
    winrt::Microsoft::UI::Xaml::Controls::SwapChainPanel m_panel;
    PerformanceCounters& m_counters;
    std::atomic<bool> m_stopping{};
    std::atomic<bool> m_stopped{};
    std::atomic<bool> m_ready{};
    std::mutex m_queueMutex;
    std::condition_variable m_queueCondition;
    std::deque<VideoFrame> m_queue;
    StreamMetadata m_metadata;
    std::unique_ptr<D3DRenderer> m_renderer;
    std::unique_ptr<HardwareDecoder> m_decoder;
    std::mutex m_networkStreamMutex;
    std::unique_ptr<HyperVStream> m_networkStream;
    std::thread m_networkThread;
    std::thread m_decodeThread;
};
