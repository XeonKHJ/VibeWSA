#include "pch.h"
#include "VideoPipeline.h"
#include "CliOptions.h"

using namespace winrt;
using namespace Microsoft::UI::Xaml::Controls;
using Windows::Data::Json::JsonObject;
using Windows::Data::Json::JsonValue;

namespace
{
double Percentile(std::vector<double> values, double percentile)
{
    if (values.empty())
    {
        return 0.0;
    }

    std::sort(values.begin(), values.end());
    const auto position = static_cast<size_t>((values.size() - 1) * percentile);
    return values[std::min(position, values.size() - 1)];
}

uint32_t ReadUInt32(std::span<const uint8_t> bytes)
{
    uint32_t result = 0;
    for (size_t index = 0; index < 4; ++index)
    {
        result |= static_cast<uint32_t>(bytes[index]) << (index * 8);
    }
    return result;
}

uint64_t ReadUInt64(std::span<const uint8_t> bytes)
{
    uint64_t result = 0;
    for (size_t index = 0; index < 8; ++index)
    {
        result |= static_cast<uint64_t>(bytes[index]) << (index * 8);
    }
    return result;
}

uint64_t PerformanceTimestampUs(uint64_t qpc = QueryPerformanceNow())
{
    return static_cast<uint64_t>(QueryPerformanceMilliseconds(qpc) * 1000.0);
}

void AddCounterLatency(
    PerformanceCounters& counters,
    double endToEnd,
    double decodePresent,
    uint64_t receivedUs,
    uint64_t decodeStartedUs,
    uint64_t presentUs,
    uint64_t presentationTimeUs)
{
    std::lock_guard lock(counters.latencyMutex);
    constexpr size_t maxSamples = 4096;
    counters.endToEndLatencyMs.push_back(endToEnd);
    counters.decodePresentLatencyMs.push_back(decodePresent);
    counters.receiveTimestampUs.push_back(receivedUs);
    counters.decodeStartTimestampUs.push_back(decodeStartedUs);
    counters.presentTimestampUs.push_back(presentUs);
    counters.presentationTimeUs.push_back(presentationTimeUs);
    if (counters.endToEndLatencyMs.size() > maxSamples)
    {
        const size_t overflow = counters.endToEndLatencyMs.size() - maxSamples;
        counters.endToEndLatencyMs.erase(
            counters.endToEndLatencyMs.begin(), counters.endToEndLatencyMs.begin() + overflow);
        counters.decodePresentLatencyMs.erase(
            counters.decodePresentLatencyMs.begin(),
            counters.decodePresentLatencyMs.begin() + overflow);
        counters.receiveTimestampUs.erase(
            counters.receiveTimestampUs.begin(), counters.receiveTimestampUs.begin() + overflow);
        counters.decodeStartTimestampUs.erase(
            counters.decodeStartTimestampUs.begin(),
            counters.decodeStartTimestampUs.begin() + overflow);
        counters.presentTimestampUs.erase(
            counters.presentTimestampUs.begin(), counters.presentTimestampUs.begin() + overflow);
        counters.presentationTimeUs.erase(
            counters.presentationTimeUs.begin(), counters.presentationTimeUs.begin() + overflow);
    }
}
}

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
        check_hresult(::GetDpiForMonitor(
            monitor, MDT_EFFECTIVE_DPI, &monitorDpiX, &monitorDpiY));
    }
    const auto awareness =
        ::GetAwarenessFromDpiAwarenessContext(::GetThreadDpiAwarenessContext());
    const double scaleX =
        awareness == DPI_AWARENESS_PER_MONITOR_AWARE
            ? 1.0
            : static_cast<double>(monitorDpiX) / USER_DEFAULT_SCREEN_DPI;
    const double scaleY =
        awareness == DPI_AWARENESS_PER_MONITOR_AWARE
            ? 1.0
            : static_cast<double>(monitorDpiY) / USER_DEFAULT_SCREEN_DPI;
    const auto logicalWidth =
        static_cast<uint32_t>(std::max<LONG>(client.right - client.left, 1));
    const auto logicalHeight =
        static_cast<uint32_t>(std::max<LONG>(client.bottom - client.top, 1));
    const HostOutputSize output{
        .width = std::max(
            1u,
            static_cast<uint32_t>(std::lround(logicalWidth * scaleX))),
        .height = std::max(
            1u,
            static_cast<uint32_t>(std::lround(logicalHeight * scaleY))) };
    if (log)
    {
        std::cout << "host_output client_logical="
                  << logicalWidth << "x" << logicalHeight
                  << " monitor_dpi=" << monitorDpiX << "x" << monitorDpiY
                  << " awareness=" << static_cast<int>(awareness)
                  << " physical=" << output.width << "x" << output.height
                  << '\n';
    }
    return HostOutputSize{
        .width = output.width,
        .height = output.height };
}

D3DRenderer::D3DRenderer(
    SwapChainPanel const& panel,
    uint32_t sourceWidth,
    uint32_t sourceHeight,
    uint32_t outputWidth,
    uint32_t outputHeight) :
    m_panel(panel),
    m_sourceWidth(sourceWidth),
    m_sourceHeight(sourceHeight),
    m_outputWidth(std::max(outputWidth, 1u)),
    m_outputHeight(std::max(outputHeight, 1u))
{
    CreateDevice();
    CreateSwapChain();
    CreateVideoProcessor();
    auto native = m_panel.as<ISwapChainPanelNative>();
    check_hresult(native->SetSwapChain(m_swapChain.get()));
}

D3DRenderer::~D3DRenderer()
{
    try
    {
        m_panel.as<ISwapChainPanelNative>()->SetSwapChain(nullptr);
    }
    catch (...)
    {
    }
}

void D3DRenderer::CreateDevice()
{
    constexpr D3D_FEATURE_LEVEL levels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0
    };
    D3D_FEATURE_LEVEL selected{};
    check_hresult(D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        levels,
        std::size(levels),
        D3D11_SDK_VERSION,
        m_device.put(),
        &selected,
        m_context.put()));
    m_videoDevice = m_device.as<ID3D11VideoDevice>();
    m_videoContext = m_context.as<ID3D11VideoContext>();
}

void D3DRenderer::CreateSwapChain()
{
    com_ptr<IDXGIDevice> dxgiDevice;
    dxgiDevice = m_device.as<IDXGIDevice>();
    com_ptr<IDXGIAdapter> adapter;
    check_hresult(dxgiDevice->GetAdapter(adapter.put()));
    check_hresult(adapter->GetParent(IID_PPV_ARGS(m_factory.put())));

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = m_outputWidth;
    desc.Height = m_outputHeight;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    check_hresult(m_factory->CreateSwapChainForComposition(m_device.get(), &desc, nullptr, m_swapChain.put()));
    SetSwapChainTransform();
}

void D3DRenderer::SetSwapChainTransform()
{
    SetSwapChainTransform(
        m_panel.CompositionScaleX(),
        m_panel.CompositionScaleY());
}

void D3DRenderer::SetSwapChainTransform(float scaleX, float scaleY)
{
    DXGI_MATRIX_3X2_F inverseScale{};
    inverseScale._11 =
        scaleX > 0.0f ? 1.0f / scaleX : 1.0f;
    inverseScale._22 =
        scaleY > 0.0f ? 1.0f / scaleY : 1.0f;
    check_hresult(m_swapChain.as<IDXGISwapChain2>()->SetMatrixTransform(&inverseScale));
}

void D3DRenderer::UpdateCompositionScale()
{
    SetSwapChainTransform();
}

void D3DRenderer::RunCompositionScaleTest()
{
    const float actualScaleX = m_panel.CompositionScaleX();
    const float actualScaleY = m_panel.CompositionScaleY();
    const auto swapChain = m_swapChain.as<IDXGISwapChain2>();
    try
    {
        constexpr float scales[] = {1.0f, 1.5f, 2.0f};
        for (const float scale : scales)
        {
            SetSwapChainTransform(scale, scale);
            DXGI_MATRIX_3X2_F actual{};
            check_hresult(swapChain->GetMatrixTransform(&actual));
            const float expected = 1.0f / scale;
            if (std::abs(actual._11 - expected) > 0.0001f
                || std::abs(actual._22 - expected) > 0.0001f)
            {
                throw std::runtime_error(
                    "DXGI composition matrix did not round-trip at scale "
                    + std::to_string(scale));
            }
            std::cout << "composition_scale_test scale=" << scale
                      << " matrix="
                      << actual._11 << "x" << actual._22
                      << " result=PASS\n";
        }
    }
    catch (...)
    {
        SetSwapChainTransform(actualScaleX, actualScaleY);
        throw;
    }
    SetSwapChainTransform(actualScaleX, actualScaleY);
    std::cout << "composition_scale_test restored="
              << actualScaleX << "x" << actualScaleY
              << " result=PASS\n";
}

void D3DRenderer::CreateVideoProcessor()
{
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputFrameRate.Numerator = 60;
    desc.InputFrameRate.Denominator = 1;
    desc.InputWidth = m_sourceWidth;
    desc.InputHeight = m_sourceHeight;
    desc.OutputFrameRate.Numerator = 60;
    desc.OutputFrameRate.Denominator = 1;
    desc.OutputWidth = m_outputWidth;
    desc.OutputHeight = m_outputHeight;
    desc.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    check_hresult(m_videoDevice->CreateVideoProcessorEnumerator(&desc, m_videoEnumerator.put()));
    check_hresult(m_videoDevice->CreateVideoProcessor(m_videoEnumerator.get(), 0, m_videoProcessor.put()));
}

void D3DRenderer::Resize(
    uint32_t sourceWidth,
    uint32_t sourceHeight,
    uint32_t outputWidth,
    uint32_t outputHeight)
{
    sourceWidth = std::max(sourceWidth, 1u);
    sourceHeight = std::max(sourceHeight, 1u);
    outputWidth = std::max(outputWidth, 1u);
    outputHeight = std::max(outputHeight, 1u);
    if (m_sourceWidth == sourceWidth && m_sourceHeight == sourceHeight
        && m_outputWidth == outputWidth && m_outputHeight == outputHeight)
    {
        return;
    }
    m_sourceWidth = sourceWidth;
    m_sourceHeight = sourceHeight;
    m_outputWidth = outputWidth;
    m_outputHeight = outputHeight;
    check_hresult(m_swapChain->ResizeBuffers(
        2, outputWidth, outputHeight, DXGI_FORMAT_B8G8R8A8_UNORM, 0));
    SetSwapChainTransform();
    m_videoProcessor = nullptr;
    m_videoEnumerator = nullptr;
    CreateVideoProcessor();
}

void SavePng(ID3D11Texture2D* texture, D3DRenderer& renderer, const std::filesystem::path& path)
{
    D3D11_TEXTURE2D_DESC desc{};
    texture->GetDesc(&desc);
    D3D11_TEXTURE2D_DESC staging = desc;
    staging.Usage = D3D11_USAGE_STAGING;
    staging.BindFlags = 0;
    staging.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging.MiscFlags = 0;
    winrt::com_ptr<ID3D11Texture2D> copy;
    check_hresult(renderer.Device()->CreateTexture2D(&staging, nullptr, copy.put()));
    renderer.Context()->CopyResource(copy.get(), texture);
    renderer.Context()->Flush();
    D3D11_MAPPED_SUBRESOURCE mapped{};
    check_hresult(renderer.Context()->Map(copy.get(), 0, D3D11_MAP_READ, 0, &mapped));

    winrt::com_ptr<IWICImagingFactory> factory;
    check_hresult(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(factory.put())));
    winrt::com_ptr<IWICStream> stream;
    check_hresult(factory->CreateStream(stream.put()));
    check_hresult(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE));
    winrt::com_ptr<IWICBitmapEncoder> encoder;
    check_hresult(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()));
    check_hresult(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache));
    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    winrt::com_ptr<IPropertyBag2> properties;
    check_hresult(encoder->CreateNewFrame(frame.put(), properties.put()));
    check_hresult(frame->Initialize(properties.get()));
    check_hresult(frame->SetSize(staging.Width, staging.Height));
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    check_hresult(frame->SetPixelFormat(&format));
    const UINT stride = mapped.RowPitch;
    const UINT size = stride * staging.Height;
    check_hresult(frame->WritePixels(staging.Height, stride, size,
        static_cast<BYTE*>(mapped.pData)));
    check_hresult(frame->Commit());
    check_hresult(encoder->Commit());
    renderer.Context()->Unmap(copy.get(), 0);
}

bool D3DRenderer::Present(
    ID3D11Texture2D* texture,
    uint32_t subresource,
    const std::filesystem::path& screenshotPath)
{
    if (!texture)
    {
        throw std::runtime_error("hardware decoder returned no D3D texture");
    }
    com_ptr<ID3D11Texture2D> backBuffer;
    check_hresult(m_swapChain->GetBuffer(0, IID_PPV_ARGS(backBuffer.put())));
    com_ptr<ID3D11VideoProcessorInputView> inputView;
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC inputDesc{};
    inputDesc.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    inputDesc.Texture2D.MipSlice = 0;
    inputDesc.Texture2D.ArraySlice = subresource;
    check_hresult(m_videoDevice->CreateVideoProcessorInputView(
        texture, m_videoEnumerator.get(), &inputDesc, inputView.put()));

    com_ptr<ID3D11VideoProcessorOutputView> outputView;
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC outputDesc{};
    outputDesc.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    outputDesc.Texture2D.MipSlice = 0;
    check_hresult(m_videoDevice->CreateVideoProcessorOutputView(
        backBuffer.get(), m_videoEnumerator.get(), &outputDesc, outputView.put()));

    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = inputView.get();
    D3D11_TEXTURE2D_DESC textureDesc{};
    texture->GetDesc(&textureDesc);
    const RECT sourceRect{
        0,
        0,
        static_cast<LONG>(textureDesc.Width),
        static_cast<LONG>(textureDesc.Height) };
    const RECT outputRect{
        0,
        0,
        static_cast<LONG>(m_outputWidth),
        static_cast<LONG>(m_outputHeight) };
    m_videoContext->VideoProcessorSetStreamSourceRect(
        m_videoProcessor.get(), 0, TRUE, &sourceRect);
    m_videoContext->VideoProcessorSetStreamDestRect(
        m_videoProcessor.get(), 0, TRUE, &outputRect);
    m_videoContext->VideoProcessorSetOutputTargetRect(
        m_videoProcessor.get(), TRUE, &outputRect);
    check_hresult(m_videoContext->VideoProcessorBlt(
        m_videoProcessor.get(), outputView.get(), 0, 1, &stream));
    if (!screenshotPath.empty())
    {
        if (!screenshotPath.parent_path().empty())
        {
            std::filesystem::create_directories(screenshotPath.parent_path());
        }
        m_context->Flush();
        SavePng(backBuffer.get(), *this, screenshotPath);
    }
    const HRESULT presented = m_swapChain->Present(0, 0);
    if (FAILED(presented) && presented != DXGI_ERROR_WAS_STILL_DRAWING)
    {
        check_hresult(presented);
    }
    if (presented == DXGI_ERROR_WAS_STILL_DRAWING)
    {
        return false;
    }
    return true;
}

HardwareDecoder::HardwareDecoder(
    D3DRenderer& renderer,
    const StreamMetadata& metadata,
    std::filesystem::path screenshotPath,
    uint32_t screenshotDelaySeconds,
    std::atomic<bool>& stopping) :
    m_renderer(renderer),
    m_metadata(metadata),
    m_screenshotPath(std::move(screenshotPath)),
    m_screenshotDelaySeconds(screenshotDelaySeconds),
    m_screenshotNotBefore(
        std::chrono::steady_clock::now() + std::chrono::seconds(screenshotDelaySeconds)),
    m_stopping(stopping)
{
    check_hresult(MFStartup(MF_VERSION));
    try
    {
        CreateDecoder();
        MFT_OUTPUT_STREAM_INFO outputInfo{};
        check_hresult(m_transform->GetOutputStreamInfo(0, &outputInfo));
        m_providesSamples =
            (outputInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
        std::cout << "hardware_h264_mft_output_provides_samples="
                  << (m_providesSamples ? "true" : "false")
                  << " flags=0x" << std::hex << outputInfo.dwFlags << std::dec << '\n';
        if (!m_providesSamples)
        {
            CreateOutputSample();
        }
    }
    catch (...)
    {
        MFShutdown();
        throw;
    }
}

HardwareDecoder::~HardwareDecoder()
{
    if (m_transform)
    {
        try
        {
            com_ptr<IMFShutdown> shutdown;
            if (SUCCEEDED(m_transform->QueryInterface(IID_PPV_ARGS(shutdown.put()))))
            {
                shutdown->Shutdown();
            }
        }
        catch (...)
        {
        }
    }
    MFShutdown();
}

void HardwareDecoder::Cancel()
{
    m_stopping.store(true, std::memory_order_release);
    // The decode worker owns active MFT calls; the UI thread must join it before shutdown.
}

void HardwareDecoder::CreateDecoder()
{
    check_hresult(MFCreateDXGIDeviceManager(&m_dxgiToken, m_dxgiManager.put()));
    check_hresult(m_dxgiManager->ResetDevice(m_renderer.Device(), m_dxgiToken));

    MFT_REGISTER_TYPE_INFO inputType{ MFMediaType_Video, MFVideoFormat_H264 };
    IMFActivate** activations = nullptr;
    UINT count = 0;
    check_hresult(MFTEnumEx(
        MFT_CATEGORY_VIDEO_DECODER,
        MFT_ENUM_FLAG_SYNCMFT |
        MFT_ENUM_FLAG_ASYNCMFT |
        MFT_ENUM_FLAG_SORTANDFILTER,
        &inputType,
        nullptr,
        &activations,
        &count));
    if (!count || !activations)
    {
        throw std::runtime_error("no hardware H.264 Media Foundation decoder is available");
    }
    std::vector<std::string> rejected;
    for (UINT index = 0; index < count; ++index)
    {
        if (!activations[index])
        {
            continue;
        }
        wchar_t friendlyName[160]{};
        UINT32 friendlyLength = 0;
        if (SUCCEEDED(activations[index]->GetString(
                MFT_FRIENDLY_NAME_Attribute,
                friendlyName,
                static_cast<UINT32>(std::size(friendlyName)),
                &friendlyLength)))
        {
            friendlyName[std::min<size_t>(friendlyLength, std::size(friendlyName) - 1)] = 0;
        }
        com_ptr<IMFTransform> candidate;
        const HRESULT activationResult =
            activations[index]->ActivateObject(IID_PPV_ARGS(candidate.put()));
        if (FAILED(activationResult))
        {
            rejected.push_back(Narrow(friendlyName) + " activation=0x"
                + std::to_string(static_cast<int32_t>(activationResult)));
            continue;
        }
        com_ptr<ICodecAPI> codec;
        const HRESULT codecResult = candidate->QueryInterface(IID_PPV_ARGS(codec.put()));
        if (FAILED(codecResult))
        {
            rejected.push_back(Narrow(friendlyName) + " codec-api=0x"
                + std::to_string(static_cast<int32_t>(codecResult)));
            continue;
        }
        VARIANT acceleration{};
        acceleration.vt = VT_UI4;
        acceleration.ulVal = 1;
        HRESULT setResult = codec->SetValue(
            &CODECAPI_AVDecVideoAcceleration_H264, &acceleration);
        HRESULT getResult = E_FAIL;
        VariantClear(&acceleration);
        acceleration.vt = VT_UI4;
        if (SUCCEEDED(setResult))
        {
            getResult = codec->GetValue(
                &CODECAPI_AVDecVideoAcceleration_H264, &acceleration);
        }
        const bool hardware =
            SUCCEEDED(setResult) &&
            SUCCEEDED(getResult) &&
            acceleration.vt == VT_UI4 &&
            acceleration.ulVal == 1;
        VariantClear(&acceleration);
        if (!hardware)
        {
            rejected.push_back(Narrow(friendlyName) + " acceleration=set:0x"
                + std::to_string(static_cast<int32_t>(setResult)) + ",get:0x"
                + std::to_string(static_cast<int32_t>(getResult)));
            continue;
        }
        m_transform = std::move(candidate);
        std::cout << "hardware_h264_mft=" << Narrow(friendlyName) << '\n';
        break;
    }
    for (UINT index = 0; index < count; ++index)
    {
        if (activations[index]) activations[index]->Release();
    }
    CoTaskMemFree(activations);
    if (!m_transform)
    {
        std::ostringstream detail;
        detail << "no H.264 MFT enabled DXVA hardware acceleration";
        if (!rejected.empty())
        {
            detail << "; candidates: ";
            for (size_t index = 0; index < rejected.size(); ++index)
            {
                if (index)
                {
                    detail << " | ";
                }
                detail << rejected[index];
            }
        }
        throw std::runtime_error(detail.str());
    }

    com_ptr<IMFAttributes> attributes;
    check_hresult(m_transform->GetAttributes(attributes.put()));
    UINT32 d3dAware = 0;
    check_hresult(attributes->GetUINT32(MF_SA_D3D11_AWARE, &d3dAware));
    if (!d3dAware)
    {
        throw std::runtime_error("the selected H.264 MFT is not D3D11 aware");
    }
    UINT32 isAsync = 0;
    attributes->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync);
    m_async = isAsync != 0;
    if (m_async)
    {
        check_hresult(attributes->SetUINT32(MF_TRANSFORM_ASYNC_UNLOCK, 1));
        m_events = m_transform.as<IMFMediaEventGenerator>();
        std::cout << "hardware_h264_mft_async=true\n";
    }
    com_ptr<ICodecAPI> codec;
    codec = m_transform.as<ICodecAPI>();
    VARIANT lowLatency{};
    lowLatency.vt = VT_UI4;
    lowLatency.ulVal = 1;
    const auto lowLatencyResult =
        codec->SetValue(&CODECAPI_AVLowLatencyMode, &lowLatency);
    if (FAILED(lowLatencyResult))
    {
        std::cout << "hardware_h264_mft_low_latency=unsupported hresult=0x"
                  << std::hex << static_cast<uint32_t>(lowLatencyResult) << std::dec << '\n';
    }
    VariantClear(&lowLatency);

    check_hresult(m_transform->ProcessMessage(MFT_MESSAGE_SET_D3D_MANAGER, reinterpret_cast<ULONG_PTR>(m_dxgiManager.get())));
    com_ptr<IMFMediaType> input;
    check_hresult(MFCreateMediaType(input.put()));
    check_hresult(input->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    check_hresult(input->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264));
    check_hresult(MFSetAttributeSize(input.get(), MF_MT_FRAME_SIZE, m_metadata.width, m_metadata.height));
    check_hresult(MFSetAttributeRatio(input.get(), MF_MT_FRAME_RATE, std::max(m_metadata.fps, 1u), 1));
    check_hresult(input->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    check_hresult(m_transform->SetInputType(0, input.get(), 0));

    com_ptr<IMFMediaType> output;
    check_hresult(MFCreateMediaType(output.put()));
    check_hresult(output->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video));
    check_hresult(output->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12));
    check_hresult(MFSetAttributeSize(output.get(), MF_MT_FRAME_SIZE, m_metadata.width, m_metadata.height));
    check_hresult(MFSetAttributeRatio(output.get(), MF_MT_FRAME_RATE, std::max(m_metadata.fps, 1u), 1));
    check_hresult(output->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive));
    check_hresult(output->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, 0));
    check_hresult(m_transform->SetOutputType(0, output.get(), 0));
    check_hresult(m_transform->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0));
}

void HardwareDecoder::CreateOutputSample()
{
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = m_metadata.width;
    desc.Height = m_metadata.height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = 0;
    check_hresult(m_renderer.Device()->CreateTexture2D(&desc, nullptr, m_outputTexture.put()));
    check_hresult(MFCreateDXGISurfaceBuffer(
        IID_ID3D11Texture2D, m_outputTexture.get(), 0, FALSE, m_outputBuffer.put()));
    check_hresult(MFCreateSample(m_outputSample.put()));
    check_hresult(m_outputSample->AddBuffer(m_outputBuffer.get()));
}

void HardwareDecoder::DecodeAndPresent(
    const VideoFrame& frame,
    PerformanceCounters& counters,
    int64_t hostGuestOffsetUs)
{
    const auto decodeStarted = QueryPerformanceNow();
    ++m_debugInputCount;
    com_ptr<IMFMediaBuffer> inputBuffer;
    check_hresult(MFCreateMemoryBuffer(
        static_cast<DWORD>(frame.bytes.size()), inputBuffer.put()));
    BYTE* destination = nullptr;
    DWORD maximum = 0;
    check_hresult(inputBuffer->Lock(&destination, &maximum, nullptr));
    std::memcpy(destination, frame.bytes.data(), frame.bytes.size());
    check_hresult(inputBuffer->Unlock());
    check_hresult(inputBuffer->SetCurrentLength(static_cast<DWORD>(frame.bytes.size())));
    com_ptr<IMFSample> inputSample;
    check_hresult(MFCreateSample(inputSample.put()));
    check_hresult(inputSample->AddBuffer(inputBuffer.get()));
    check_hresult(inputSample->SetSampleTime(static_cast<LONGLONG>(frame.presentationTimeUs) * 10));
    check_hresult(inputSample->SetSampleDuration(
        10'000'000 / static_cast<LONGLONG>(std::max(m_metadata.fps, 1u))));

    if (m_async)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        bool ready = false;
        while (!ready && !m_stopping.load(std::memory_order_acquire))
        {
            ready = ProcessPendingOutputs(frame, counters, hostGuestOffsetUs, decodeStarted) < 0;
            if (!ready)
            {
                if (std::chrono::steady_clock::now() >= deadline)
                {
                    throw std::runtime_error("async H.264 MFT did not request input within 10s");
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
        }
        if (m_stopping.load(std::memory_order_acquire))
        {
            return;
        }
    }
    HRESULT result = m_transform->ProcessInput(0, inputSample.get(), 0);
    if (!m_async && result == MF_E_NOTACCEPTING)
    {
        ProcessPendingOutputs(frame, counters, hostGuestOffsetUs, decodeStarted);
        result = m_transform->ProcessInput(0, inputSample.get(), 0);
    }
    check_hresult(result);
    ProcessPendingOutputs(frame, counters, hostGuestOffsetUs, decodeStarted);
    if (m_async)
    {
        for (int index = 0; index < 8; ++index)
        {
            const int progress =
                ProcessPendingOutputs(frame, counters, hostGuestOffsetUs, decodeStarted);
            if (progress <= 0)
            {
                break;
            }
        }
    }
}

int HardwareDecoder::ProcessPendingOutputs(
    const VideoFrame& frame,
    PerformanceCounters& counters,
    int64_t hostGuestOffsetUs,
    uint64_t decodeStartedQpc)
{
    if (m_async)
    {
        com_ptr<IMFMediaEvent> event;
        const HRESULT eventResult =
            m_events->GetEvent(MF_EVENT_FLAG_NO_WAIT, event.put());
        if (eventResult == MF_E_NO_EVENTS_AVAILABLE)
        {
            return 0;
        }
        check_hresult(eventResult);
        MediaEventType eventType = MEUnknown;
        check_hresult(event->GetType(&eventType));
        if (eventType == METransformNeedInput)
        {
            return -1;
        }
        if (eventType != METransformHaveOutput)
        {
            return 0;
        }
    }

    int progress = 0;
    for (;;)
    {
        MFT_OUTPUT_DATA_BUFFER output{};
        output.dwStreamID = 0;
        if (!m_providesSamples)
        {
            output.pSample = m_outputSample.get();
            output.pSample->AddRef();
        }
        DWORD status = 0;
        const HRESULT result = m_transform->ProcessOutput(0, 1, &output, &status);
        ++m_debugOutputCount;
        if (output.pEvents)
        {
            output.pEvents->Release();
            output.pEvents = nullptr;
        }
        const bool formatChange =
            result == MF_E_TRANSFORM_STREAM_CHANGE ||
            (output.dwStatus & MFT_OUTPUT_DATA_BUFFER_FORMAT_CHANGE) != 0;
        if (formatChange)
        {
            if (output.pSample)
            {
                output.pSample->Release();
            }
            com_ptr<IMFMediaType> changedOutput;
            check_hresult(
                m_transform->GetOutputCurrentType(0, changedOutput.put()));
            GUID subtype{};
            UINT32 width = 0;
            UINT32 height = 0;
            check_hresult(changedOutput->GetGUID(MF_MT_SUBTYPE, &subtype));
            check_hresult(MFGetAttributeSize(
                changedOutput.get(), MF_MT_FRAME_SIZE, &width, &height));
            if (subtype != MFVideoFormat_NV12
                || width != m_metadata.width
                || height != m_metadata.height)
            {
                throw std::runtime_error(
                    "H.264 MFT changed to an output type incompatible with the stream");
            }
            const HRESULT setResult =
                m_transform->SetOutputType(0, changedOutput.get(), 0);
            if (FAILED(setResult) && setResult != MF_E_INVALIDMEDIATYPE)
            {
                check_hresult(setResult);
            }
            WCHAR text[40]{};
            StringFromGUID2(subtype, text, static_cast<int>(std::size(text)));
            std::cout << "hardware_h264_mft_output_change="
                      << width << "x" << height
                      << " subtype=" << winrt::to_string(text)
                      << " retained=" << (FAILED(setResult) ? "true" : "false")
                      << '\n';
            MFT_OUTPUT_STREAM_INFO outputInfo{};
            check_hresult(m_transform->GetOutputStreamInfo(0, &outputInfo));
            m_providesSamples =
                (outputInfo.dwFlags & MFT_OUTPUT_STREAM_PROVIDES_SAMPLES) != 0;
            continue;
        }
        if (output.dwStatus == MFT_OUTPUT_DATA_BUFFER_NO_SAMPLE)
        {
            if (output.pSample)
            {
                output.pSample->Release();
            }
            return progress;
        }
        if (result == MF_E_TRANSFORM_NEED_MORE_INPUT)
        {
            if (output.pSample)
            {
                output.pSample->Release();
            }
            return progress;
        }
        if (FAILED(result))
        {
            if (output.pSample) output.pSample->Release();
            check_hresult(result);
        }
        com_ptr<IMFSample> sample;
        sample.attach(output.pSample);
        if (!sample)
        {
            return progress;
        }
        com_ptr<IMFMediaBuffer> buffer;
        check_hresult(sample->GetBufferByIndex(0, buffer.put()));
        com_ptr<IMFDXGIBuffer> dxgiBuffer;
        dxgiBuffer = buffer.as<IMFDXGIBuffer>();
        com_ptr<ID3D11Texture2D> texture;
        UINT subresource = 0;
        check_hresult(dxgiBuffer->GetResource(IID_PPV_ARGS(texture.put())));
        check_hresult(dxgiBuffer->GetSubresourceIndex(&subresource));
        counters.framesDecoded.fetch_add(1, std::memory_order_relaxed);
        const bool delayedScreenshot =
            m_screenshotDelaySeconds > 0 &&
            !m_firstScreenshotSaved &&
            std::chrono::steady_clock::now() >= m_screenshotNotBefore;
        const bool saveFirstScreenshot =
            m_screenshotDelaySeconds == 0 &&
            m_presentedFrames == 0 &&
            !m_firstScreenshotSaved;
        const bool saveStableScreenshot =
            m_screenshotDelaySeconds == 0 && m_presentedFrames >= 16;
        const std::filesystem::path screenshotPath =
            saveFirstScreenshot || saveStableScreenshot || delayedScreenshot
                ? m_screenshotPath
                : std::filesystem::path{};
        const bool presented = m_renderer.Present(texture.get(), subresource, screenshotPath);
        if (presented && !screenshotPath.empty())
        {
            if (saveStableScreenshot || delayedScreenshot)
            {
                m_screenshotPath.clear();
            }
            m_firstScreenshotSaved = true;
        }
        if (!presented)
        {
            counters.framesDropped.fetch_add(1, std::memory_order_relaxed);
            continue;
        }
        ++m_presentedFrames;
        const auto presentedQpc = QueryPerformanceNow();
        const auto receivedUs = PerformanceTimestampUs(frame.receivedAt);
        const auto presentedUs = PerformanceTimestampUs(presentedQpc);
        const auto endToEndUs = static_cast<int64_t>(presentedUs) -
            (static_cast<int64_t>(frame.presentationTimeUs) + hostGuestOffsetUs);
        AddCounterLatency(
            counters,
            static_cast<double>(endToEndUs) / 1000.0,
            QueryPerformanceMilliseconds(presentedQpc - decodeStartedQpc),
            receivedUs,
            PerformanceTimestampUs(decodeStartedQpc),
            presentedUs,
            frame.presentationTimeUs);
        counters.framesPresented.fetch_add(1, std::memory_order_relaxed);
        progress = 1;
        if (m_async)
        {
            return progress;
        }
    }
}

VideoPipeline::VideoPipeline(
    const CliOptions& options,
    std::string sessionId,
    uint32_t windowId,
    uint32_t expectedGeometryVersion,
    SwapChainPanel const& panel,
    uint32_t outputWidth,
    uint32_t outputHeight,
    PerformanceCounters& counters) :
    m_options(options),
    m_sessionId(std::move(sessionId)),
    m_windowId(windowId),
    m_expectedGeometryVersion(expectedGeometryVersion),
    m_outputWidth(outputWidth),
    m_outputHeight(outputHeight),
    m_presentedAtStart(counters.framesPresented.load(std::memory_order_relaxed)),
    m_panel(panel),
    m_counters(counters)
{
}

VideoPipeline::~VideoPipeline()
{
    Stop();
}

StreamMetadata VideoPipeline::Start()
{
    std::promise<StreamMetadata> metadataPromise;
    auto metadataFuture = metadataPromise.get_future();

    m_networkThread = std::thread([this, promise = std::move(metadataPromise)]() mutable {
        try
        {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            std::ofstream h264Dump;
            if (!m_options.h264DumpPath.empty())
            {
                if (!m_options.h264DumpPath.parent_path().empty())
                {
                    std::filesystem::create_directories(m_options.h264DumpPath.parent_path());
                }
                h264Dump.open(
                    m_options.h264DumpPath,
                    std::ios::binary | std::ios::out | std::ios::trunc);
                if (!h264Dump)
                {
                    throw std::runtime_error(
                        "cannot open --h264-dump file: "
                        + m_options.h264DumpPath.string());
                }
            }
            auto connected = HyperVStream::ConnectWithRetry(
                m_options.vmId, kVideoPort, std::chrono::seconds(m_options.connectWaitSeconds));
            {
                std::lock_guard lock(m_networkStreamMutex);
                m_networkStream = std::make_unique<HyperVStream>(std::move(connected));
            }
            HyperVStream* stream;
            {
                std::lock_guard lock(m_networkStreamMutex);
                stream = m_networkStream.get();
            }
            const auto streamHelloSentQpc = QueryPerformanceNow();
            JsonObject hello;
            hello.SetNamedValue(L"sessionId", JsonValue::CreateStringValue(winrt::to_hstring(m_sessionId)));
            hello.SetNamedValue(L"windowId", JsonValue::CreateNumberValue(m_windowId));
            hello.SetNamedValue(
                L"expectedGeometryVersion",
                JsonValue::CreateNumberValue(m_expectedGeometryVersion));
            const auto text = ToUtf8(hello.Stringify().c_str());
            stream->SendFrame(kStreamHello, 1, {reinterpret_cast<const uint8_t*>(text.data()), text.size()});
            const auto response = stream->ReceiveFrame(std::chrono::seconds(30), kMaxJson);
            const auto streamHelloReceivedQpc = QueryPerformanceNow();
            if (response.type == kError || response.type != (kResponse | kStreamHello) || response.requestId != 1)
            {
                throw std::runtime_error("StreamHello failed");
            }
            const auto payload = std::string(reinterpret_cast<const char*>(response.payload.data()), response.payload.size());
            const auto metadata = JsonObject::Parse(winrt::to_hstring(payload));
            m_metadata.codec = ToUtf8(metadata.GetNamedString(L"codec").c_str());
            m_metadata.width = static_cast<uint32_t>(metadata.GetNamedNumber(L"width"));
            m_metadata.height = static_cast<uint32_t>(metadata.GetNamedNumber(L"height"));
            m_metadata.densityDpi = static_cast<uint32_t>(metadata.GetNamedNumber(L"densityDpi"));
            m_metadata.fps = static_cast<uint32_t>(metadata.GetNamedNumber(L"fps"));
            m_metadata.displayId =
                static_cast<uint64_t>(metadata.GetNamedNumber(L"displayId"));
            m_metadata.geometryVersion =
                static_cast<uint32_t>(metadata.GetNamedNumber(L"geometryVersion"));
            m_metadata.guestMonotonicUs =
                static_cast<uint64_t>(metadata.GetNamedNumber(L"guestMonotonicUs"));
            const auto sentUs = PerformanceTimestampUs(streamHelloSentQpc);
            const auto midpointUs =
                sentUs + (PerformanceTimestampUs(streamHelloReceivedQpc) - sentUs) / 2;
            if (!m_metadata.guestMonotonicUs)
            {
                throw std::runtime_error("StreamHello guestMonotonicUs is missing or invalid");
            }
            m_metadata.hostMonotonicUsOffset =
                static_cast<int64_t>(midpointUs) -
                static_cast<int64_t>(m_metadata.guestMonotonicUs);
            if (m_metadata.codec != "h264" && m_metadata.codec != "H264" &&
                m_metadata.codec != "video/avc")
            {
                throw std::runtime_error("unsupported StreamHello codec " + m_metadata.codec);
            }
            if (!m_metadata.width || !m_metadata.height)
            {
                throw std::runtime_error("StreamHello returned invalid dimensions");
            }
            if (!m_metadata.displayId || !m_metadata.geometryVersion)
            {
                throw std::runtime_error("StreamHello returned an invalid display or geometry");
            }
            if (m_expectedGeometryVersion &&
                m_metadata.geometryVersion != m_expectedGeometryVersion)
            {
                throw std::runtime_error(
                    "StreamHello geometryVersion did not match expected version");
            }
            promise.set_value(m_metadata);
            m_ready.store(true, std::memory_order_release);

            while (!m_stopping.load(std::memory_order_relaxed))
            {
                const auto frame = stream->ReceiveFrame(std::chrono::seconds(0), 1024 * 1024);
                if (frame.type != kVideoFrame || frame.payload.size() < 16)
                {
                    continue;
                }
                std::span<const uint8_t> bytes(frame.payload);
                VideoFrame decoded;
                decoded.presentationTimeUs = ReadUInt64(bytes.first<8>());
                decoded.codecFlags = ReadUInt32(bytes.subspan<8, 4>());
                decoded.geometryVersion = ReadUInt32(bytes.subspan<12, 4>());
                if (decoded.geometryVersion != m_metadata.geometryVersion)
                {
                    m_counters.framesDropped.fetch_add(1, std::memory_order_relaxed);
                    continue;
                }
                decoded.receivedAt = QueryPerformanceNow();
                decoded.bytes.assign(bytes.begin() + 16, bytes.end());
                if (h264Dump.is_open())
                {
                    h264Dump.write(
                        reinterpret_cast<const char*>(decoded.bytes.data()),
                        static_cast<std::streamsize>(decoded.bytes.size()));
                    if (!h264Dump)
                    {
                        throw std::runtime_error("failed while writing --h264-dump");
                    }
                }
                {
                    std::lock_guard lock(m_queueMutex);
                    if (m_queue.size() >= kFrameQueueLimit)
                    {
                        m_queue.pop_front();
                        m_counters.framesDropped.fetch_add(1, std::memory_order_relaxed);
                    }
                    m_queue.push_back(std::move(decoded));
                }
                m_counters.framesReceived.fetch_add(1, std::memory_order_relaxed);
                m_queueCondition.notify_one();
            }
        }
        catch (const std::exception& error)
        {
            if (!m_stopping.load(std::memory_order_acquire))
            {
                std::cerr << "video stream error: " << error.what() << '\n';
            }
            if (!m_ready.load(std::memory_order_relaxed))
            {
                try
                {
                    promise.set_exception(std::current_exception());
                }
                catch (...)
                {
                }
            }
            m_stopping.store(true, std::memory_order_release);
            m_queueCondition.notify_all();
        }
    });

    try
    {
        auto metadata = metadataFuture.get();
        m_renderer = std::make_unique<D3DRenderer>(
            m_panel,
            metadata.width,
            metadata.height,
            m_outputWidth,
            m_outputHeight);
        m_decoder = std::make_unique<HardwareDecoder>(
            *m_renderer,
            metadata,
            m_options.screenshotPath,
            m_options.screenshotDelaySeconds,
            m_stopping);
        m_counters.hardwareDecode.store(true, std::memory_order_release);
        std::cout << "stream metadata codec=" << metadata.codec
                  << " width=" << metadata.width
                  << " height=" << metadata.height
                  << " densityDpi=" << metadata.densityDpi
                  << " fps=" << metadata.fps
                  << " displayId=" << metadata.displayId
                  << " geometryVersion=" << metadata.geometryVersion
                  << " guestMonotonicUs=" << metadata.guestMonotonicUs
                  << " hostGuestOffsetUs=" << metadata.hostMonotonicUsOffset
                  << " hardwareDecode=true\n";

        m_decodeThread = std::thread([this] {
            try
            {
                winrt::init_apartment(winrt::apartment_type::multi_threaded);
                for (;;)
                {
                    VideoFrame frame;
                    {
                        std::unique_lock lock(m_queueMutex);
                        m_queueCondition.wait(lock, [this] {
                            return m_stopping.load(std::memory_order_relaxed) || !m_queue.empty();
                        });
                        if (m_stopping.load(std::memory_order_acquire) || m_queue.empty())
                        {
                            break;
                        }
                        frame = std::move(m_queue.front());
                        m_queue.pop_front();
                    }
                    m_decoder->DecodeAndPresent(frame, m_counters, m_metadata.hostMonotonicUsOffset);
                }
            }
            catch (const std::exception& error)
            {
                std::cerr << "decoder error: " << error.what() << '\n';
                m_stopping.store(true, std::memory_order_release);
            }
            catch (...)
            {
                std::cerr << "decoder error: unknown exception\n";
                m_stopping.store(true, std::memory_order_release);
            }
        });
        return metadata;
    }
    catch (...)
    {
        Stop();
        throw;
    }
}

bool VideoPipeline::WaitForFirstFrame(std::chrono::seconds timeout)
{
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline)
    {
        if (m_counters.framesPresented.load(std::memory_order_relaxed) > m_presentedAtStart)
        {
            return true;
        }
        if (m_stopping.load(std::memory_order_acquire))
        {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return m_counters.framesPresented.load(std::memory_order_relaxed) > m_presentedAtStart;
}

bool VideoPipeline::WaitForFrames(std::chrono::seconds duration)
{
    const auto framesAtStart = m_counters.framesPresented.load(std::memory_order_relaxed);
    std::this_thread::sleep_for(duration);
    return m_counters.framesPresented.load(std::memory_order_relaxed) > framesAtStart &&
        !m_stopping.load(std::memory_order_acquire);
}

bool VideoPipeline::WaitForStreamHealth(std::chrono::seconds duration)
{
    std::this_thread::sleep_for(duration);
    return !m_stopping.load(std::memory_order_acquire)
        && m_ready.load(std::memory_order_acquire);
}

void VideoPipeline::BeginBenchmark()
{
    {
        std::lock_guard lock(m_queueMutex);
        m_queue.clear();
    }
    std::lock_guard lock(m_counters.latencyMutex);
    m_counters.endToEndLatencyMs.clear();
    m_counters.decodePresentLatencyMs.clear();
    m_counters.receiveTimestampUs.clear();
    m_counters.decodeStartTimestampUs.clear();
    m_counters.presentTimestampUs.clear();
    m_counters.presentationTimeUs.clear();
}

bool VideoPipeline::ScreenshotSaved() const noexcept
{
    std::error_code error;
    return m_options.screenshotPath.empty() ||
        (std::filesystem::is_regular_file(m_options.screenshotPath, error) &&
         std::filesystem::file_size(m_options.screenshotPath, error) > 0);
}

void VideoPipeline::UpdateCompositionScale()
{
    if (!m_renderer)
    {
        return;
    }
    m_renderer->UpdateCompositionScale();
    std::cout << "composition_scale_updated="
              << m_panel.CompositionScaleX()
              << "x" << m_panel.CompositionScaleY()
              << '\n';
}

void VideoPipeline::RunCompositionScaleTest()
{
    if (!m_renderer)
    {
        throw std::runtime_error("composition scale test has no renderer");
    }
    m_renderer->RunCompositionScaleTest();
    UpdateCompositionScale();
}

void VideoPipeline::Stop()
{
    bool expected = false;
    if (!m_stopped.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
    {
        return;
    }
    m_stopping.store(true, std::memory_order_release);
    m_queueCondition.notify_all();
    if (m_decoder)
    {
        m_decoder->Cancel();
    }
    {
        std::lock_guard lock(m_networkStreamMutex);
        if (m_networkStream)
        {
            m_networkStream->CancelReceive();
        }
    }
    if (m_networkThread.joinable())
    {
        m_networkThread.join();
    }
    if (m_decodeThread.joinable())
    {
        m_decodeThread.join();
    }
    {
        std::lock_guard lock(m_networkStreamMutex);
        m_networkStream.reset();
    }
    std::lock_guard lock(m_counters.latencyMutex);
    const auto endToEndP95 = Percentile(m_counters.endToEndLatencyMs, 0.95);
    const auto decodeP95 = Percentile(m_counters.decodePresentLatencyMs, 0.95);
    std::cout << "performance frames="
              << m_counters.framesPresented.load()
              << " dropped=" << m_counters.framesDropped.load()
              << " end_to_end_p95_ms=" << std::fixed << std::setprecision(3) << endToEndP95
              << " decode_present_p95_ms=" << decodeP95
              << " hardwareDecode=" << (m_counters.hardwareDecode.load() ? "true" : "false")
              << '\n';
}
