#include "VideoDecodeServer.h"
#include "MediaProtocol.h"

#include <strmif.h>
#include <codecapi.h>
#include <d3d11.h>
#include <dxgi.h>
#include <initguid.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <iostream>
#include <sstream>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace wsa::media
{
namespace
{

constexpr DWORD kPipeBufSize = 2u * 1024u * 1024u;

std::string WideToUtf8(const wchar_t* ws)
{
    if (!ws || !*ws)
    {
        return {};
    }
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1)
    {
        return {};
    }
    std::string out(static_cast<size_t>(n - 1), '\0');
    ::WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), n, nullptr, nullptr);
    return out;
}

std::string EscapeJson(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s)
    {
        switch (c)
        {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20)
                {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                }
                else
                {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

bool PipeReadAll(HANDLE pipe, void* dst, size_t len, const std::atomic<bool>& stop)
{
    uint8_t* p = static_cast<uint8_t*>(dst);
    size_t gotTotal = 0;
    HANDLE evt = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!evt)
    {
        return false;
    }
    while (gotTotal < len)
    {
        if (stop.load(std::memory_order_acquire))
        {
            ::CloseHandle(evt);
            return false;
        }
        ::ResetEvent(evt);
        OVERLAPPED ov{};
        ov.hEvent = evt;
        const DWORD want = static_cast<DWORD>(std::min<size_t>(len - gotTotal, 1024u * 1024u));
        DWORD got = 0;
        const BOOL ok = ::ReadFile(pipe, p + gotTotal, want, &got, &ov);
        if (!ok)
        {
            const DWORD err = ::GetLastError();
            if (err == ERROR_IO_PENDING)
            {
                while (!stop.load(std::memory_order_acquire))
                {
                    const DWORD w = ::WaitForSingleObject(evt, 250);
                    if (w == WAIT_OBJECT_0)
                    {
                        break;
                    }
                    if (w != WAIT_TIMEOUT)
                    {
                        ::CancelIoEx(pipe, &ov);
                        ::CloseHandle(evt);
                        return false;
                    }
                }
                if (stop.load(std::memory_order_acquire))
                {
                    ::CancelIoEx(pipe, &ov);
                    ::CloseHandle(evt);
                    return false;
                }
                if (!::GetOverlappedResult(pipe, &ov, &got, FALSE))
                {
                    ::CloseHandle(evt);
                    return false;
                }
            }
            else
            {
                ::CloseHandle(evt);
                return false;
            }
        }
        if (got == 0)
        {
            ::CloseHandle(evt);
            return false;
        }
        gotTotal += got;
    }
    ::CloseHandle(evt);
    return true;
}

bool PipeWriteAll(HANDLE pipe, const void* src, size_t len, const std::atomic<bool>& stop)
{
    const uint8_t* p = static_cast<const uint8_t*>(src);
    size_t sentTotal = 0;
    HANDLE evt = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!evt)
    {
        return false;
    }
    while (sentTotal < len)
    {
        if (stop.load(std::memory_order_acquire))
        {
            ::CloseHandle(evt);
            return false;
        }
        ::ResetEvent(evt);
        OVERLAPPED ov{};
        ov.hEvent = evt;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(len - sentTotal, 1024u * 1024u));
        DWORD written = 0;
        const BOOL ok = ::WriteFile(pipe, p + sentTotal, chunk, &written, &ov);
        if (!ok)
        {
            const DWORD err = ::GetLastError();
            if (err == ERROR_IO_PENDING)
            {
                const DWORD w = ::WaitForSingleObject(evt, 15000);
                if (w != WAIT_OBJECT_0 || !::GetOverlappedResult(pipe, &ov, &written, FALSE))
                {
                    ::CancelIoEx(pipe, &ov);
                    ::CloseHandle(evt);
                    return false;
                }
            }
            else
            {
                ::CloseHandle(evt);
                return false;
            }
        }
        if (written == 0)
        {
            ::CloseHandle(evt);
            return false;
        }
        sentTotal += written;
    }
    ::CloseHandle(evt);
    return true;
}

bool SendVideoMsg(
    HANDLE pipe,
    const WsaVideoMsgHeader& hdr,
    const void* payload,
    const std::atomic<bool>& stop)
{
    if (!PipeWriteAll(pipe, &hdr, sizeof(hdr), stop))
    {
        return false;
    }
    if (hdr.payloadLen > 0 && payload != nullptr)
    {
        return PipeWriteAll(pipe, payload, hdr.payloadLen, stop);
    }
    return true;
}

bool SendVideoError(HANDLE pipe, const std::string& msg, uint32_t code, const std::atomic<bool>& stop)
{
    WsaVideoMsgHeader hdr{};
    hdr.magic = kVideoMagic;
    hdr.cmd = kVideoRespError;
    hdr.payloadLen = static_cast<uint32_t>(msg.size());
    hdr.aux = code;
    return SendVideoMsg(pipe, hdr, msg.data(), stop);
}

const char* CodecName(uint32_t codecId)
{
    switch (codecId)
    {
        case kCodecH264: return "h264";
        case kCodecHevc: return "hevc";
        case kCodecVp9: return "vp9";
        case kCodecAv1: return "av1";
        default: return "unknown";
    }
}

bool CodecSubtype(uint32_t codecId, GUID& subtype)
{
    switch (codecId)
    {
        case kCodecH264: subtype = MFVideoFormat_H264; return true;
        case kCodecHevc: subtype = MFVideoFormat_HEVC; return true;
        case kCodecVp9: subtype = MFVideoFormat_VP90; return true;
        case kCodecAv1: subtype = MFVideoFormat_AV1; return true;
        default: return false;
    }
}

class D3D11DecoderSession
{
public:
    ~D3D11DecoderSession()
    {
        Close();
    }

    bool Open(uint32_t codecId, uint32_t width, uint32_t height, std::string& errOut)
    {
        Close();
        GUID subtype{};
        if (!CodecSubtype(codecId, subtype))
        {
            errOut = "unsupported codec id";
            return false;
        }
        m_codecId = codecId;
        m_displayWidth = (width > 0) ? width : 1280u;
        m_displayHeight = (height > 0) ? height : 720u;
        m_codedWidth = m_displayWidth;
        m_codedHeight = m_displayHeight;

        D3D_FEATURE_LEVEL fl{};
        HRESULT hr = ::D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr,
            0,
            D3D11_SDK_VERSION,
            &m_device,
            &fl,
            &m_context);
        if (FAILED(hr) || !m_device || !m_context)
        {
            errOut = "D3D11CreateDevice failed";
            return false;
        }

        ComPtr<ID3D10Multithread> mt;
        if (SUCCEEDED(m_device.As(&mt)) && mt)
        {
            mt->SetMultithreadProtected(TRUE);
        }

        ComPtr<IDXGIDevice> dxgiDev;
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(m_device.As(&dxgiDev)) && dxgiDev && SUCCEEDED(dxgiDev->GetAdapter(&adapter)) && adapter)
        {
            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(adapter->GetDesc(&desc)))
            {
                m_adapterName = WideToUtf8(desc.Description);
            }
        }

        UINT resetToken = 0;
        hr = ::MFCreateDXGIDeviceManager(&resetToken, &m_dxgiMgr);
        if (FAILED(hr) || !m_dxgiMgr)
        {
            errOut = "MFCreateDXGIDeviceManager failed";
            return false;
        }
        hr = m_dxgiMgr->ResetDevice(m_device.Get(), resetToken);
        if (FAILED(hr))
        {
            errOut = "IMFDXGIDeviceManager::ResetDevice failed";
            return false;
        }

        MFT_REGISTER_TYPE_INFO inInfo{MFMediaType_Video, subtype};
        IMFActivate** activates = nullptr;
        UINT32 count = 0;
        const UINT32 flags = MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER;
        hr = ::MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, flags, &inInfo, nullptr, &activates, &count);
        if (FAILED(hr) || count == 0 || !activates)
        {
            errOut = std::string("no MFT decoder available for ") + CodecName(codecId);
            return false;
        }

        bool opened = false;
        for (UINT32 i = 0; i < count && !opened; ++i)
        {
            LPWSTR nameBuf = nullptr;
            UINT32 nameLen = 0;
            std::string mftName = "(decoder)";
            if (SUCCEEDED(activates[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &nameBuf, &nameLen)) && nameBuf)
            {
                mftName = WideToUtf8(nameBuf);
                ::CoTaskMemFree(nameBuf);
            }

            ComPtr<IMFTransform> mft;
            if (FAILED(activates[i]->ActivateObject(IID_PPV_ARGS(&mft))) || !mft)
            {
                continue;
            }

            UINT32 d3d11Aware = 0;
            ComPtr<IMFAttributes> mftAttrs;
            if (SUCCEEDED(mft->GetAttributes(&mftAttrs)) && mftAttrs)
            {
                mftAttrs->GetUINT32(MF_SA_D3D11_AWARE, &d3d11Aware);
            }

            bool hwEnabled = false;
            if (d3d11Aware != 0)
            {
                const HRESULT hrMgr = mft->ProcessMessage(
                    MFT_MESSAGE_SET_D3D_MANAGER,
                    reinterpret_cast<ULONG_PTR>(m_dxgiMgr.Get()));
                if (SUCCEEDED(hrMgr))
                {
                    hwEnabled = true;
                }
            }

            ComPtr<ICodecAPI> codecApi;
            if (SUCCEEDED(mft.As(&codecApi)) && codecApi)
            {
                VARIANT vTrue{};
                vTrue.vt = VT_BOOL;
                vTrue.boolVal = VARIANT_TRUE;
                if (codecId == kCodecH264)
                {
                    codecApi->SetValue(&CODECAPI_AVDecVideoAcceleration_H264, &vTrue);
                }
                codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &vTrue);
                VARIANT vUi{};
                vUi.vt = VT_UI4;
                vUi.ulVal = 1;
                codecApi->SetValue(&CODECAPI_AVLowLatencyMode, &vUi);
            }

            ComPtr<IMFMediaType> inType;
            if (FAILED(::MFCreateMediaType(&inType)) || !inType)
            {
                activates[i]->ShutdownObject();
                continue;
            }
            inType->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            inType->SetGUID(MF_MT_SUBTYPE, subtype);
            MFSetAttributeSize(inType.Get(), MF_MT_FRAME_SIZE, m_displayWidth, m_displayHeight);
            inType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            if (FAILED(mft->SetInputType(0, inType.Get(), 0)))
            {
                activates[i]->ShutdownObject();
                continue;
            }

            if (!NegotiateOutputNv12(mft.Get()))
            {
                activates[i]->ShutdownObject();
                continue;
            }

            mft->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
            mft->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

            m_activate = activates[i];
            m_activate->AddRef();
            m_mft = mft;
            m_mftName = mftName;
            m_hwAccelerated = hwEnabled;
            opened = true;
        }

        for (UINT32 i = 0; i < count; ++i)
        {
            activates[i]->Release();
        }
        ::CoTaskMemFree(activates);

        if (!opened)
        {
            errOut = std::string("failed initializing D3D11VA MFT for ") + CodecName(codecId);
            return false;
        }
        return true;
    }

    void Close()
    {
        if (m_mft)
        {
            m_mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            m_mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
            m_mft.Reset();
        }
        if (m_activate)
        {
            m_activate->ShutdownObject();
            m_activate.Reset();
        }
        m_stagingTex.Reset();
        m_stagingW = 0;
        m_stagingH = 0;
        m_dxgiMgr.Reset();
        m_context.Reset();
        m_device.Reset();
        m_csdCache.clear();
        m_csdSentWithFrame = false;
    }

    bool Flush()
    {
        if (!m_mft)
        {
            return false;
        }
        m_mft->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        m_csdSentWithFrame = false;
        return true;
    }

    struct DecodedFrame
    {
        uint32_t width{0};
        uint32_t height{0};
        uint64_t timestampUs{0};
        bool hwSurface{false};
        std::vector<uint8_t> nv12;
    };

    bool DecodeAccessUnit(
        const uint8_t* data,
        size_t len,
        uint64_t timestampUs,
        uint16_t flags,
        std::vector<DecodedFrame>& outFrames,
        uint64_t& decodeUsOut,
        std::string& errOut)
    {
        outFrames.clear();
        decodeUsOut = 0;
        if (!m_mft)
        {
            errOut = "decoder not opened";
            return false;
        }

        const auto t0 = std::chrono::steady_clock::now();

        if ((flags & kVideoFlagCsd) != 0 && len > 0)
        {
            // Cache codec config (SPS/PPS/VPS) for H.264/HEVC so it can be prepended to the first
            // access unit cleanly. Also feed CSD directly if stream already started.
            if (m_codecId == kCodecH264 || m_codecId == kCodecHevc)
            {
                if (m_csdCache.size() + len <= 256u * 1024u)
                {
                    m_csdCache.insert(m_csdCache.end(), data, data + len);
                }
                m_csdSentWithFrame = false;
                if ((flags & kVideoFlagEos) == 0)
                {
                    decodeUsOut = static_cast<uint64_t>(
                        std::chrono::duration_cast<std::chrono::microseconds>(
                            std::chrono::steady_clock::now() - t0).count());
                    return true;
                }
            }
        }

        if (len > 0 && (flags & kVideoFlagCsd) == 0)
        {
            std::vector<uint8_t> combined;
            const uint8_t* feedPtr = data;
            size_t feedLen = len;
            if (!m_csdCache.empty() && !m_csdSentWithFrame &&
                (m_codecId == kCodecH264 || m_codecId == kCodecHevc))
            {
                combined.reserve(m_csdCache.size() + len);
                combined.insert(combined.end(), m_csdCache.begin(), m_csdCache.end());
                combined.insert(combined.end(), data, data + len);
                feedPtr = combined.data();
                feedLen = combined.size();
                m_csdSentWithFrame = true;
            }

            ComPtr<IMFSample> inSample;
            ComPtr<IMFMediaBuffer> inBuf;
            if (FAILED(::MFCreateSample(&inSample)) ||
                FAILED(::MFCreateMemoryBuffer(static_cast<DWORD>(feedLen), &inBuf)))
            {
                errOut = "failed creating input IMFSample";
                return false;
            }
            BYTE* dst = nullptr;
            if (FAILED(inBuf->Lock(&dst, nullptr, nullptr)))
            {
                errOut = "failed locking input buffer";
                return false;
            }
            std::memcpy(dst, feedPtr, feedLen);
            inBuf->Unlock();
            inBuf->SetCurrentLength(static_cast<DWORD>(feedLen));
            inSample->AddBuffer(inBuf.Get());
            inSample->SetSampleTime(static_cast<LONGLONG>(timestampUs) * 10LL);
            if ((flags & kVideoFlagKeyframe) != 0)
            {
                inSample->SetUINT32(MFSampleExtension_CleanPoint, 1);
            }

            HRESULT hrIn = m_mft->ProcessInput(0, inSample.Get(), 0);
            if (hrIn == MF_E_NOTACCEPTING)
            {
                DrainOutputs(outFrames);
                hrIn = m_mft->ProcessInput(0, inSample.Get(), 0);
            }
            if (FAILED(hrIn))
            {
                std::ostringstream oss;
                oss << "ProcessInput failed hr=0x" << std::hex << hrIn;
                errOut = oss.str();
                return false;
            }
        }

        if ((flags & kVideoFlagEos) != 0)
        {
            m_mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
            m_mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
        }

        DrainOutputs(outFrames);

        decodeUsOut = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - t0).count());
        return true;
    }

    bool Drain(std::vector<DecodedFrame>& outFrames, uint64_t& decodeUsOut)
    {
        outFrames.clear();
        decodeUsOut = 0;
        if (!m_mft)
        {
            return false;
        }
        const auto t0 = std::chrono::steady_clock::now();
        m_mft->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
        m_mft->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
        DrainOutputs(outFrames);
        decodeUsOut = static_cast<uint64_t>(
            std::chrono::duration_cast<std::chrono::microseconds>(
                std::chrono::steady_clock::now() - t0).count());
        return true;
    }

    bool HwAccelerated() const { return m_hwAccelerated; }
    const std::string& MftName() const { return m_mftName; }
    const std::string& AdapterName() const { return m_adapterName; }
    uint32_t CodecId() const { return m_codecId; }

private:
    bool NegotiateOutputNv12(IMFTransform* mft)
    {
        for (DWORD idx = 0; idx < 32; ++idx)
        {
            ComPtr<IMFMediaType> outType;
            const HRESULT hr = mft->GetOutputAvailableType(0, idx, &outType);
            if (hr == MF_E_NO_MORE_TYPES)
            {
                break;
            }
            if (FAILED(hr) || !outType)
            {
                continue;
            }
            GUID sub{};
            if (SUCCEEDED(outType->GetGUID(MF_MT_SUBTYPE, &sub)) &&
                IsEqualGUID(sub, MFVideoFormat_NV12))
            {
                if (SUCCEEDED(mft->SetOutputType(0, outType.Get(), 0)))
                {
                    UpdateDimensionsFromType(outType.Get());
                    m_mftOutputInfo = {};
                    mft->GetOutputStreamInfo(0, &m_mftOutputInfo);
                    return true;
                }
            }
        }
        return false;
    }

    void UpdateDimensionsFromType(IMFMediaType* mt)
    {
        UINT32 w = 0, h = 0;
        if (SUCCEEDED(MFGetAttributeSize(mt, MF_MT_FRAME_SIZE, &w, &h)) && w > 0 && h > 0)
        {
            m_codedWidth = w;
            m_codedHeight = h;
            m_displayWidth = w;
            m_displayHeight = h;
        }
        MFVideoArea area{};
        UINT32 blobSz = 0;
        if (SUCCEEDED(mt->GetBlob(
                MF_MT_MINIMUM_DISPLAY_APERTURE,
                reinterpret_cast<UINT8*>(&area),
                sizeof(area),
                &blobSz)) &&
            blobSz == sizeof(area) && area.Area.cx > 0 && area.Area.cy > 0)
        {
            m_displayWidth = static_cast<uint32_t>(area.Area.cx);
            m_displayHeight = static_cast<uint32_t>(area.Area.cy);
        }
        // Keep even dimensions for YUV 4:2:0 NV12
        m_displayWidth &= ~1u;
        m_displayHeight &= ~1u;
    }

    bool EnsureStagingTexture(uint32_t texW, uint32_t texH)
    {
        if (m_stagingTex && m_stagingW == texW && m_stagingH == texH)
        {
            return true;
        }
        m_stagingTex.Reset();
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = texW;
        desc.Height = texH;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_NV12;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        if (FAILED(m_device->CreateTexture2D(&desc, nullptr, &m_stagingTex)) || !m_stagingTex)
        {
            return false;
        }
        m_stagingW = texW;
        m_stagingH = texH;
        return true;
    }

    void DrainOutputs(std::vector<DecodedFrame>& outFrames)
    {
        for (int iter = 0; iter < 64; ++iter)
        {
            MFT_OUTPUT_DATA_BUFFER outBuf{};
            outBuf.dwStreamID = 0;
            ComPtr<IMFSample> allocSample;
            const bool mftProvides =
                (m_mftOutputInfo.dwFlags &
                 (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
            if (!mftProvides)
            {
                const DWORD sz = std::max<DWORD>(
                    m_mftOutputInfo.cbSize,
                    static_cast<DWORD>(m_codedWidth * m_codedHeight * 3u / 2u));
                ComPtr<IMFMediaBuffer> mb;
                if (FAILED(::MFCreateSample(&allocSample)) ||
                    FAILED(::MFCreateMemoryBuffer(sz, &mb)))
                {
                    break;
                }
                allocSample->AddBuffer(mb.Get());
                outBuf.pSample = allocSample.Get();
            }

            DWORD status = 0;
            const HRESULT hr = m_mft->ProcessOutput(0, 1, &outBuf, &status);
            if (outBuf.pEvents)
            {
                outBuf.pEvents->Release();
                outBuf.pEvents = nullptr;
            }
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT)
            {
                break;
            }
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE)
            {
                if (!NegotiateOutputNv12(m_mft.Get()))
                {
                    break;
                }
                continue;
            }
            if (FAILED(hr))
            {
                break;
            }
            ComPtr<IMFSample> sample;
            if (mftProvides)
            {
                sample.Attach(outBuf.pSample);
            }
            else
            {
                sample = allocSample;
            }
            if (!sample)
            {
                continue;
            }

            DecodedFrame frame;
            if (ExtractNv12Frame(sample.Get(), frame))
            {
                outFrames.push_back(std::move(frame));
            }
        }
    }

    bool ExtractNv12Frame(IMFSample* sample, DecodedFrame& out)
    {
        LONGLONG sampleTime100ns = 0;
        if (SUCCEEDED(sample->GetSampleTime(&sampleTime100ns)) && sampleTime100ns > 0)
        {
            out.timestampUs = static_cast<uint64_t>(sampleTime100ns / 10LL);
        }

        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(sample->GetBufferByIndex(0, &buf)) || !buf)
        {
            return false;
        }

        const uint32_t w = m_displayWidth;
        const uint32_t h = m_displayHeight;
        if (w < 16 || h < 16 || w > 4096 || h > 2160)
        {
            return false;
        }
        const size_t yBytes = static_cast<size_t>(w) * h;
        const size_t uvBytes = static_cast<size_t>(w) * (h / 2);
        out.width = w;
        out.height = h;
        out.nv12.resize(yBytes + uvBytes);

        // Preferred D3D11VA hardware surface path
        ComPtr<IMFDXGIBuffer> dxgiBuf;
        if (SUCCEEDED(buf.As(&dxgiBuf)) && dxgiBuf)
        {
            ComPtr<ID3D11Texture2D> gpuTex;
            UINT subIdx = 0;
            if (SUCCEEDED(dxgiBuf->GetResource(IID_PPV_ARGS(&gpuTex))) &&
                gpuTex && SUCCEEDED(dxgiBuf->GetSubresourceIndex(&subIdx)))
            {
                D3D11_TEXTURE2D_DESC td{};
                gpuTex->GetDesc(&td);
                if (td.Format == DXGI_FORMAT_NV12 && td.Width >= w && td.Height >= h &&
                    EnsureStagingTexture(td.Width, td.Height))
                {
                    m_context->CopySubresourceRegion(
                        m_stagingTex.Get(), 0, 0, 0, 0, gpuTex.Get(), subIdx, nullptr);
                    D3D11_MAPPED_SUBRESOURCE mapped{};
                    if (SUCCEEDED(m_context->Map(m_stagingTex.Get(), 0, D3D11_MAP_READ, 0, &mapped)))
                    {
                        const uint8_t* srcY = static_cast<const uint8_t*>(mapped.pData);
                        const uint8_t* srcUV = srcY + static_cast<size_t>(mapped.RowPitch) * td.Height;
                        uint8_t* dstY = out.nv12.data();
                        uint8_t* dstUV = dstY + yBytes;
                        for (uint32_t row = 0; row < h; ++row)
                        {
                            std::memcpy(dstY + static_cast<size_t>(row) * w,
                                        srcY + static_cast<size_t>(row) * mapped.RowPitch, w);
                        }
                        for (uint32_t row = 0; row < h / 2; ++row)
                        {
                            std::memcpy(dstUV + static_cast<size_t>(row) * w,
                                        srcUV + static_cast<size_t>(row) * mapped.RowPitch, w);
                        }
                        m_context->Unmap(m_stagingTex.Get(), 0);
                        out.hwSurface = true;
                        return true;
                    }
                }
            }
        }

        // Fallback: IMF2DBuffer or contiguous IMFMediaBuffer
        ComPtr<IMF2DBuffer> buf2d;
        if (SUCCEEDED(buf.As(&buf2d)) && buf2d)
        {
            BYTE* scan0 = nullptr;
            LONG pitch = 0;
            if (SUCCEEDED(buf2d->Lock2D(&scan0, &pitch)) && scan0 && pitch >= static_cast<LONG>(w))
            {
                const uint32_t uvRowStart = std::max(m_codedHeight, h);
                const uint8_t* srcY = scan0;
                const uint8_t* srcUV = srcY + static_cast<size_t>(pitch) * uvRowStart;
                uint8_t* dstY = out.nv12.data();
                uint8_t* dstUV = dstY + yBytes;
                for (uint32_t row = 0; row < h; ++row)
                {
                    std::memcpy(dstY + static_cast<size_t>(row) * w,
                                srcY + static_cast<size_t>(row) * pitch, w);
                }
                for (uint32_t row = 0; row < h / 2; ++row)
                {
                    std::memcpy(dstUV + static_cast<size_t>(row) * w,
                                srcUV + static_cast<size_t>(row) * pitch, w);
                }
                buf2d->Unlock2D();
                out.hwSurface = false;
                return true;
            }
        }

        ComPtr<IMFMediaBuffer> contig;
        if (SUCCEEDED(sample->ConvertToContiguousBuffer(&contig)) && contig)
        {
            BYTE* raw = nullptr;
            DWORD rawLen = 0;
            if (SUCCEEDED(contig->Lock(&raw, nullptr, &rawLen)) && raw)
            {
                const uint32_t stride = std::max(m_codedWidth, w);
                const uint32_t planeH = std::max(m_codedHeight, h);
                if (rawLen >= static_cast<size_t>(stride) * planeH + static_cast<size_t>(stride) * (h / 2))
                {
                    const uint8_t* srcY = raw;
                    const uint8_t* srcUV = raw + static_cast<size_t>(stride) * planeH;
                    uint8_t* dstY = out.nv12.data();
                    uint8_t* dstUV = dstY + yBytes;
                    for (uint32_t row = 0; row < h; ++row)
                    {
                        std::memcpy(dstY + static_cast<size_t>(row) * w,
                                    srcY + static_cast<size_t>(row) * stride, w);
                    }
                    for (uint32_t row = 0; row < h / 2; ++row)
                    {
                        std::memcpy(dstUV + static_cast<size_t>(row) * w,
                                    srcUV + static_cast<size_t>(row) * stride, w);
                    }
                    contig->Unlock();
                    out.hwSurface = false;
                    return true;
                }
                contig->Unlock();
            }
        }
        return false;
    }

    uint32_t m_codecId{0};
    uint32_t m_displayWidth{0};
    uint32_t m_displayHeight{0};
    uint32_t m_codedWidth{0};
    uint32_t m_codedHeight{0};
    bool m_hwAccelerated{false};
    std::string m_mftName;
    std::string m_adapterName;

    ComPtr<ID3D11Device> m_device;
    ComPtr<ID3D11DeviceContext> m_context;
    ComPtr<IMFDXGIDeviceManager> m_dxgiMgr;
    ComPtr<IMFActivate> m_activate;
    ComPtr<IMFTransform> m_mft;
    MFT_OUTPUT_STREAM_INFO m_mftOutputInfo{};

    ComPtr<ID3D11Texture2D> m_stagingTex;
    uint32_t m_stagingW{0};
    uint32_t m_stagingH{0};

    std::vector<uint8_t> m_csdCache;
    bool m_csdSentWithFrame{false};
};

}  // namespace

VideoDecodeServer::VideoDecodeServer(std::wstring pipeName)
    : m_pipeName(std::move(pipeName))
{
    ProbeCapabilities();
}

VideoDecodeServer::~VideoDecodeServer()
{
    Stop();
}

void VideoDecodeServer::ProbeCapabilities()
{
    VideoDecoderCaps caps;
    D3D_FEATURE_LEVEL fl{};
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    if (SUCCEEDED(::D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, &dev, &fl, &ctx)) && dev)
    {
        ComPtr<IDXGIDevice> dxgiDev;
        ComPtr<IDXGIAdapter> adapter;
        if (SUCCEEDED(dev.As(&dxgiDev)) && dxgiDev &&
            SUCCEEDED(dxgiDev->GetAdapter(&adapter)) && adapter)
        {
            DXGI_ADAPTER_DESC desc{};
            if (SUCCEEDED(adapter->GetDesc(&desc)))
            {
                caps.adapterName = WideToUtf8(desc.Description);
            }
        }

        UINT resetToken = 0;
        ComPtr<IMFDXGIDeviceManager> dxgiMgr;
        if (SUCCEEDED(::MFCreateDXGIDeviceManager(&resetToken, &dxgiMgr)) && dxgiMgr)
        {
            dxgiMgr->ResetDevice(dev.Get(), resetToken);
        }

        auto probeOne = [&](const GUID& subtype, bool& outHw, std::string& outName) {
            MFT_REGISTER_TYPE_INFO inType{MFMediaType_Video, subtype};
            IMFActivate** acts = nullptr;
            UINT32 cnt = 0;
            const UINT32 flags = MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_SORTANDFILTER;
            if (FAILED(::MFTEnumEx(MFT_CATEGORY_VIDEO_DECODER, flags, &inType, nullptr, &acts, &cnt)) || !acts)
            {
                return;
            }
            for (UINT32 i = 0; i < cnt; ++i)
            {
                if (!outHw)
                {
                    LPWSTR n = nullptr;
                    UINT32 nl = 0;
                    std::string friendly;
                    if (SUCCEEDED(acts[i]->GetAllocatedString(MFT_FRIENDLY_NAME_Attribute, &n, &nl)) && n)
                    {
                        friendly = WideToUtf8(n);
                        ::CoTaskMemFree(n);
                    }
                    ComPtr<IMFTransform> mft;
                    if (SUCCEEDED(acts[i]->ActivateObject(IID_PPV_ARGS(&mft))) && mft)
                    {
                        UINT32 aware = 0;
                        ComPtr<IMFAttributes> attrs;
                        if (SUCCEEDED(mft->GetAttributes(&attrs)) && attrs)
                        {
                            attrs->GetUINT32(MF_SA_D3D11_AWARE, &aware);
                        }
                        if (aware != 0 && dxgiMgr &&
                            SUCCEEDED(mft->ProcessMessage(
                                MFT_MESSAGE_SET_D3D_MANAGER,
                                reinterpret_cast<ULONG_PTR>(dxgiMgr.Get()))))
                        {
                            outHw = true;
                            outName = friendly;
                        }
                        acts[i]->ShutdownObject();
                    }
                }
                acts[i]->Release();
            }
            ::CoTaskMemFree(acts);
        };

        probeOne(MFVideoFormat_H264, caps.h264Hw, caps.h264Mft);
        probeOne(MFVideoFormat_HEVC, caps.hevcHw, caps.hevcMft);
        probeOne(MFVideoFormat_VP90, caps.vp9Hw, caps.vp9Mft);
        probeOne(MFVideoFormat_AV1, caps.av1Hw, caps.av1Mft);
    }

    std::lock_guard lock(m_capsMutex);
    m_caps = std::move(caps);
}

void VideoDecodeServer::Start()
{
    m_stop.store(false, std::memory_order_release);
    m_stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_acceptThread = std::thread([this] { AcceptLoop(); });
}

void VideoDecodeServer::Stop()
{
    m_stop.store(true, std::memory_order_release);
    if (m_stopEvent)
    {
        ::SetEvent(m_stopEvent);
    }
    if (m_acceptThread.joinable())
    {
        m_acceptThread.join();
    }
    if (m_stopEvent)
    {
        ::CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
}

VideoDecoderCaps VideoDecodeServer::Caps() const
{
    std::lock_guard lock(m_capsMutex);
    return m_caps;
}

VideoDecodeStats VideoDecodeServer::Stats() const
{
    std::lock_guard lock(m_statsMutex);
    return m_stats;
}

void VideoDecodeServer::ResetStats()
{
    std::lock_guard lock(m_statsMutex);
    const uint64_t active = m_stats.activeSessions;
    m_stats = {};
    m_stats.activeSessions = active;
}

void VideoDecodeServer::AcceptLoop()
{
    while (!m_stop.load(std::memory_order_acquire))
    {
        HANDLE pipe = ::CreateNamedPipeW(
            m_pipeName.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES,
            kPipeBufSize,
            kPipeBufSize,
            0,
            nullptr);
        if (pipe == INVALID_HANDLE_VALUE)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            continue;
        }

        HANDLE connEvt = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        OVERLAPPED ov{};
        ov.hEvent = connEvt;
        bool connected = false;
        if (::ConnectNamedPipe(pipe, &ov))
        {
            connected = true;
        }
        else
        {
            const DWORD err = ::GetLastError();
            if (err == ERROR_PIPE_CONNECTED)
            {
                connected = true;
            }
            else if (err == ERROR_IO_PENDING)
            {
                HANDLE waits[2] = {connEvt, m_stopEvent};
                const DWORD w = ::WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0)
                {
                    DWORD dummy = 0;
                    connected = ::GetOverlappedResult(pipe, &ov, &dummy, FALSE) != FALSE;
                }
                else
                {
                    ::CancelIoEx(pipe, &ov);
                }
            }
        }
        ::CloseHandle(connEvt);

        if (!connected || m_stop.load(std::memory_order_acquire))
        {
            ::CloseHandle(pipe);
            continue;
        }

        std::thread([this, pipe] { HandleClient(pipe); }).detach();
    }
}

void VideoDecodeServer::HandleClient(HANDLE pipe)
{
    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    {
        std::lock_guard lock(m_statsMutex);
        ++m_stats.totalSessions;
        ++m_stats.activeSessions;
    }

    D3D11DecoderSession session;
    std::vector<uint8_t> inBuf;
    std::vector<D3D11DecoderSession::DecodedFrame> frames;

    while (!m_stop.load(std::memory_order_acquire))
    {
        WsaVideoMsgHeader hdr{};
        if (!PipeReadAll(pipe, &hdr, sizeof(hdr), m_stop))
        {
            break;
        }
        if (hdr.magic != kVideoMagic || hdr.payloadLen > kMaxVideoInputBytes)
        {
            SendVideoError(pipe, "invalid video protocol header or payload too large", 1, m_stop);
            break;
        }
        inBuf.resize(hdr.payloadLen);
        if (hdr.payloadLen > 0 && !PipeReadAll(pipe, inBuf.data(), hdr.payloadLen, m_stop))
        {
            break;
        }

        if (hdr.cmd == kVideoCmdOpen)
        {
            std::string err;
            if (!session.Open(hdr.aux, hdr.width, hdr.height, err))
            {
                SendVideoError(pipe, err, 2, m_stop);
                continue;
            }
            {
                std::lock_guard lock(m_statsMutex);
                m_stats.lastCodec = CodecName(session.CodecId());
                m_stats.lastMftName = session.MftName();
            }
            std::ostringstream js;
            js << "{\"hw\":" << (session.HwAccelerated() ? "true" : "false")
               << ",\"codec\":\"" << CodecName(session.CodecId()) << "\""
               << ",\"mft\":\"" << EscapeJson(session.MftName()) << "\""
               << ",\"adapter\":\"" << EscapeJson(session.AdapterName()) << "\"}";
            const std::string body = js.str();
            WsaVideoMsgHeader resp{};
            resp.magic = kVideoMagic;
            resp.cmd = kVideoRespOpenOk;
            resp.flags = session.HwAccelerated() ? kVideoFlagHwAccel : 0;
            resp.width = hdr.width;
            resp.height = hdr.height;
            resp.payloadLen = static_cast<uint32_t>(body.size());
            if (!SendVideoMsg(pipe, resp, body.data(), m_stop))
            {
                break;
            }
        }
        else if (hdr.cmd == kVideoCmdDecode || hdr.cmd == kVideoCmdDrain)
        {
            uint64_t decodeUs = 0;
            std::string err;
            bool ok = false;
            if (hdr.cmd == kVideoCmdDecode)
            {
                ok = session.DecodeAccessUnit(
                    inBuf.data(), inBuf.size(), hdr.timestampUs, hdr.flags, frames, decodeUs, err);
            }
            else
            {
                ok = session.Drain(frames, decodeUs);
                if (!ok) err = "drain failed";
            }

            if (!ok)
            {
                SendVideoError(pipe, err, 3, m_stop);
                continue;
            }

            bool sendOk = true;
            uint64_t hwCount = 0;
            uint64_t swCount = 0;
            for (const auto& f : frames)
            {
                WsaVideoMsgHeader fh{};
                fh.magic = kVideoMagic;
                fh.cmd = kVideoRespFrame;
                fh.flags = f.hwSurface ? kVideoFlagHwAccel : 0;
                fh.width = f.width;
                fh.height = f.height;
                fh.timestampUs = f.timestampUs;
                fh.payloadLen = static_cast<uint32_t>(f.nv12.size());
                fh.aux = f.width;
                if (!SendVideoMsg(pipe, fh, f.nv12.data(), m_stop))
                {
                    sendOk = false;
                    break;
                }
                if (f.hwSurface) ++hwCount; else ++swCount;
            }
            if (!sendOk)
            {
                break;
            }

            if (!frames.empty() || decodeUs > 0)
            {
                std::lock_guard lock(m_statsMutex);
                m_stats.totalFramesDecoded += frames.size();
                m_stats.hwSurfaceFrames += hwCount;
                m_stats.swFallbackFrames += swCount;
                m_stats.totalHostDecodeUs += decodeUs;
                if (!frames.empty())
                {
                    m_stats.lastWidth = frames.back().width;
                    m_stats.lastHeight = frames.back().height;
                    switch (session.CodecId())
                    {
                        case kCodecH264: m_stats.h264Frames += frames.size(); break;
                        case kCodecHevc: m_stats.hevcFrames += frames.size(); break;
                        case kCodecVp9: m_stats.vp9Frames += frames.size(); break;
                        case kCodecAv1: m_stats.av1Frames += frames.size(); break;
                        default: break;
                    }
                }
            }

            WsaVideoMsgHeader done{};
            done.magic = kVideoMagic;
            done.cmd = kVideoRespDone;
            done.flags = session.HwAccelerated() ? kVideoFlagHwAccel : 0;
            done.aux = static_cast<uint32_t>(frames.size());
            if (!SendVideoMsg(pipe, done, nullptr, m_stop))
            {
                break;
            }
        }
        else if (hdr.cmd == kVideoCmdFlush)
        {
            session.Flush();
            WsaVideoMsgHeader done{};
            done.magic = kVideoMagic;
            done.cmd = kVideoRespDone;
            if (!SendVideoMsg(pipe, done, nullptr, m_stop))
            {
                break;
            }
        }
        else if (hdr.cmd == kVideoCmdClose)
        {
            session.Close();
            WsaVideoMsgHeader done{};
            done.magic = kVideoMagic;
            done.cmd = kVideoRespDone;
            SendVideoMsg(pipe, done, nullptr, m_stop);
            break;
        }
        else
        {
            SendVideoError(pipe, "unknown video command", 4, m_stop);
        }
    }

    session.Close();
    ::DisconnectNamedPipe(pipe);
    ::CloseHandle(pipe);
    {
        std::lock_guard lock(m_statsMutex);
        if (m_stats.activeSessions > 0) --m_stats.activeSessions;
    }
    ::CoUninitialize();
}

}  // namespace wsa::media
