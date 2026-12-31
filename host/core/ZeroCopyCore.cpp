#include "ZeroCopyCore.h"

#include <dwmapi.h>
#include <psapi.h>
#include <shellscalingapi.h>
#include <wincodec.h>
#include <microsoft.ui.xaml.media.dxinterop.h>

#include <future>
#include <iomanip>
#include <iostream>
#include <stdexcept>

using namespace winrt;
using namespace Microsoft::UI::Dispatching;
using namespace Microsoft::UI::Xaml::Controls;

namespace
{
constexpr uint32_t kWsaZcMagicAttachReqV1 = 0x57534131u;  // "WSA1" (legacy, no LUID)
constexpr uint32_t kWsaZcMagicAttachResp = 0x57534132u;   // "WSA2"
constexpr uint32_t kWsaZcMagicFrameReady = 0x57534133u;   // "WSA3"
constexpr uint32_t kWsaZcMagicAttachReqV2 = 0x57534134u;  // "WSA4" (carries Vulkan GPU LUID)

#pragma pack(push, 1)
struct WsaZcAttachReqV1
{
    uint32_t magic;
    uint32_t displayId;
    uint32_t producerPid;
    uint32_t width;
    uint32_t height;
    uint32_t vkFormat;
    uint32_t slotCount;
};

struct WsaZcAttachReqV2
{
    uint32_t magic;
    uint32_t displayId;
    uint32_t producerPid;
    uint32_t width;
    uint32_t height;
    uint32_t vkFormat;
    uint32_t slotCount;
    uint32_t adapterLuidLow;
    int32_t adapterLuidHigh;
    uint32_t adapterLuidValid;
};

struct WsaZcAttachResp
{
    uint32_t magic;
    uint32_t displayId;
    uint32_t generation;
    uint32_t width;
    uint32_t height;
    uint32_t slotCount;
    uint64_t texHandles[3];
    uint64_t vkDoneFenceHandle;
    uint64_t d3dDoneFenceHandle;
};

struct WsaZcFrameReady
{
    uint32_t magic;
    uint32_t displayId;
    uint32_t generation;
    uint32_t slotIndex;
    uint64_t frameSeq;
    uint64_t hostQpcUs;
};
#pragma pack(pop)

static_assert(sizeof(WsaZcAttachReqV1) == 28, "WsaZcAttachReqV1 must be 28 bytes");
static_assert(sizeof(WsaZcAttachReqV2) == 40, "WsaZcAttachReqV2 must be 40 bytes");

bool ReadAllPipe(HANDLE h, void* data, size_t len)
{
    auto* p = static_cast<uint8_t*>(data);
    size_t got = 0;
    while (got < len)
    {
        DWORD chunk = 0;
        if (!::ReadFile(h, p + got, static_cast<DWORD>(len - got), &chunk, nullptr) || chunk == 0)
        {
            return false;
        }
        got += chunk;
    }
    return true;
}

bool WriteAllPipe(HANDLE h, const void* data, size_t len)
{
    const auto* p = static_cast<const uint8_t*>(data);
    size_t sent = 0;
    while (sent < len)
    {
        DWORD chunk = 0;
        if (!::WriteFile(h, p + sent, static_cast<DWORD>(len - sent), &chunk, nullptr) || chunk == 0)
        {
            return false;
        }
        sent += chunk;
    }
    return true;
}

// Explicit acceptance screenshot capture (NEVER invoked on the steady-state render path).
uint64_t SaveTexturePngAndCountNonBlack(
    ID3D11Device* dev,
    ID3D11DeviceContext* ctx,
    ID3D11Texture2D* tex,
    const std::filesystem::path& path,
    uint64_t& totalPixelsOut)
{
    D3D11_TEXTURE2D_DESC desc{};
    tex->GetDesc(&desc);
    D3D11_TEXTURE2D_DESC st = desc;
    st.Usage = D3D11_USAGE_STAGING;
    st.BindFlags = 0;
    st.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    st.MiscFlags = 0;
    com_ptr<ID3D11Texture2D> staging;
    check_hresult(dev->CreateTexture2D(&st, nullptr, staging.put()));
    ctx->CopyResource(staging.get(), tex);
    ctx->Flush();

    D3D11_MAPPED_SUBRESOURCE mapped{};
    check_hresult(ctx->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped));
    uint64_t nonBlack = 0;
    for (UINT y = 0; y < st.Height; ++y)
    {
        const auto* row = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
        for (UINT x = 0; x < st.Width; ++x)
        {
            if (row[x * 4 + 0] > 8 || row[x * 4 + 1] > 8 || row[x * 4 + 2] > 8)
            {
                ++nonBlack;
            }
        }
    }
    totalPixelsOut = static_cast<uint64_t>(st.Width) * st.Height;

    if (!path.parent_path().empty())
    {
        std::filesystem::create_directories(path.parent_path());
    }
    com_ptr<IWICImagingFactory> factory;
    check_hresult(::CoCreateInstance(
        CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.put())));
    com_ptr<IWICStream> stream;
    check_hresult(factory->CreateStream(stream.put()));
    check_hresult(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE));
    com_ptr<IWICBitmapEncoder> encoder;
    check_hresult(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()));
    check_hresult(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    com_ptr<IWICBitmapFrameEncode> frame;
    com_ptr<IPropertyBag2> props;
    check_hresult(encoder->CreateNewFrame(frame.put(), props.put()));
    check_hresult(frame->Initialize(props.get()));
    check_hresult(frame->SetSize(st.Width, st.Height));
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    check_hresult(frame->SetPixelFormat(&fmt));
    check_hresult(frame->WritePixels(
        st.Height, mapped.RowPitch, mapped.RowPitch * st.Height, static_cast<BYTE*>(mapped.pData)));
    check_hresult(frame->Commit());
    check_hresult(encoder->Commit());
    ctx->Unmap(staging.get(), 0);
    return nonBlack;
}
}  // namespace

HostOutputSize GetHostOutputSize(HWND hwnd, bool log)
{
    RECT client{};
    if (!::GetClientRect(hwnd, &client))
    {
        check_hresult(HRESULT_FROM_WIN32(::GetLastError()));
    }
    const auto monitor = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    UINT monitorDpiX = USER_DEFAULT_SCREEN_DPI;
    UINT monitorDpiY = USER_DEFAULT_SCREEN_DPI;
    if (monitor)
    {
        check_hresult(::GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &monitorDpiX, &monitorDpiY));
    }
    const auto awareness = ::GetAwarenessFromDpiAwarenessContext(::GetThreadDpiAwarenessContext());
    const double scaleX =
        awareness == DPI_AWARENESS_PER_MONITOR_AWARE
            ? 1.0
            : static_cast<double>(monitorDpiX) / USER_DEFAULT_SCREEN_DPI;
    const double scaleY =
        awareness == DPI_AWARENESS_PER_MONITOR_AWARE
            ? 1.0
            : static_cast<double>(monitorDpiY) / USER_DEFAULT_SCREEN_DPI;
    const auto logicalWidth = static_cast<uint32_t>(std::max<LONG>(client.right - client.left, 1));
    const auto logicalHeight = static_cast<uint32_t>(std::max<LONG>(client.bottom - client.top, 1));
    const HostOutputSize output{
        .width = std::max(1u, static_cast<uint32_t>(std::lround(logicalWidth * scaleX))),
        .height = std::max(1u, static_cast<uint32_t>(std::lround(logicalHeight * scaleY)))};
    if (log)
    {
        std::cout << "host_output client_logical=" << logicalWidth << "x" << logicalHeight
                  << " monitor_dpi=" << monitorDpiX << "x" << monitorDpiY
                  << " awareness=" << static_cast<int>(awareness)
                  << " physical=" << output.width << "x" << output.height << '\n';
    }
    return output;
}

uint32_t QueryWindowAndroidDpi(HWND hwnd)
{
    UINT dpi = hwnd ? ::GetDpiForWindow(hwnd) : 0;
    if (dpi == 0 && hwnd)
    {
        const auto monitor = ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        UINT dpiX = USER_DEFAULT_SCREEN_DPI;
        UINT dpiY = USER_DEFAULT_SCREEN_DPI;
        if (monitor && SUCCEEDED(::GetDpiForMonitor(monitor, MDT_EFFECTIVE_DPI, &dpiX, &dpiY)))
        {
            dpi = dpiX;
        }
    }
    if (dpi == 0)
    {
        dpi = USER_DEFAULT_SCREEN_DPI;
    }
    return std::clamp<uint32_t>(
        static_cast<uint32_t>(std::lround(static_cast<double>(dpi) * 160.0 / 96.0)),
        120u,
        640u);
}

uint32_t QueryMonitorMaxRefreshHz(HWND hwnd)
{
    const HMONITOR monitor = hwnd
        ? ::MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST)
        : ::MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    if (monitor)
    {
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (::GetMonitorInfoW(monitor, &mi))
        {
            DEVMODEW cur{};
            cur.dmSize = sizeof(cur);
            if (::EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &cur))
            {
                uint32_t bestHz = cur.dmDisplayFrequency;
                DEVMODEW mode{};
                mode.dmSize = sizeof(mode);
                for (DWORD idx = 0; ::EnumDisplaySettingsW(mi.szDevice, idx, &mode); ++idx)
                {
                    if (mode.dmPelsWidth == cur.dmPelsWidth
                        && mode.dmPelsHeight == cur.dmPelsHeight
                        && mode.dmBitsPerPel == cur.dmBitsPerPel
                        && mode.dmDisplayFrequency > bestHz
                        && mode.dmDisplayFrequency <= 240)
                    {
                        bestHz = mode.dmDisplayFrequency;
                    }
                }
                if (bestHz >= 60 && bestHz <= 240)
                {
                    return bestHz;
                }
            }
        }
    }
    const double dwmHz = QueryDwmRefreshHz();
    if (dwmHz >= 55.0 && dwmHz <= 245.0)
    {
        return static_cast<uint32_t>(std::lround(dwmHz));
    }
    return 60u;
}

double QueryDwmRefreshHz()
{
    DWM_TIMING_INFO ti{};
    ti.cbSize = sizeof(ti);
    if (SUCCEEDED(::DwmGetCompositionTimingInfo(nullptr, &ti)) && ti.rateRefresh.uiDenominator > 0)
    {
        return static_cast<double>(ti.rateRefresh.uiNumerator)
            / static_cast<double>(ti.rateRefresh.uiDenominator);
    }
    return 0.0;
}

bool IsMediaFoundationCodecLoaded()
{
    return ::GetModuleHandleW(L"mfplat.dll") != nullptr
        || ::GetModuleHandleW(L"mfcore.dll") != nullptr
        || ::GetModuleHandleW(L"msmpeg2vdec.dll") != nullptr;
}

double QueryProcessWorkingSetMB()
{
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (::GetProcessMemoryInfo(
            ::GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc)))
    {
        return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    }
    return 0.0;
}

ZeroCopyWindowSurface::ZeroCopyWindowSurface(
    ZeroCopyHub& hub,
    uint32_t scanoutId,
    SwapChainPanel const& panel,
    DispatcherQueue const& dispatcher,
    uint32_t initialWidth,
    uint32_t initialHeight,
    PerformanceCounters& counters,
    std::filesystem::path screenshotPath,
    uint32_t screenshotDelaySeconds)
    : m_hub(hub),
      m_scanoutId(scanoutId),
      m_panel(panel),
      m_dispatcher(dispatcher),
      m_counters(counters),
      m_swapW(std::max(initialWidth, 64u)),
      m_swapH(std::max(initialHeight, 64u)),
      m_screenshotPath(std::move(screenshotPath)),
      m_screenshotNotBefore(
          std::chrono::steady_clock::now() + std::chrono::seconds(screenshotDelaySeconds))
{
    {
        std::lock_guard swapLk(m_swapMutex);
        std::lock_guard d3dLk(m_hub.D3dContextMutex());
        CreateAndBindSwapChainLocked(
            m_swapW.load(std::memory_order_relaxed),
            m_swapH.load(std::memory_order_relaxed));
    }
    UpdateCompositionScale();
    m_presentThread = std::thread([this] { PresentLoop(); });
}

ZeroCopyWindowSurface::~ZeroCopyWindowSurface()
{
    Stop();
    try
    {
        if (m_panel)
        {
            if (m_dispatcher && !m_dispatcher.HasThreadAccess())
            {
                m_dispatcher.TryEnqueue([panel = m_panel] {
                    try
                    {
                        panel.as<ISwapChainPanelNative>()->SetSwapChain(nullptr);
                    }
                    catch (...)
                    {
                    }
                });
            }
            else
            {
                m_panel.as<ISwapChainPanelNative>()->SetSwapChain(nullptr);
            }
        }
    }
    catch (...)
    {
    }
    if (m_frameWaitable)
    {
        ::CloseHandle(m_frameWaitable);
        m_frameWaitable = nullptr;
    }
}

void ZeroCopyWindowSurface::CreateAndBindSwapChainLocked(uint32_t width, uint32_t height)
{
    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = std::max(width, 64u);
    desc.Height = std::max(height, 64u);
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 3;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    desc.Flags = 0;

    com_ptr<IDXGISwapChain1> sc1;
    check_hresult(m_hub.Factory()->CreateSwapChainForComposition(
        m_hub.Device(), &desc, nullptr, sc1.put()));
    m_swapChain = sc1.as<IDXGISwapChain2>();
    m_swapW.store(desc.Width, std::memory_order_release);
    m_swapH.store(desc.Height, std::memory_order_release);

    if (m_panel)
    {
        auto bind = [panel = m_panel, sc = m_swapChain] {
            check_hresult(panel.as<ISwapChainPanelNative>()->SetSwapChain(sc.get()));
        };
        if (m_dispatcher && !m_dispatcher.HasThreadAccess())
        {
            auto done = std::make_shared<std::promise<void>>();
            auto fut = done->get_future();
            if (m_dispatcher.TryEnqueue([bind = std::move(bind), done]() mutable {
                    try
                    {
                        bind();
                        done->set_value();
                    }
                    catch (...)
                    {
                        done->set_exception(std::current_exception());
                    }
                }))
            {
                fut.get();
            }
        }
        else
        {
            bind();
        }
    }
}

void ZeroCopyWindowSurface::RecreateSwapChain()
{
    {
        std::lock_guard swapLk(m_swapMutex);
        std::lock_guard d3dLk(m_hub.D3dContextMutex());
        CreateAndBindSwapChainLocked(
            m_swapW.load(std::memory_order_acquire),
            m_swapH.load(std::memory_order_acquire));
    }
    if (m_dispatcher)
    {
        m_dispatcher.TryEnqueue([this] {
            try
            {
                UpdateCompositionScale();
            }
            catch (...)
            {
            }
        });
    }
}

void ZeroCopyWindowSurface::Stop()
{
    if (!m_stop.exchange(true, std::memory_order_acq_rel))
    {
        m_frameCv.notify_all();
    }
    if (m_presentThread.joinable())
    {
        m_presentThread.join();
    }
    std::lock_guard lk(m_surfMutex);
    m_surface.reset();
}

void ZeroCopyWindowSurface::SetSwapChainTransformLocked(float scaleX, float scaleY)
{
    if (!m_swapChain)
    {
        return;
    }
    DXGI_MATRIX_3X2_F mat{};
    mat._11 = scaleX > 0.0f ? 1.0f / scaleX : 1.0f;
    mat._22 = scaleY > 0.0f ? 1.0f / scaleY : 1.0f;
    check_hresult(m_swapChain->SetMatrixTransform(&mat));
}

void ZeroCopyWindowSurface::UpdateCompositionScale()
{
    if (!m_panel)
    {
        return;
    }
    const double panelW = m_panel.ActualWidth();
    const double panelH = m_panel.ActualHeight();
    if (panelW >= 1.0 && panelH >= 1.0)
    {
        m_panelDipW.store(panelW, std::memory_order_release);
        m_panelDipH.store(panelH, std::memory_order_release);
    }
    std::lock_guard swapLk(m_swapMutex);
    if (!m_swapChain)
    {
        return;
    }
    const uint32_t swapW = m_swapW.load(std::memory_order_acquire);
    const uint32_t swapH = m_swapH.load(std::memory_order_acquire);
    std::lock_guard d3dLk(m_hub.D3dContextMutex());
    if (panelW >= 1.0 && panelH >= 1.0 && swapW >= 64 && swapH >= 64)
    {
        DXGI_MATRIX_3X2_F mat{};
        mat._11 = static_cast<float>(panelW / static_cast<double>(swapW));
        mat._22 = static_cast<float>(panelH / static_cast<double>(swapH));
        check_hresult(m_swapChain->SetMatrixTransform(&mat));
        return;
    }
    SetSwapChainTransformLocked(m_panel.CompositionScaleX(), m_panel.CompositionScaleY());
}

void ZeroCopyWindowSurface::RunCompositionScaleTest()
{
    const float actualScaleX = m_panel.CompositionScaleX();
    const float actualScaleY = m_panel.CompositionScaleY();
    try
    {
        constexpr float scales[] = {1.0f, 1.5f, 2.0f};
        for (const float scale : scales)
        {
            DXGI_MATRIX_3X2_F actual{};
            {
                std::lock_guard swapLk(m_swapMutex);
                std::lock_guard d3dLk(m_hub.D3dContextMutex());
                SetSwapChainTransformLocked(scale, scale);
                check_hresult(m_swapChain->GetMatrixTransform(&actual));
            }
            const float expected = 1.0f / scale;
            if (std::abs(actual._11 - expected) > 0.0001f
                || std::abs(actual._22 - expected) > 0.0001f)
            {
                throw std::runtime_error(
                    "DXGI composition matrix did not round-trip at scale " + std::to_string(scale));
            }
            std::cout << "composition_scale_test scale=" << scale
                      << " matrix=" << actual._11 << "x" << actual._22 << " result=PASS\n";
        }
    }
    catch (...)
    {
        UpdateCompositionScale();
        throw;
    }
    UpdateCompositionScale();
    std::cout << "composition_scale_test restored=" << actualScaleX << "x" << actualScaleY
              << " result=PASS\n";
}

void ZeroCopyWindowSurface::ArmScreenshot(uint32_t delaySeconds)
{
    {
        std::lock_guard lk(m_screenshotMutex);
        m_screenshotNotBefore = std::chrono::steady_clock::now() + std::chrono::seconds(delaySeconds);
    }
    m_screenshotArmed.store(true, std::memory_order_release);
    m_frameCv.notify_one();
}

void ZeroCopyWindowSurface::RequestScreenshot(std::filesystem::path path)
{
    {
        std::lock_guard lk(m_screenshotMutex);
        m_screenshotPath = std::move(path);
        m_screenshotNotBefore = std::chrono::steady_clock::now();
    }
    m_screenshotSaved.store(false, std::memory_order_release);
    m_screenshotArmed.store(true, std::memory_order_release);
    m_frameCv.notify_one();
}

void ZeroCopyWindowSurface::AttachSurface(std::shared_ptr<SharedSurfaceSet> surface)
{
    {
        std::lock_guard lk(m_surfMutex);
        m_surface = std::move(surface);
    }
    {
        std::lock_guard lk(m_d3dSigMutex);
        m_d3dSigGen = 0;
        m_d3dSigVal = 0;
    }
}

void ZeroCopyWindowSurface::SignalD3dDoneMonotonic(
    const std::shared_ptr<SharedSurfaceSet>& surf, uint64_t val)
{
    if (!surf || !surf->d3dDoneFence || val == 0)
    {
        return;
    }
    std::lock_guard lk(m_d3dSigMutex);
    if (m_d3dSigGen != surf->generation)
    {
        m_d3dSigGen = surf->generation;
        m_d3dSigVal = 0;
    }
    if (val <= m_d3dSigVal)
    {
        return;
    }
    m_d3dSigVal = val;
    std::lock_guard d3dLk(m_hub.D3dContextMutex());
    m_hub.Context()->Signal(surf->d3dDoneFence.get(), val);
    m_hub.Context()->Flush();
}

void ZeroCopyWindowSurface::EnqueueFrame(
    uint32_t generation, uint32_t slotIndex, uint64_t frameSeq, uint64_t hostQpcUs)
{
    m_counters.framesReceived.fetch_add(1, std::memory_order_relaxed);
    uint64_t skippedSeq = 0;
    {
        std::lock_guard lk(m_frameMutex);
        if (m_hasPending && m_pending.generation == generation && m_pending.frameSeq > 0)
        {
            skippedSeq = m_pending.frameSeq;
            m_counters.framesDropped.fetch_add(1, std::memory_order_relaxed);
            if (m_counters.benchActive.load(std::memory_order_acquire))
            {
                m_counters.benchDropped.fetch_add(1, std::memory_order_relaxed);
            }
        }
        m_pending = PendingFrame{generation, slotIndex, frameSeq, hostQpcUs};
        m_hasPending = true;
    }
    if (skippedSeq > 0)
    {
        std::shared_ptr<SharedSurfaceSet> s;
        {
            std::lock_guard lk(m_surfMutex);
            s = m_surface;
        }
        if (s && s->generation == generation)
        {
            SignalD3dDoneMonotonic(s, skippedSeq);
        }
    }
    m_frameCv.notify_one();
}

void ZeroCopyWindowSurface::PresentLoop()
{
    winrt::init_apartment(apartment_type::multi_threaded);
    while (!m_stop.load(std::memory_order_acquire))
    {
        PendingFrame pf{};
        {
            std::unique_lock lk(m_frameMutex);
            m_frameCv.wait_for(lk, std::chrono::milliseconds(50), [this] {
                return m_hasPending || m_stop.load(std::memory_order_acquire);
            });
            if (m_stop.load(std::memory_order_acquire))
            {
                break;
            }
            if (!m_hasPending)
            {
                if (!m_screenshotSaved.load(std::memory_order_acquire)
                    && m_screenshotArmed.load(std::memory_order_acquire)
                    && m_lastPresentedSeq > 0)
                {
                    std::filesystem::path shotPath;
                    bool shouldCapture = false;
                    {
                        std::lock_guard slk(m_screenshotMutex);
                        if (!m_screenshotPath.empty()
                            && std::chrono::steady_clock::now() >= m_screenshotNotBefore)
                        {
                            shotPath = m_screenshotPath;
                            shouldCapture = true;
                        }
                    }
                    if (shouldCapture)
                    {
                        std::shared_ptr<SharedSurfaceSet> surf;
                        {
                            std::lock_guard flk(m_surfMutex);
                            surf = m_surface;
                        }
                        if (surf && surf->generation == m_lastPresentedGen
                            && m_lastPresentedSlot < SharedSurfaceSet::kSlotCount)
                        {
                            try
                            {
                                std::lock_guard d3dLk(m_hub.D3dContextMutex());
                                check_hresult(
                                    m_hub.Context()->Wait(surf->vkDoneFence.get(), m_lastPresentedSeq));
                                uint64_t totalPx = 0;
                                const uint64_t nb = SaveTexturePngAndCountNonBlack(
                                    m_hub.Device(),
                                    m_hub.Context(),
                                    surf->slots[m_lastPresentedSlot].get(),
                                    shotPath,
                                    totalPx);
                                if (nb > 0)
                                {
                                    m_counters.screenshotNonBlack.store(nb, std::memory_order_release);
                                    m_counters.screenshotTotalPixels.store(
                                        totalPx, std::memory_order_release);
                                    m_screenshotSaved.store(true, std::memory_order_release);
                                    std::cout << "zerocopy_screenshot scanout=" << m_scanoutId
                                              << " path=" << shotPath.string()
                                              << " non_black=" << nb << "/" << totalPx
                                              << " source=idle_slot\n";
                                }
                                else
                                {
                                    std::lock_guard rlk(m_screenshotMutex);
                                    m_screenshotNotBefore =
                                        std::chrono::steady_clock::now()
                                        + std::chrono::milliseconds(250);
                                }
                            }
                            catch (...)
                            {
                            }
                        }
                    }
                }
                continue;
            }
            pf = m_pending;
            m_hasPending = false;
        }

        std::shared_ptr<SharedSurfaceSet> surf;
        {
            std::lock_guard lk(m_surfMutex);
            surf = m_surface;
        }
        if (!surf || surf->generation != pf.generation || pf.slotIndex >= SharedSurfaceSet::kSlotCount)
        {
            continue;
        }

        try
        {
            com_ptr<IDXGISwapChain2> swapChain;
            {
                std::lock_guard swapLk(m_swapMutex);
                swapChain = m_swapChain;
            }
            if (!swapChain)
            {
                continue;
            }

            const uint32_t curSwapW = m_swapW.load(std::memory_order_acquire);
            const uint32_t curSwapH = m_swapH.load(std::memory_order_acquire);
            if (surf->width != curSwapW || surf->height != curSwapH)
            {
                std::lock_guard swapLk(m_swapMutex);
                std::lock_guard d3dLk(m_hub.D3dContextMutex());
                swapChain = m_swapChain;
                m_swapW.store(surf->width, std::memory_order_release);
                m_swapH.store(surf->height, std::memory_order_release);
                check_hresult(swapChain->ResizeBuffers(
                    3, surf->width, surf->height, DXGI_FORMAT_B8G8R8A8_UNORM, 0));
                const double dipW = m_panelDipW.load(std::memory_order_acquire);
                const double dipH = m_panelDipH.load(std::memory_order_acquire);
                if (dipW >= 1.0 && dipH >= 1.0 && surf->width >= 64 && surf->height >= 64)
                {
                    DXGI_MATRIX_3X2_F mat{};
                    mat._11 = static_cast<float>(dipW / static_cast<double>(surf->width));
                    mat._22 = static_cast<float>(dipH / static_cast<double>(surf->height));
                    check_hresult(swapChain->SetMatrixTransform(&mat));
                }
                m_dispatcher.TryEnqueue([this] {
                    try
                    {
                        UpdateCompositionScale();
                    }
                    catch (...)
                    {
                    }
                });
            }

            if (pf.frameSeq > 1)
            {
                SignalD3dDoneMonotonic(surf, pf.frameSeq - 1);
            }

            com_ptr<ID3D11Texture2D> backBuffer;
            {
                std::lock_guard d3dLk(m_hub.D3dContextMutex());
                check_hresult(swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.put())));
                // TRUE CROSS-PROCESS ZERO-COPY GPU SYNC + VRAM->VRAM COPY (0 CPU pixel bytes!)
                check_hresult(m_hub.Context()->Wait(surf->vkDoneFence.get(), pf.frameSeq));
                m_hub.Context()->CopyResource(backBuffer.get(), surf->slots[pf.slotIndex].get());
            }
            SignalD3dDoneMonotonic(surf, pf.frameSeq);

            if (!m_screenshotSaved.load(std::memory_order_acquire)
                && m_screenshotArmed.load(std::memory_order_acquire))
            {
                std::filesystem::path shotPath;
                bool shouldCapture = false;
                {
                    std::lock_guard lk(m_screenshotMutex);
                    if (!m_screenshotPath.empty()
                        && std::chrono::steady_clock::now() >= m_screenshotNotBefore)
                    {
                        shotPath = m_screenshotPath;
                        shouldCapture = true;
                    }
                }
                if (shouldCapture)
                {
                    std::lock_guard d3dLk(m_hub.D3dContextMutex());
                    uint64_t totalPx = 0;
                    const uint64_t nb = SaveTexturePngAndCountNonBlack(
                        m_hub.Device(), m_hub.Context(), backBuffer.get(), shotPath, totalPx);
                    if (nb > 0)
                    {
                        m_counters.screenshotNonBlack.store(nb, std::memory_order_release);
                        m_counters.screenshotTotalPixels.store(totalPx, std::memory_order_release);
                        m_screenshotSaved.store(true, std::memory_order_release);
                        std::cout << "zerocopy_screenshot scanout=" << m_scanoutId
                                  << " path=" << shotPath.string()
                                  << " non_black=" << nb << "/" << totalPx << '\n';
                    }
                    else
                    {
                        std::lock_guard lk(m_screenshotMutex);
                        m_screenshotNotBefore =
                            std::chrono::steady_clock::now() + std::chrono::milliseconds(250);
                    }
                }
            }
            m_lastPresentedGen = surf->generation;
            m_lastPresentedSlot = pf.slotIndex;
            m_lastPresentedSeq = pf.frameSeq;

            const HRESULT presentHr = swapChain->Present(0, 0);
            if (presentHr == DXGI_ERROR_DEVICE_REMOVED || presentHr == DXGI_ERROR_DEVICE_RESET)
            {
                std::cerr << "TDR / DEVICE_REMOVED scanout=" << m_scanoutId
                          << " hr=0x" << std::hex << static_cast<uint32_t>(presentHr)
                          << " reason=0x" << static_cast<uint32_t>(m_hub.DeviceRemovedReason())
                          << std::dec << '\n';
                break;
            }

            const uint64_t nowUs = QueryQpcUs();
            const double handoffMs =
                nowUs > pf.hostQpcUs ? static_cast<double>(nowUs - pf.hostQpcUs) / 1000.0 : 0.0;
            m_counters.currentWidth.store(surf->width, std::memory_order_release);
            m_counters.currentHeight.store(surf->height, std::memory_order_release);
            m_counters.currentGeneration.store(surf->generation, std::memory_order_release);
            m_counters.framesPresented.fetch_add(1, std::memory_order_relaxed);
            if (m_counters.benchActive.load(std::memory_order_acquire))
            {
                m_counters.benchPresented.fetch_add(1, std::memory_order_relaxed);
                std::lock_guard lk(m_counters.latencyMutex);
                if (m_counters.handoffLatencyMs.size() < 8192)
                {
                    m_counters.handoffLatencyMs.push_back(handoffMs);
                    m_counters.presentTimestampsUs.push_back(nowUs);
                }
            }
        }
        catch (const std::exception& e)
        {
            std::cerr << "zerocopy present error scanout=" << m_scanoutId << ": " << e.what() << '\n';
        }
        catch (const winrt::hresult_error& e)
        {
            std::cerr << "zerocopy present HRESULT 0x" << std::hex << static_cast<uint32_t>(e.code())
                      << std::dec << " scanout=" << m_scanoutId << ": "
                      << winrt::to_string(e.message()) << '\n';
        }
    }
    winrt::uninit_apartment();
}

bool ZeroCopyWindowSurface::WaitForFirstFrame(std::chrono::seconds timeout)
{
    return WaitForFramesAfter(0, timeout);
}

bool ZeroCopyWindowSurface::WaitForFramesAfter(uint64_t baseline, std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (m_counters.framesPresented.load(std::memory_order_relaxed) > baseline)
        {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

bool ZeroCopyWindowSurface::WaitForSize(
    uint32_t width, uint32_t height, std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (m_counters.currentWidth.load(std::memory_order_acquire) == width
            && m_counters.currentHeight.load(std::memory_order_acquire) == height
            && m_counters.framesPresented.load(std::memory_order_relaxed) > 0)
        {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

bool ZeroCopyWindowSurface::WaitForScreenshot(std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (m_screenshotSaved.load(std::memory_order_acquire))
        {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    return false;
}

ZeroCopyHub::ZeroCopyHub(std::wstring pipePath) : m_pipePath(std::move(pipePath))
{
    std::lock_guard d3dLk(m_d3dContextMutex);
    CreateD3dDeviceLocked(std::nullopt);
}

ZeroCopyHub::~ZeroCopyHub()
{
    Stop();
}

void ZeroCopyHub::CreateD3dDeviceLocked(std::optional<LUID> targetLuid)
{
    com_ptr<ID3D11Device> baseDev;
    com_ptr<ID3D11DeviceContext> baseCtx;
    constexpr D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    D3D_FEATURE_LEVEL selected{};

    com_ptr<IDXGIAdapter1> targetAdapter;
    if (targetLuid.has_value())
    {
        com_ptr<IDXGIFactory4> factory4;
        if (SUCCEEDED(::CreateDXGIFactory1(IID_PPV_ARGS(factory4.put()))))
        {
            if (FAILED(factory4->EnumAdapterByLuid(*targetLuid, IID_PPV_ARGS(targetAdapter.put()))))
            {
                std::cerr << "zerocopy EnumAdapterByLuid failed for luid=" << std::hex
                          << targetLuid->HighPart << ":" << targetLuid->LowPart << std::dec
                          << ", falling back to default adapter\n";
                targetAdapter = nullptr;
            }
        }
    }

    if (targetAdapter)
    {
        check_hresult(::D3D11CreateDevice(
            targetAdapter.get(),
            D3D_DRIVER_TYPE_UNKNOWN,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels,
            static_cast<UINT>(std::size(levels)),
            D3D11_SDK_VERSION,
            baseDev.put(),
            &selected,
            baseCtx.put()));
    }
    else
    {
        check_hresult(::D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            levels,
            static_cast<UINT>(std::size(levels)),
            D3D11_SDK_VERSION,
            baseDev.put(),
            &selected,
            baseCtx.put()));
    }

    m_device = baseDev.as<ID3D11Device5>();
    m_context = baseCtx.as<ID3D11DeviceContext4>();
    m_device.as<ID3D10Multithread>()->SetMultithreadProtected(TRUE);

    com_ptr<IDXGIDevice> dxgiDev = m_device.as<IDXGIDevice>();
    com_ptr<IDXGIAdapter> adapter;
    check_hresult(dxgiDev->GetAdapter(adapter.put()));
    m_adapter3 = adapter.try_as<IDXGIAdapter3>();
    DXGI_ADAPTER_DESC adesc{};
    adapter->GetDesc(&adesc);
    m_adapterLuid = adesc.AdapterLuid;
    m_adapterDesc = Narrow(adesc.Description);
    m_factory = nullptr;
    check_hresult(adapter->GetParent(IID_PPV_ARGS(m_factory.put())));
    std::cout << "zerocopy_d3d11_adapter=" << m_adapterDesc
              << " luid=" << std::hex << adesc.AdapterLuid.HighPart << ":"
              << adesc.AdapterLuid.LowPart << std::dec
              << " rebound=" << (targetLuid.has_value() ? "true" : "false")
              << " dwm_refresh_hz=" << std::fixed << std::setprecision(2)
              << QueryDwmRefreshHz() << '\n';
}

bool ZeroCopyHub::EnsureAdapterLuid(uint32_t luidLow, int32_t luidHigh, uint32_t luidValid)
{
    if (luidValid == 0)
    {
        return false;
    }
    const LUID vkLuid{static_cast<DWORD>(luidLow), static_cast<LONG>(luidHigh)};
    bool needsRebind = false;
    LUID currentLuid{};
    {
        std::lock_guard d3dLk(m_d3dContextMutex);
        currentLuid = m_adapterLuid;
        needsRebind = (currentLuid.LowPart != vkLuid.LowPart || currentLuid.HighPart != vkLuid.HighPart);
        if (needsRebind)
        {
            std::cout << "zerocopy_luid_rebind vulkan_luid=" << std::hex
                      << vkLuid.HighPart << ":" << vkLuid.LowPart
                      << " prev_d3d11_luid=" << currentLuid.HighPart << ":" << currentLuid.LowPart
                      << std::dec << '\n';
            CreateD3dDeviceLocked(vkLuid);
            currentLuid = m_adapterLuid;
        }
    }
    if (needsRebind)
    {
        std::vector<std::shared_ptr<ZeroCopyWindowSurface>> active;
        {
            std::lock_guard lk(m_channelsMutex);
            for (const auto& [id, ch] : m_channels)
            {
                if (ch)
                {
                    active.push_back(ch);
                }
            }
        }
        for (const auto& ch : active)
        {
            try
            {
                ch->RecreateSwapChain();
            }
            catch (const std::exception& e)
            {
                std::cerr << "zerocopy RecreateSwapChain failed after LUID rebind: " << e.what() << '\n';
            }
        }
    }
    const bool matched =
        (currentLuid.LowPart == vkLuid.LowPart && currentLuid.HighPart == vkLuid.HighPart);
    m_luidMatched.store(matched, std::memory_order_release);
    if (!m_luidLogged.exchange(true, std::memory_order_acq_rel) || needsRebind)
    {
        std::cout << "zerocopy_luid_matched=" << (matched ? "true" : "false")
                  << " vulkan_luid=" << std::hex << vkLuid.HighPart << ":" << vkLuid.LowPart
                  << " d3d11_luid=" << currentLuid.HighPart << ":" << currentLuid.LowPart
                  << std::dec << '\n';
    }
    return matched;
}

HRESULT ZeroCopyHub::DeviceRemovedReason() const noexcept
{
    std::lock_guard d3dLk(m_d3dContextMutex);
    return m_device ? m_device->GetDeviceRemovedReason() : E_FAIL;
}

double ZeroCopyHub::QueryLocalVramUsageMB() const noexcept
{
    std::lock_guard d3dLk(m_d3dContextMutex);
    if (!m_adapter3)
    {
        return 0.0;
    }
    DXGI_QUERY_VIDEO_MEMORY_INFO info{};
    if (SUCCEEDED(m_adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info)))
    {
        return static_cast<double>(info.CurrentUsage) / (1024.0 * 1024.0);
    }
    return 0.0;
}

std::string ZeroCopyHub::AdapterDescription() const
{
    std::lock_guard d3dLk(m_d3dContextMutex);
    return m_adapterDesc;
}

LUID ZeroCopyHub::AdapterLuid() const noexcept
{
    std::lock_guard d3dLk(m_d3dContextMutex);
    return m_adapterLuid;
}

void ZeroCopyHub::Start()
{
    m_pipeThread = std::thread([this] { PipeLoop(); });
}

void ZeroCopyHub::Stop()
{
    const bool firstStop = !m_stop.exchange(true, std::memory_order_acq_rel);
    if (firstStop)
    {
        m_channelsCv.notify_all();
    }
    if (m_pipeThread.joinable())
    {
        // Repeatedly cancel synchronous ConnectNamedPipe / ReadFile on m_pipeThread until join()
        // returns so there is zero TOCTOU race between while(!m_stop) and NtReadFile.
        const HANDLE hThread = m_pipeThread.native_handle();
        std::atomic<bool> joined{false};
        std::thread canceller([this, hThread, &joined] {
            while (!joined.load(std::memory_order_acquire))
            {
                ::CancelSynchronousIo(hThread);
                HANDLE wake = ::CreateFileW(
                    m_pipePath.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
                if (wake != INVALID_HANDLE_VALUE)
                {
                    ::CloseHandle(wake);
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(20));
            }
        });
        m_pipeThread.join();
        joined.store(true, std::memory_order_release);
        canceller.join();
    }
    const HANDLE leftover = m_activePipe.exchange(INVALID_HANDLE_VALUE, std::memory_order_acq_rel);
    if (leftover != INVALID_HANDLE_VALUE)
    {
        ::CloseHandle(leftover);
    }
    std::unordered_map<uint32_t, std::shared_ptr<ZeroCopyWindowSurface>> toStop;
    {
        std::lock_guard lk(m_channelsMutex);
        toStop.swap(m_channels);
    }
    for (auto& [id, ch] : toStop)
    {
        if (ch)
        {
            ch->Stop();
        }
    }
}

std::shared_ptr<ZeroCopyWindowSurface> ZeroCopyHub::RegisterWindow(
    uint32_t scanoutId,
    SwapChainPanel const& panel,
    DispatcherQueue const& dispatcher,
    uint32_t initialWidth,
    uint32_t initialHeight,
    PerformanceCounters& counters,
    std::filesystem::path screenshotPath,
    uint32_t screenshotDelaySeconds)
{
    auto surface = std::make_shared<ZeroCopyWindowSurface>(
        *this,
        scanoutId,
        panel,
        dispatcher,
        initialWidth,
        initialHeight,
        counters,
        std::move(screenshotPath),
        screenshotDelaySeconds);
    {
        std::lock_guard lk(m_channelsMutex);
        m_channels[scanoutId] = surface;
    }
    m_channelsCv.notify_all();
    return surface;
}

void ZeroCopyHub::UnregisterWindow(uint32_t scanoutId)
{
    std::shared_ptr<ZeroCopyWindowSurface> ch;
    {
        std::lock_guard lk(m_channelsMutex);
        const auto it = m_channels.find(scanoutId);
        if (it != m_channels.end())
        {
            ch = std::move(it->second);
            m_channels.erase(it);
        }
    }
    if (ch)
    {
        ch->Stop();
    }
}

bool ZeroCopyHub::HandleAttach(
    HANDLE pipe,
    uint32_t displayId,
    uint32_t producerPid,
    uint32_t width,
    uint32_t height,
    uint32_t slotCount,
    uint32_t adapterLuidLow,
    int32_t adapterLuidHigh,
    uint32_t adapterLuidValid)
{
    EnsureAdapterLuid(adapterLuidLow, adapterLuidHigh, adapterLuidValid);

    std::shared_ptr<ZeroCopyWindowSurface> channel;
    if (displayId >= 1)
    {
        std::unique_lock lk(m_channelsMutex);
        m_channelsCv.wait_for(lk, std::chrono::seconds(3), [&] {
            return m_stop.load(std::memory_order_acquire)
                || m_channels.find(displayId) != m_channels.end();
        });
        const auto it = m_channels.find(displayId);
        if (it != m_channels.end())
        {
            channel = it->second;
        }
    }

    WsaZcAttachResp resp{};
    resp.magic = kWsaZcMagicAttachResp;
    resp.displayId = displayId;
    resp.width = width;
    resp.height = height;

    if (!channel || slotCount != SharedSurfaceSet::kSlotCount)
    {
        resp.generation = m_nextGen.fetch_add(1, std::memory_order_relaxed);
        resp.slotCount = 0;
        std::cout << "zerocopy_attach_suppressed scanout=" << displayId
                  << " size=" << width << "x" << height << " vram_alloc=0\n";
        return WriteAllPipe(pipe, &resp, sizeof(resp));
    }

    HANDLE hProducer = ::OpenProcess(PROCESS_DUP_HANDLE, FALSE, producerPid);
    if (!hProducer)
    {
        std::cerr << "OpenProcess(PROCESS_DUP_HANDLE, pid=" << producerPid
                  << ") failed err=" << ::GetLastError() << '\n';
        return false;
    }

    auto surf = std::make_shared<SharedSurfaceSet>();
    surf->generation = m_nextGen.fetch_add(1, std::memory_order_relaxed);
    surf->width = width;
    surf->height = height;
    surf->producerPid = producerPid;

    resp.generation = surf->generation;
    resp.slotCount = SharedSurfaceSet::kSlotCount;

    auto dupToProducer = [&](HANDLE localHandle) -> uint64_t {
        HANDLE remote = nullptr;
        const BOOL ok = ::DuplicateHandle(
            ::GetCurrentProcess(), localHandle, hProducer, &remote, 0, FALSE, DUPLICATE_SAME_ACCESS);
        ::CloseHandle(localHandle);
        return ok ? reinterpret_cast<uint64_t>(remote) : 0;
    };

    D3D11_TEXTURE2D_DESC td{};
    td.Width = width;
    td.Height = height;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
    td.MiscFlags = D3D11_RESOURCE_MISC_SHARED_NTHANDLE | D3D11_RESOURCE_MISC_SHARED;

    try
    {
        std::lock_guard d3dLk(m_d3dContextMutex);
        for (uint32_t i = 0; i < SharedSurfaceSet::kSlotCount; ++i)
        {
            check_hresult(m_device->CreateTexture2D(&td, nullptr, surf->slots[i].put()));
            com_ptr<IDXGIResource1> res = surf->slots[i].as<IDXGIResource1>();
            HANDLE hLocal = nullptr;
            check_hresult(res->CreateSharedHandle(
                nullptr, DXGI_SHARED_RESOURCE_READ | DXGI_SHARED_RESOURCE_WRITE, nullptr, &hLocal));
            resp.texHandles[i] = dupToProducer(hLocal);
        }

        check_hresult(m_device->CreateFence(
            0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(surf->vkDoneFence.put())));
        HANDLE hVkFence = nullptr;
        check_hresult(surf->vkDoneFence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &hVkFence));
        resp.vkDoneFenceHandle = dupToProducer(hVkFence);

        check_hresult(m_device->CreateFence(
            0, D3D11_FENCE_FLAG_SHARED, IID_PPV_ARGS(surf->d3dDoneFence.put())));
        HANDLE hD3dFence = nullptr;
        check_hresult(surf->d3dDoneFence->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &hD3dFence));
        resp.d3dDoneFenceHandle = dupToProducer(hD3dFence);
    }
    catch (...)
    {
        ::CloseHandle(hProducer);
        throw;
    }

    ::CloseHandle(hProducer);
    channel->AttachSurface(surf);
    std::cout << "zerocopy_attach_ok scanout=" << displayId
              << " gen=" << surf->generation
              << " size=" << width << "x" << height
              << " pid=" << ::GetCurrentProcessId() << "->" << producerPid
              << " nt_handles=3+2 luid_matched=" << (m_luidMatched.load() ? "true" : "false")
              << " vram_mb=" << std::fixed << std::setprecision(1)
              << QueryLocalVramUsageMB() << '\n';
    return WriteAllPipe(pipe, &resp, sizeof(resp));
}

void ZeroCopyHub::PipeLoop()
{
    while (!m_stop.load(std::memory_order_acquire))
    {
        HANDLE pipe = ::CreateNamedPipeW(
            m_pipePath.c_str(),
            PIPE_ACCESS_DUPLEX,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES,
            65536,
            65536,
            0,
            nullptr);
        if (pipe == INVALID_HANDLE_VALUE)
        {
            std::cerr << "CreateNamedPipeW(" << Narrow(m_pipePath)
                      << ") failed err=" << ::GetLastError() << '\n';
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            continue;
        }
        m_activePipe.store(pipe, std::memory_order_release);
        const BOOL ok = ::ConnectNamedPipe(pipe, nullptr);
        if (!ok && ::GetLastError() != ERROR_PIPE_CONNECTED)
        {
            const HANDLE prev = m_activePipe.exchange(INVALID_HANDLE_VALUE, std::memory_order_acq_rel);
            if (prev != INVALID_HANDLE_VALUE)
            {
                ::CloseHandle(prev);
            }
            continue;
        }
        if (m_stop.load(std::memory_order_acquire))
        {
            break;
        }
        std::cout << "zerocopy_pipe_connected path=" << Narrow(m_pipePath) << '\n';

        while (!m_stop.load(std::memory_order_acquire))
        {
            uint32_t magic = 0;
            if (!ReadAllPipe(pipe, &magic, sizeof(magic)))
            {
                break;
            }
            if (magic == kWsaZcMagicAttachReqV2)
            {
                WsaZcAttachReqV2 req{};
                req.magic = magic;
                if (!ReadAllPipe(
                        pipe,
                        reinterpret_cast<uint8_t*>(&req) + sizeof(magic),
                        sizeof(req) - sizeof(magic)))
                {
                    break;
                }
                if (!HandleAttach(
                        pipe,
                        req.displayId,
                        req.producerPid,
                        req.width,
                        req.height,
                        req.slotCount,
                        req.adapterLuidLow,
                        req.adapterLuidHigh,
                        req.adapterLuidValid))
                {
                    break;
                }
            }
            else if (magic == kWsaZcMagicAttachReqV1)
            {
                WsaZcAttachReqV1 req{};
                req.magic = magic;
                if (!ReadAllPipe(
                        pipe,
                        reinterpret_cast<uint8_t*>(&req) + sizeof(magic),
                        sizeof(req) - sizeof(magic)))
                {
                    break;
                }
                if (!HandleAttach(
                        pipe, req.displayId, req.producerPid, req.width, req.height, req.slotCount, 0, 0, 0))
                {
                    break;
                }
            }
            else if (magic == kWsaZcMagicFrameReady)
            {
                WsaZcFrameReady msg{};
                msg.magic = magic;
                if (!ReadAllPipe(
                        pipe,
                        reinterpret_cast<uint8_t*>(&msg) + sizeof(magic),
                        sizeof(msg) - sizeof(magic)))
                {
                    break;
                }
                std::shared_ptr<ZeroCopyWindowSurface> channel;
                {
                    std::lock_guard lk(m_channelsMutex);
                    const auto it = m_channels.find(msg.displayId);
                    if (it != m_channels.end())
                    {
                        channel = it->second;
                    }
                }
                if (channel)
                {
                    channel->EnqueueFrame(msg.generation, msg.slotIndex, msg.frameSeq, msg.hostQpcUs);
                }
            }
            else
            {
                std::cerr << "zerocopy_pipe unknown magic=0x" << std::hex << magic << std::dec << '\n';
                break;
            }
        }
        ::DisconnectNamedPipe(pipe);
        const HANDLE prev = m_activePipe.exchange(INVALID_HANDLE_VALUE, std::memory_order_acq_rel);
        if (prev != INVALID_HANDLE_VALUE)
        {
            ::CloseHandle(prev);
        }
    }
}
