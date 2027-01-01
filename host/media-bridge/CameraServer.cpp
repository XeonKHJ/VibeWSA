#include "CameraServer.h"
#include "MediaProtocol.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <sstream>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace wsa::media
{
namespace
{

constexpr DWORD kCamPipeBufSize = 2u * 1024u * 1024u;

std::string WideToUtf8(const wchar_t* ws)
{
    if (!ws || !*ws) return {};
    const int n = ::WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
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
    if (!evt) return false;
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
        if (!::ReadFile(pipe, p + gotTotal, want, &got, &ov))
        {
            const DWORD err = ::GetLastError();
            if (err == ERROR_IO_PENDING)
            {
                while (!stop.load(std::memory_order_acquire))
                {
                    const DWORD w = ::WaitForSingleObject(evt, 250);
                    if (w == WAIT_OBJECT_0) break;
                    if (w != WAIT_TIMEOUT)
                    {
                        ::CancelIoEx(pipe, &ov);
                        ::CloseHandle(evt);
                        return false;
                    }
                }
                if (stop.load(std::memory_order_acquire) ||
                    !::GetOverlappedResult(pipe, &ov, &got, FALSE))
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
    if (!evt) return false;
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
        if (!::WriteFile(pipe, p + sentTotal, chunk, &written, &ov))
        {
            const DWORD err = ::GetLastError();
            if (err == ERROR_IO_PENDING)
            {
                const DWORD w = ::WaitForSingleObject(evt, 10000);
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

bool SendCamMsg(
    HANDLE pipe,
    const WsaCameraMsgHeader& hdr,
    const void* payload,
    const std::atomic<bool>& stop)
{
    if (!PipeWriteAll(pipe, &hdr, sizeof(hdr), stop)) return false;
    if (hdr.payloadLen > 0 && payload != nullptr)
    {
        return PipeWriteAll(pipe, payload, hdr.payloadLen, stop);
    }
    return true;
}

bool SendCamError(HANDLE pipe, const std::string& err, const std::atomic<bool>& stop)
{
    WsaCameraMsgHeader hdr{};
    hdr.magic = kCameraMagic;
    hdr.cmd = kCamRespError;
    hdr.payloadLen = static_cast<uint32_t>(err.size());
    return SendCamMsg(pipe, hdr, err.data(), stop);
}

// Deterministic animated SMPTE color bars + moving indicator block in tight NV12.
void RenderSyntheticNv12(uint32_t width, uint32_t height, uint32_t frameSeq, std::vector<uint8_t>& out)
{
    const size_t ySize = static_cast<size_t>(width) * height;
    const size_t uvSize = static_cast<size_t>(width) * (height / 2);
    out.resize(ySize + uvSize);

    // 8 standard BT.601 SMPTE color bars: White, Yellow, Cyan, Green, Magenta, Red, Blue, DarkGray
    static constexpr uint8_t kBarY[8] = {235, 210, 170, 145, 106, 81, 41, 28};
    static constexpr uint8_t kBarU[8] = {128, 16, 166, 54, 202, 90, 240, 128};
    static constexpr uint8_t kBarV[8] = {128, 146, 16, 34, 222, 240, 110, 128};

    const uint32_t splitY = (height * 3u) / 4u;
    const uint32_t boxSize = std::max<uint32_t>(32u, std::min(width, height) / 8u);
    const uint32_t boxX = (width > boxSize) ? ((frameSeq * 11u) % (width - boxSize)) : 0u;
    const uint32_t boxY = (height / 2u > boxSize / 2u) ? (height / 2u - boxSize / 2u) : 0u;

    uint8_t* yPlane = out.data();
    uint8_t* uvPlane = out.data() + ySize;

    for (uint32_t y = 0; y < height; ++y)
    {
        uint8_t* row = yPlane + static_cast<size_t>(y) * width;
        if (y < splitY)
        {
            for (uint32_t x = 0; x < width; ++x)
            {
                const uint32_t bar = std::min<uint32_t>(7u, (x * 8u) / width);
                uint8_t yv = kBarY[bar];
                if (x >= boxX && x < boxX + boxSize && y >= boxY && y < boxY + boxSize)
                {
                    yv = ((x + y + frameSeq * 4u) & 16u) ? 245u : 45u;
                }
                row[x] = yv;
            }
        }
        else
        {
            // Bottom gradient strip that scrolls smoothly across frames
            for (uint32_t x = 0; x < width; ++x)
            {
                row[x] = static_cast<uint8_t>(24u + (((x + frameSeq * 7u) * 200u) / width) % 200u);
            }
        }
    }

    for (uint32_t cy = 0; cy < height / 2; ++cy)
    {
        uint8_t* uvRow = uvPlane + static_cast<size_t>(cy) * width;
        const uint32_t y = cy * 2u;
        if (y < splitY)
        {
            for (uint32_t cx = 0; cx < width / 2; ++cx)
            {
                const uint32_t x = cx * 2u;
                const uint32_t bar = std::min<uint32_t>(7u, (x * 8u) / width);
                uint8_t u = kBarU[bar];
                uint8_t v = kBarV[bar];
                if (x >= boxX && x < boxX + boxSize && y >= boxY && y < boxY + boxSize)
                {
                    u = static_cast<uint8_t>(64u + ((frameSeq * 11u) & 127u));
                    v = static_cast<uint8_t>(192u - ((frameSeq * 7u) & 127u));
                }
                uvRow[cx * 2u] = u;
                uvRow[cx * 2u + 1u] = v;
            }
        }
        else
        {
            for (uint32_t cx = 0; cx < width / 2; ++cx)
            {
                const uint32_t phase = (cx * 2u + frameSeq * 6u) % width;
                uvRow[cx * 2u] = static_cast<uint8_t>(64u + (phase * 128u) / width);
                uvRow[cx * 2u + 1u] = static_cast<uint8_t>(192u - (phase * 128u) / width);
            }
        }
    }
}

class PhysicalCaptureSession
{
public:
    ~PhysicalCaptureSession() { Stop(); }

    bool Start(uint32_t reqW, uint32_t reqH, std::string& deviceNameOut, std::string& errOut)
    {
        Stop();
        ComPtr<IMFAttributes> attr;
        if (FAILED(::MFCreateAttributes(&attr, 1)) ||
            FAILED(attr->SetGUID(
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID)))
        {
            errOut = "MFCreateAttributes failed";
            return false;
        }
        IMFActivate** cams = nullptr;
        UINT32 count = 0;
        HRESULT hr = ::MFEnumDeviceSources(attr.Get(), &cams, &count);
        if (FAILED(hr) || count == 0 || !cams)
        {
            errOut = "no physical Windows webcam detected";
            return false;
        }

        bool started = false;
        for (UINT32 i = 0; i < count && !started; ++i)
        {
            LPWSTR nm = nullptr;
            UINT32 nl = 0;
            std::string friendly = "Windows Camera";
            if (SUCCEEDED(cams[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &nm, &nl)) && nm)
            {
                friendly = WideToUtf8(nm);
                ::CoTaskMemFree(nm);
            }

            ComPtr<IMFMediaSource> src;
            if (FAILED(cams[i]->ActivateObject(IID_PPV_ARGS(&src))) || !src)
            {
                continue;
            }

            ComPtr<IMFAttributes> rdrAttr;
            ::MFCreateAttributes(&rdrAttr, 2);
            rdrAttr->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
            rdrAttr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);

            ComPtr<IMFSourceReader> rdr;
            if (FAILED(::MFCreateSourceReaderFromMediaSource(src.Get(), rdrAttr.Get(), &rdr)) || !rdr)
            {
                src->Shutdown();
                continue;
            }

            ComPtr<IMFMediaType> desired;
            ::MFCreateMediaType(&desired);
            desired->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            desired->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
            MFSetAttributeSize(desired.Get(), MF_MT_FRAME_SIZE, reqW, reqH);

            HRESULT hrSet = rdr->SetCurrentMediaType(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, desired.Get());
            if (FAILED(hrSet))
            {
                // Retry without forcing exact size; accept native NV12 size
                ComPtr<IMFMediaType> nv12Only;
                ::MFCreateMediaType(&nv12Only);
                nv12Only->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
                nv12Only->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
                hrSet = rdr->SetCurrentMediaType(
                    static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), nullptr, nv12Only.Get());
            }
            if (FAILED(hrSet))
            {
                src->Shutdown();
                continue;
            }

            ComPtr<IMFMediaType> actual;
            UINT32 actualW = reqW, actualH = reqH;
            if (SUCCEEDED(rdr->GetCurrentMediaType(
                    static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), &actual)) && actual)
            {
                MFGetAttributeSize(actual.Get(), MF_MT_FRAME_SIZE, &actualW, &actualH);
                UINT32 strideVal = 0;
                if (SUCCEEDED(actual->GetUINT32(MF_MT_DEFAULT_STRIDE, &strideVal)))
                {
                    m_stride = static_cast<int32_t>(strideVal);
                }
                else
                {
                    m_stride = static_cast<int32_t>(actualW);
                }
            }
            else
            {
                m_stride = static_cast<int32_t>(actualW);
            }

            m_source = src;
            m_reader = rdr;
            m_width = actualW;
            m_height = actualH;
            m_deviceName = friendly;
            deviceNameOut = friendly;
            started = true;
        }

        for (UINT32 i = 0; i < count; ++i)
        {
            cams[i]->Release();
        }
        ::CoTaskMemFree(cams);

        if (!started)
        {
            errOut = "failed opening Windows Media Foundation webcam";
            return false;
        }
        return true;
    }

    bool GrabNv12(std::vector<uint8_t>& out, uint32_t& wOut, uint32_t& hOut, std::string& errOut)
    {
        if (!m_reader)
        {
            errOut = "physical reader not started";
            return false;
        }

        for (int attempt = 0; attempt < 25; ++attempt)
        {
            DWORD streamIdx = 0;
            DWORD flags = 0;
            LONGLONG ts = 0;
            ComPtr<IMFSample> sample;
            const HRESULT hr = m_reader->ReadSample(
                static_cast<DWORD>(MF_SOURCE_READER_FIRST_VIDEO_STREAM), 0, &streamIdx, &flags, &ts, &sample);
            if (FAILED(hr))
            {
                std::ostringstream oss;
                oss << "ReadSample failed hr=0x" << std::hex << hr;
                errOut = oss.str();
                return false;
            }
            if (!sample)
            {
                continue;
            }
            ComPtr<IMFMediaBuffer> buf;
            if (FAILED(sample->ConvertToContiguousBuffer(&buf)) || !buf)
            {
                continue;
            }
            BYTE* raw = nullptr;
            DWORD rawLen = 0;
            if (FAILED(buf->Lock(&raw, nullptr, &rawLen)) || !raw)
            {
                continue;
            }

            const uint32_t w = m_width;
            const uint32_t h = m_height;
            const uint32_t absStride = static_cast<uint32_t>(std::abs(m_stride));
            const uint32_t srcStride = (absStride >= w) ? absStride : w;
            const size_t yBytes = static_cast<size_t>(w) * h;
            const size_t uvBytes = static_cast<size_t>(w) * (h / 2);
            const size_t needed = static_cast<size_t>(srcStride) * h + static_cast<size_t>(srcStride) * (h / 2);

            if (rawLen >= needed)
            {
                out.resize(yBytes + uvBytes);
                uint8_t* dstY = out.data();
                uint8_t* dstUV = dstY + yBytes;
                const uint8_t* srcY = raw;
                const uint8_t* srcUV = raw + static_cast<size_t>(srcStride) * h;
                for (uint32_t row = 0; row < h; ++row)
                {
                    std::memcpy(dstY + static_cast<size_t>(row) * w,
                                srcY + static_cast<size_t>(row) * srcStride, w);
                }
                for (uint32_t row = 0; row < h / 2; ++row)
                {
                    std::memcpy(dstUV + static_cast<size_t>(row) * w,
                                srcUV + static_cast<size_t>(row) * srcStride, w);
                }
                buf->Unlock();
                wOut = w;
                hOut = h;
                return true;
            }
            buf->Unlock();
        }
        errOut = "timed out waiting for non-empty webcam sample";
        return false;
    }

    void Stop()
    {
        m_reader.Reset();
        if (m_source)
        {
            m_source->Shutdown();
            m_source.Reset();
        }
        m_width = 0;
        m_height = 0;
        m_stride = 0;
        m_deviceName.clear();
    }

    uint32_t Width() const { return m_width; }
    uint32_t Height() const { return m_height; }
    const std::string& DeviceName() const { return m_deviceName; }

private:
    ComPtr<IMFMediaSource> m_source;
    ComPtr<IMFSourceReader> m_reader;
    uint32_t m_width{0};
    uint32_t m_height{0};
    int32_t m_stride{0};
    std::string m_deviceName;
};

// Simple bilinear-free nearest-neighbor NV12 resize when physical webcam returns a slightly
// different native resolution than the guest HAL requested.
void ScaleNv12IfNeeded(
    const std::vector<uint8_t>& src,
    uint32_t srcW,
    uint32_t srcH,
    uint32_t dstW,
    uint32_t dstH,
    std::vector<uint8_t>& dst)
{
    if (srcW == dstW && srcH == dstH)
    {
        dst = src;
        return;
    }
    const size_t ySize = static_cast<size_t>(dstW) * dstH;
    const size_t uvSize = static_cast<size_t>(dstW) * (dstH / 2);
    dst.resize(ySize + uvSize);
    const uint8_t* srcY = src.data();
    const uint8_t* srcUV = src.data() + static_cast<size_t>(srcW) * srcH;
    uint8_t* dstY = dst.data();
    uint8_t* dstUV = dst.data() + ySize;

    for (uint32_t y = 0; y < dstH; ++y)
    {
        const uint32_t sy = (y * srcH) / dstH;
        const uint8_t* sRow = srcY + static_cast<size_t>(sy) * srcW;
        uint8_t* dRow = dstY + static_cast<size_t>(y) * dstW;
        for (uint32_t x = 0; x < dstW; ++x)
        {
            dRow[x] = sRow[(x * srcW) / dstW];
        }
    }
    const uint32_t srcChH = srcH / 2;
    const uint32_t srcChW = srcW / 2;
    const uint32_t dstChH = dstH / 2;
    const uint32_t dstChW = dstW / 2;
    for (uint32_t cy = 0; cy < dstChH; ++cy)
    {
        const uint32_t scy = (cy * srcChH) / dstChH;
        const uint8_t* sRow = srcUV + static_cast<size_t>(scy) * srcW;
        uint8_t* dRow = dstUV + static_cast<size_t>(cy) * dstW;
        for (uint32_t cx = 0; cx < dstChW; ++cx)
        {
            const uint32_t scx = (cx * srcChW) / dstChW;
            dRow[cx * 2u] = sRow[scx * 2u];
            dRow[cx * 2u + 1u] = sRow[scx * 2u + 1u];
        }
    }
}

std::string ModeToStr(CameraMode m)
{
    switch (m)
    {
        case CameraMode::Auto: return "auto";
        case CameraMode::Physical: return "physical";
        case CameraMode::Synthetic: return "synthetic";
        case CameraMode::Disabled: return "disabled";
        default: return "auto";
    }
}

}  // namespace

std::vector<PhysicalCameraInfo> CameraServer::EnumeratePhysicalCameras()
{
    std::vector<PhysicalCameraInfo> out;
    ComPtr<IMFAttributes> attr;
    if (FAILED(::MFCreateAttributes(&attr, 1)) ||
        FAILED(attr->SetGUID(
            MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE,
            MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID)))
    {
        return out;
    }
    IMFActivate** cams = nullptr;
    UINT32 count = 0;
    if (FAILED(::MFEnumDeviceSources(attr.Get(), &cams, &count)) || !cams)
    {
        return out;
    }
    for (UINT32 i = 0; i < count; ++i)
    {
        PhysicalCameraInfo info;
        LPWSTR s = nullptr;
        UINT32 sl = 0;
        if (SUCCEEDED(cams[i]->GetAllocatedString(MF_DEVSOURCE_ATTRIBUTE_FRIENDLY_NAME, &s, &sl)) && s)
        {
            info.friendlyName = WideToUtf8(s);
            ::CoTaskMemFree(s);
        }
        s = nullptr;
        if (SUCCEEDED(cams[i]->GetAllocatedString(
                MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_SYMBOLIC_LINK, &s, &sl)) && s)
        {
            info.symbolicLink = WideToUtf8(s);
            ::CoTaskMemFree(s);
        }
        out.push_back(std::move(info));
        cams[i]->Release();
    }
    ::CoTaskMemFree(cams);
    return out;
}

CameraServer::CameraServer(std::wstring pipeName, CameraMode initialMode)
    : m_pipeName(std::move(pipeName)), m_mode(initialMode)
{
    m_cachedCameras = EnumeratePhysicalCameras();
}

CameraServer::~CameraServer()
{
    Stop();
}

void CameraServer::Start()
{
    m_stop.store(false, std::memory_order_release);
    m_stopEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    m_acceptThread = std::thread([this] { AcceptLoop(); });
}

void CameraServer::Stop()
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
    for (int i = 0; i < 50 && m_activeClients.load(std::memory_order_acquire) > 0; ++i)
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    if (m_stopEvent)
    {
        ::CloseHandle(m_stopEvent);
        m_stopEvent = nullptr;
    }
}

bool CameraServer::SetMode(const std::string& modeStr)
{
    CameraMode parsed{};
    if (modeStr == "auto") parsed = CameraMode::Auto;
    else if (modeStr == "physical") parsed = CameraMode::Physical;
    else if (modeStr == "synthetic") parsed = CameraMode::Synthetic;
    else if (modeStr == "disabled") parsed = CameraMode::Disabled;
    else return false;

    std::lock_guard lock(m_mutex);
    m_mode = parsed;
    m_cachedCameras = EnumeratePhysicalCameras();
    return true;
}

std::string CameraServer::ModeString() const
{
    std::lock_guard lock(m_mutex);
    return ModeToStr(m_mode);
}

CameraStatusSnapshot CameraServer::Snapshot() const
{
    std::lock_guard lock(m_mutex);
    CameraStatusSnapshot s;
    s.mode = ModeToStr(m_mode);
    s.physicalCameras = m_cachedCameras;
    s.activeStreaming = m_activeStreaming;
    s.activeSource = m_activeSource;
    s.activeDeviceName = m_activeDeviceName;
    s.activeWidth = m_activeWidth;
    s.activeHeight = m_activeHeight;
    s.physicalFrames = m_physicalFrames;
    s.syntheticFrames = m_syntheticFrames;
    s.lastError = m_lastError;
    return s;
}

void CameraServer::ResetStats()
{
    std::lock_guard lock(m_mutex);
    m_physicalFrames = 0;
    m_syntheticFrames = 0;
    m_lastError.clear();
}

void CameraServer::AcceptLoop()
{
    while (!m_stop.load(std::memory_order_acquire))
    {
        HANDLE pipe = ::CreateNamedPipeW(
            m_pipeName.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES,
            kCamPipeBufSize,
            kCamPipeBufSize,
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

        constexpr int kMaxConcurrentClients = 8;
        if (m_activeClients.load(std::memory_order_acquire) >= kMaxConcurrentClients)
        {
            SendCamError(pipe, "too many concurrent camera clients", m_stop);
            ::DisconnectNamedPipe(pipe);
            ::CloseHandle(pipe);
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            continue;
        }

        m_activeClients.fetch_add(1, std::memory_order_acq_rel);
        std::thread([this, pipe] { HandleClient(pipe); }).detach();
    }
}

void CameraServer::HandleClient(HANDLE pipe)
{
    struct ClientCountGuard
    {
        std::atomic<int>& counter;
        ~ClientCountGuard() { counter.fetch_sub(1, std::memory_order_acq_rel); }
    } clientGuard{m_activeClients};

    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    PhysicalCaptureSession phys;
    bool usingPhysical = false;
    bool streaming = false;
    uint64_t mySessionId = 0;
    uint32_t targetW = 640;
    uint32_t targetH = 480;
    uint32_t frameSeq = 0;
    auto nextSynthFrame = std::chrono::steady_clock::now();
    std::vector<uint8_t> rawBuf;
    std::vector<uint8_t> outBuf;

    auto stopStreaming = [&]() {
        phys.Stop();
        usingPhysical = false;
        if (streaming)
        {
            streaming = false;
            std::lock_guard lock(m_mutex);
            if (m_activeSessionId == mySessionId)
            {
                m_activeSessionId = 0;
                m_activeStreaming = false;
                m_activeSource = "none";
                m_activeDeviceName.clear();
                m_activeWidth = 0;
                m_activeHeight = 0;
            }
        }
    };

    while (!m_stop.load(std::memory_order_acquire))
    {
        WsaCameraMsgHeader hdr{};
        if (!PipeReadAll(pipe, &hdr, sizeof(hdr), m_stop))
        {
            break;
        }
        if (hdr.magic != kCameraMagic || hdr.payloadLen > 64u * 1024u)
        {
            SendCamError(pipe, "invalid camera header", m_stop);
            break;
        }
        if (hdr.payloadLen > 0)
        {
            std::vector<uint8_t> skip(hdr.payloadLen);
            if (!PipeReadAll(pipe, skip.data(), skip.size(), m_stop))
            {
                break;
            }
        }

        if (hdr.cmd == kCamCmdInfo)
        {
            auto cams = EnumeratePhysicalCameras();
            CameraMode curMode{};
            {
                std::lock_guard lock(m_mutex);
                m_cachedCameras = cams;
                curMode = m_mode;
            }
            std::ostringstream js;
            js << "{\"mode\":\"" << ModeToStr(curMode) << "\""
               << ",\"physicalCount\":" << cams.size()
               << ",\"physicalName\":\""
               << (cams.empty() ? "" : EscapeJson(cams[0].friendlyName)) << "\"}";
            const std::string body = js.str();
            WsaCameraMsgHeader resp{};
            resp.magic = kCameraMagic;
            resp.cmd = kCamRespInfo;
            resp.flags = (curMode == CameraMode::Disabled)
                ? kCamFlagDisabled
                : (!cams.empty() && curMode != CameraMode::Synthetic ? kCamFlagPhysical : kCamFlagSynthetic);
            resp.payloadLen = static_cast<uint32_t>(body.size());
            if (!SendCamMsg(pipe, resp, body.data(), m_stop))
            {
                break;
            }
        }
        else if (hdr.cmd == kCamCmdStart)
        {
            stopStreaming();
            targetW = std::clamp<uint32_t>(hdr.width ? hdr.width : 640u, 160u, 1920u) & ~1u;
            targetH = std::clamp<uint32_t>(hdr.height ? hdr.height : 480u, 120u, 1080u) & ~1u;
            frameSeq = 0;

            CameraMode curMode{};
            {
                std::lock_guard lock(m_mutex);
                curMode = m_mode;
            }
            if (curMode == CameraMode::Disabled)
            {
                SendCamError(pipe, "camera passthrough is disabled", m_stop);
                for (int i = 0; i < 5 && !m_stop.load(std::memory_order_acquire); ++i)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                continue;
            }

            std::string devName;
            std::string err;
            if (curMode == CameraMode::Auto || curMode == CameraMode::Physical)
            {
                if (phys.Start(targetW, targetH, devName, err))
                {
                    usingPhysical = true;
                }
                else if (curMode == CameraMode::Physical)
                {
                    {
                        std::lock_guard lock(m_mutex);
                        m_lastError = err;
                    }
                    SendCamError(pipe, err, m_stop);
                    for (int i = 0; i < 5 && !m_stop.load(std::memory_order_acquire); ++i)
                    {
                        std::this_thread::sleep_for(std::chrono::milliseconds(10));
                    }
                    continue;
                }
                else
                {
                    std::lock_guard lock(m_mutex);
                    m_lastError = "auto fallback to synthetic: " + err;
                }
            }

            streaming = true;
            mySessionId = m_nextSessionId.fetch_add(1, std::memory_order_acq_rel);
            {
                std::lock_guard lock(m_mutex);
                m_activeSessionId = mySessionId;
                m_activeStreaming = true;
                m_activeSource = usingPhysical ? "physical" : "synthetic";
                m_activeDeviceName = usingPhysical ? devName : "WSA Synthetic Test Pattern";
                m_activeWidth = targetW;
                m_activeHeight = targetH;
            }

            WsaCameraMsgHeader resp{};
            resp.magic = kCameraMagic;
            resp.cmd = kCamRespStarted;
            resp.flags = usingPhysical ? kCamFlagPhysical : kCamFlagSynthetic;
            resp.width = targetW;
            resp.height = targetH;
            if (!SendCamMsg(pipe, resp, nullptr, m_stop))
            {
                break;
            }
        }
        else if (hdr.cmd == kCamCmdGrab)
        {
            if (!streaming)
            {
                SendCamError(pipe, "camera session not started", m_stop);
                continue;
            }
            ++frameSeq;
            bool frameIsPhysical = false;

            if (usingPhysical)
            {
                uint32_t gw = 0, gh = 0;
                std::string err;
                if (phys.GrabNv12(rawBuf, gw, gh, err))
                {
                    ScaleNv12IfNeeded(rawBuf, gw, gh, targetW, targetH, outBuf);
                    frameIsPhysical = true;
                }
                else
                {
                    CameraMode curMode{};
                    {
                        std::lock_guard lock(m_mutex);
                        curMode = m_mode;
                        m_lastError = err;
                    }
                    if (curMode == CameraMode::Physical)
                    {
                        SendCamError(pipe, err, m_stop);
                        continue;
                    }
                    // Auto fallback mid-stream if physical webcam unplugged or blocked
                    phys.Stop();
                    usingPhysical = false;
                    RenderSyntheticNv12(targetW, targetH, frameSeq, outBuf);
                }
            }
            else
            {
                const auto now = std::chrono::steady_clock::now();
                if (now < nextSynthFrame)
                {
                    std::this_thread::sleep_until(nextSynthFrame);
                }
                nextSynthFrame = std::chrono::steady_clock::now() + std::chrono::milliseconds(33);
                RenderSyntheticNv12(targetW, targetH, frameSeq, outBuf);
            }

            {
                std::lock_guard lock(m_mutex);
                if (frameIsPhysical)
                {
                    ++m_physicalFrames;
                    m_activeSource = "physical";
                }
                else
                {
                    ++m_syntheticFrames;
                    m_activeSource = "synthetic";
                }
            }

            const auto nowNs = static_cast<uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(
                    std::chrono::steady_clock::now().time_since_epoch()).count());
            WsaCameraMsgHeader resp{};
            resp.magic = kCameraMagic;
            resp.cmd = kCamRespFrame;
            resp.flags = frameIsPhysical ? kCamFlagPhysical : kCamFlagSynthetic;
            resp.width = targetW;
            resp.height = targetH;
            resp.timestampNs = nowNs;
            resp.payloadLen = static_cast<uint32_t>(outBuf.size());
            resp.frameSeq = frameSeq;
            if (!SendCamMsg(pipe, resp, outBuf.data(), m_stop))
            {
                break;
            }
        }
        else if (hdr.cmd == kCamCmdStop)
        {
            stopStreaming();
            WsaCameraMsgHeader resp{};
            resp.magic = kCameraMagic;
            resp.cmd = kCamRespStopped;
            if (!SendCamMsg(pipe, resp, nullptr, m_stop))
            {
                break;
            }
        }
        else
        {
            SendCamError(pipe, "unknown camera command", m_stop);
        }
    }

    stopStreaming();
    ::DisconnectNamedPipe(pipe);
    ::CloseHandle(pipe);
    ::CoUninitialize();
}

}  // namespace wsa::media
