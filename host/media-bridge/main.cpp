#include "CameraServer.h"
#include "MediaProtocol.h"
#include "VideoDecodeServer.h"

#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <codecapi.h>
#include <wrl/client.h>
#include <windows.h>

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace
{

std::atomic<bool> g_shutdown{false};
HANDLE g_shutdownEvent = nullptr;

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

std::string ExtractJsonStringField(const std::string& json, const std::string& key)
{
    const std::string pat = "\"" + key + "\"";
    const size_t pos = json.find(pat);
    if (pos == std::string::npos) return {};
    const size_t colon = json.find(':', pos + pat.size());
    if (colon == std::string::npos) return {};
    const size_t q1 = json.find('"', colon + 1);
    if (q1 == std::string::npos) return {};
    const size_t q2 = json.find('"', q1 + 1);
    if (q2 == std::string::npos) return {};
    return json.substr(q1 + 1, q2 - q1 - 1);
}

std::string BuildStatusJson(
    const wsa::media::VideoDecodeServer& video,
    const wsa::media::CameraServer& cam)
{
    const auto vc = video.Caps();
    const auto vs = video.Stats();
    const auto cs = cam.Snapshot();

    const uint64_t avgDecodeUs =
        vs.totalFramesDecoded > 0 ? (vs.totalHostDecodeUs / vs.totalFramesDecoded) : 0;

    std::ostringstream oss;
    oss << "{\"ok\":true"
        << ",\"video\":{"
        << "\"adapter\":\"" << EscapeJson(vc.adapterName) << "\""
        << ",\"hwProfiles\":{"
        << "\"h264\":" << (vc.h264Hw ? "true" : "false")
        << ",\"hevc\":" << (vc.hevcHw ? "true" : "false")
        << ",\"vp9\":" << (vc.vp9Hw ? "true" : "false")
        << ",\"av1\":" << (vc.av1Hw ? "true" : "false")
        << "}"
        << ",\"mfts\":{"
        << "\"h264\":\"" << EscapeJson(vc.h264Mft) << "\""
        << ",\"hevc\":\"" << EscapeJson(vc.hevcMft) << "\""
        << ",\"vp9\":\"" << EscapeJson(vc.vp9Mft) << "\""
        << ",\"av1\":\"" << EscapeJson(vc.av1Mft) << "\""
        << "}"
        << ",\"totalSessions\":" << vs.totalSessions
        << ",\"activeSessions\":" << vs.activeSessions
        << ",\"totalFramesDecoded\":" << vs.totalFramesDecoded
        << ",\"hwSurfaceFrames\":" << vs.hwSurfaceFrames
        << ",\"swFallbackFrames\":" << vs.swFallbackFrames
        << ",\"avgHostDecodeUs\":" << avgDecodeUs
        << ",\"h264Frames\":" << vs.h264Frames
        << ",\"hevcFrames\":" << vs.hevcFrames
        << ",\"vp9Frames\":" << vs.vp9Frames
        << ",\"av1Frames\":" << vs.av1Frames
        << ",\"lastWidth\":" << vs.lastWidth
        << ",\"lastHeight\":" << vs.lastHeight
        << ",\"lastCodec\":\"" << EscapeJson(vs.lastCodec) << "\""
        << ",\"lastMftName\":\"" << EscapeJson(vs.lastMftName) << "\""
        << "}"
        << ",\"camera\":{"
        << "\"mode\":\"" << EscapeJson(cs.mode) << "\""
        << ",\"physicalCount\":" << cs.physicalCameras.size()
        << ",\"physicalCameras\":[";
    for (size_t i = 0; i < cs.physicalCameras.size(); ++i)
    {
        if (i > 0) oss << ",";
        oss << "{\"name\":\"" << EscapeJson(cs.physicalCameras[i].friendlyName) << "\"}";
    }
    oss << "]"
        << ",\"activeStreaming\":" << (cs.activeStreaming ? "true" : "false")
        << ",\"activeSource\":\"" << EscapeJson(cs.activeSource) << "\""
        << ",\"activeDeviceName\":\"" << EscapeJson(cs.activeDeviceName) << "\""
        << ",\"activeWidth\":" << cs.activeWidth
        << ",\"activeHeight\":" << cs.activeHeight
        << ",\"physicalFrames\":" << cs.physicalFrames
        << ",\"syntheticFrames\":" << cs.syntheticFrames
        << ",\"lastError\":\"" << EscapeJson(cs.lastError) << "\""
        << "}}";
    return oss.str();
}

void RunControlPipeLoop(
    const std::wstring& ctrlPipeName,
    wsa::media::VideoDecodeServer& video,
    wsa::media::CameraServer& cam)
{
    while (!g_shutdown.load(std::memory_order_acquire))
    {
        HANDLE pipe = ::CreateNamedPipeW(
            ctrlPipeName.c_str(),
            PIPE_ACCESS_DUPLEX | FILE_FLAG_OVERLAPPED,
            PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
            PIPE_UNLIMITED_INSTANCES,
            64 * 1024,
            64 * 1024,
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
                HANDLE waits[2] = {connEvt, g_shutdownEvent};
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

        if (!connected || g_shutdown.load(std::memory_order_acquire))
        {
            ::CloseHandle(pipe);
            continue;
        }

        // Read single line request (max 8 KiB)
        std::string req;
        char buf[1024];
        HANDLE ioEvt = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
        while (req.size() < 8192 && req.find('\n') == std::string::npos)
        {
            ::ResetEvent(ioEvt);
            OVERLAPPED rov{};
            rov.hEvent = ioEvt;
            DWORD got = 0;
            BOOL ok = ::ReadFile(pipe, buf, sizeof(buf), &got, &rov);
            if (!ok)
            {
                if (::GetLastError() == ERROR_IO_PENDING)
                {
                    if (::WaitForSingleObject(ioEvt, 3000) != WAIT_OBJECT_0 ||
                        !::GetOverlappedResult(pipe, &rov, &got, FALSE))
                    {
                        ::CancelIoEx(pipe, &rov);
                        break;
                    }
                }
                else
                {
                    break;
                }
            }
            if (got == 0) break;
            req.append(buf, got);
        }

        const std::string cmd = ExtractJsonStringField(req, "cmd");
        std::string reply;
        if (cmd == "status")
        {
            reply = BuildStatusJson(video, cam);
        }
        else if (cmd == "camera_set_mode")
        {
            const std::string mode = ExtractJsonStringField(req, "mode");
            if (cam.SetMode(mode))
            {
                reply = BuildStatusJson(video, cam);
            }
            else
            {
                reply = "{\"ok\":false,\"error\":\"mode must be auto|physical|synthetic|disabled\"}";
            }
        }
        else if (cmd == "reset_stats")
        {
            video.ResetStats();
            cam.ResetStats();
            reply = BuildStatusJson(video, cam);
        }
        else if (cmd == "shutdown")
        {
            reply = "{\"ok\":true,\"shuttingDown\":true}";
            g_shutdown.store(true, std::memory_order_release);
            if (g_shutdownEvent) ::SetEvent(g_shutdownEvent);
        }
        else
        {
            reply = "{\"ok\":false,\"error\":\"unknown media control command\"}";
        }
        reply.push_back('\n');

        ::ResetEvent(ioEvt);
        OVERLAPPED wov{};
        wov.hEvent = ioEvt;
        DWORD written = 0;
        if (!::WriteFile(pipe, reply.data(), static_cast<DWORD>(reply.size()), &written, &wov) &&
            ::GetLastError() == ERROR_IO_PENDING)
        {
            if (::WaitForSingleObject(ioEvt, 3000) == WAIT_OBJECT_0)
            {
                ::GetOverlappedResult(pipe, &wov, &written, FALSE);
            }
            else
            {
                ::CancelIoEx(pipe, &wov);
            }
        }
        ::FlushFileBuffers(pipe);
        ::CloseHandle(ioEvt);
        ::DisconnectNamedPipe(pipe);
        ::CloseHandle(pipe);
    }
}

BOOL WINAPI ConsoleCtrlHandler(DWORD ctrlType)
{
    if (ctrlType == CTRL_C_EVENT || ctrlType == CTRL_BREAK_EVENT || ctrlType == CTRL_CLOSE_EVENT)
    {
        g_shutdown.store(true, std::memory_order_release);
        if (g_shutdownEvent) ::SetEvent(g_shutdownEvent);
        return TRUE;
    }
    return FALSE;
}

void WriteBE32(std::ofstream& out, uint32_t v)
{
    uint8_t b[4] = {
        static_cast<uint8_t>((v >> 24) & 0xffu),
        static_cast<uint8_t>((v >> 16) & 0xffu),
        static_cast<uint8_t>((v >> 8) & 0xffu),
        static_cast<uint8_t>(v & 0xffu),
    };
    out.write(reinterpret_cast<const char*>(b), 4);
}

void WriteBE64(std::ofstream& out, uint64_t v)
{
    WriteBE32(out, static_cast<uint32_t>(v >> 32));
    WriteBE32(out, static_cast<uint32_t>(v & 0xffffffffu));
}

// Synthesizes a valid animated H.264 or HEVC Annex-B .wsaau test bitstream using Windows
// Media Foundation encoders for deterministic 1080p/4K MediaCodec HW vs SW benchmarking.
int GenerateTestStream(
    const std::wstring& outPath,
    const std::string& codec,
    uint32_t width,
    uint32_t height,
    uint32_t frames,
    uint32_t fps)
{
    using Microsoft::WRL::ComPtr;
    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ::MFStartup(MF_VERSION);

    const GUID outSub = (codec == "hevc") ? MFVideoFormat_HEVC : MFVideoFormat_H264;
    MFT_REGISTER_TYPE_INFO outInfo{MFMediaType_Video, outSub};
    IMFActivate** acts = nullptr;
    UINT32 count = 0;
    const UINT32 flags = MFT_ENUM_FLAG_SYNCMFT | MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER;
    HRESULT hr = ::MFTEnumEx(MFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &outInfo, &acts, &count);
    if (FAILED(hr) || count == 0 || !acts)
    {
        std::cerr << "gen-stream: no encoder MFT found for " << codec << " hr=0x" << std::hex << hr << '\n';
        ::MFShutdown();
        ::CoUninitialize();
        return 1;
    }

    ComPtr<IMFTransform> enc;
    ComPtr<IMFActivate> usedAct;
    for (UINT32 i = 0; i < count; ++i)
    {
        ComPtr<IMFTransform> cand;
        if (FAILED(acts[i]->ActivateObject(IID_PPV_ARGS(&cand))) || !cand)
        {
            continue;
        }
        // Prefer synchronous encoders so ProcessInput/ProcessOutput is simple & deterministic
        UINT32 isAsync = 0;
        ComPtr<IMFAttributes> a;
        if (SUCCEEDED(cand->GetAttributes(&a)) && a)
        {
            a->GetUINT32(MF_TRANSFORM_ASYNC, &isAsync);
            if (isAsync)
            {
                acts[i]->ShutdownObject();
                continue;
            }
        }

        ComPtr<IMFMediaType> outMt;
        ::MFCreateMediaType(&outMt);
        outMt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        outMt->SetGUID(MF_MT_SUBTYPE, outSub);
        const UINT32 bitrate = (width >= 3840) ? 16000000u : 6000000u;
        outMt->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
        outMt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(outMt.Get(), MF_MT_FRAME_SIZE, width, height);
        MFSetAttributeRatio(outMt.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(outMt.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        if (codec == "h264")
        {
            outMt->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_Main);
        }

        if (FAILED(cand->SetOutputType(0, outMt.Get(), 0)))
        {
            acts[i]->ShutdownObject();
            continue;
        }

        ComPtr<IMFMediaType> inMt;
        ::MFCreateMediaType(&inMt);
        inMt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        inMt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_NV12);
        inMt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        MFSetAttributeSize(inMt.Get(), MF_MT_FRAME_SIZE, width, height);
        MFSetAttributeRatio(inMt.Get(), MF_MT_FRAME_RATE, fps, 1);
        MFSetAttributeRatio(inMt.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
        if (FAILED(cand->SetInputType(0, inMt.Get(), 0)))
        {
            acts[i]->ShutdownObject();
            continue;
        }

        ComPtr<ICodecAPI> api;
        if (SUCCEEDED(cand.As(&api)) && api)
        {
            VARIANT gop{};
            gop.vt = VT_UI4;
            gop.ulVal = std::max<UINT32>(15u, fps / 2u);
            api->SetValue(&CODECAPI_AVEncMPVGOPSize, &gop);
            VARIANT bframes{};
            bframes.vt = VT_UI4;
            bframes.ulVal = 0;
            api->SetValue(&CODECAPI_AVEncMPVDefaultBPictureCount, &bframes);
        }

        enc = cand;
        usedAct = acts[i];
        break;
    }
    for (UINT32 i = 0; i < count; ++i) acts[i]->Release();
    ::CoTaskMemFree(acts);

    if (!enc)
    {
        std::cerr << "gen-stream: failed configuring synchronous encoder for " << codec
                  << " " << width << "x" << height << '\n';
        ::MFShutdown();
        ::CoUninitialize();
        return 1;
    }

    enc->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0);
    enc->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0);

    MFT_OUTPUT_STREAM_INFO osi{};
    enc->GetOutputStreamInfo(0, &osi);
    const bool provides =
        (osi.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES | MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;

    struct Au { uint32_t flags; uint64_t ptsUs; std::vector<uint8_t> bytes; };
    std::vector<Au> aus;
    const size_t ySize = static_cast<size_t>(width) * height;
    const size_t uvSize = ySize / 2;
    std::vector<uint8_t> nv12(ySize + uvSize);
    static constexpr uint8_t kBarY[8] = {235, 210, 170, 145, 106, 81, 41, 28};
    static constexpr uint8_t kBarU[8] = {128, 16, 166, 54, 202, 90, 240, 128};
    static constexpr uint8_t kBarV[8] = {128, 146, 16, 34, 222, 240, 110, 128};

    auto drainEnc = [&]() {
        for (int iter = 0; iter < 64; ++iter)
        {
            MFT_OUTPUT_DATA_BUFFER ob{};
            ComPtr<IMFSample> allocS;
            if (!provides)
            {
                ComPtr<IMFMediaBuffer> mb;
                ::MFCreateSample(&allocS);
                ::MFCreateMemoryBuffer(std::max<DWORD>(osi.cbSize, 4u * 1024u * 1024u), &mb);
                allocS->AddBuffer(mb.Get());
                ob.pSample = allocS.Get();
            }
            DWORD st = 0;
            const HRESULT r = enc->ProcessOutput(0, 1, &ob, &st);
            if (ob.pEvents) ob.pEvents->Release();
            if (r == MF_E_TRANSFORM_NEED_MORE_INPUT || FAILED(r)) break;
            ComPtr<IMFSample> s;
            if (provides) s.Attach(ob.pSample); else s = allocS;
            if (!s) continue;
            ComPtr<IMFMediaBuffer> b;
            if (SUCCEEDED(s->ConvertToContiguousBuffer(&b)) && b)
            {
                BYTE* p = nullptr;
                DWORD n = 0;
                if (SUCCEEDED(b->Lock(&p, nullptr, &n)) && p && n > 0)
                {
                    Au au{};
                    LONGLONG t100 = 0;
                    if (SUCCEEDED(s->GetSampleTime(&t100)) && t100 > 0)
                    {
                        au.ptsUs = static_cast<uint64_t>(t100 / 10LL);
                    }
                    UINT32 cp = 0;
                    if (SUCCEEDED(s->GetUINT32(MFSampleExtension_CleanPoint, &cp)) && cp)
                    {
                        au.flags = 1u; // BUFFER_FLAG_KEY_FRAME
                    }
                    au.bytes.assign(p, p + n);
                    aus.push_back(std::move(au));
                    b->Unlock();
                }
            }
        }
    };

    const uint64_t dur100ns = 10000000ULL / std::max<uint32_t>(1u, fps);
    const uint32_t boxSz = std::max<uint32_t>(64u, height / 6u);
    for (uint32_t f = 0; f < frames; ++f)
    {
        const uint32_t bx = (width > boxSz) ? ((f * 19u) % (width - boxSz)) : 0u;
        const uint32_t by = (height > boxSz) ? ((f * 11u) % (height - boxSz)) : 0u;
        const uint32_t shift = (f * 16u) % width;
        for (uint32_t y = 0; y < height; ++y)
        {
            uint8_t* row = nv12.data() + static_cast<size_t>(y) * width;
            for (uint32_t x = 0; x < width; ++x)
            {
                const uint32_t bar = (((x + shift) % width) * 8u) / width;
                uint8_t yv = kBarY[bar & 7u];
                if (x >= bx && x < bx + boxSz && y >= by && y < by + boxSz)
                {
                    yv = ((x + y + f * 8u) & 32u) ? 240u : 30u;
                }
                row[x] = yv;
            }
        }
        uint8_t* uv = nv12.data() + ySize;
        for (uint32_t cy = 0; cy < height / 2; ++cy)
        {
            uint8_t* uvr = uv + static_cast<size_t>(cy) * width;
            for (uint32_t cx = 0; cx < width / 2; ++cx)
            {
                const uint32_t x = cx * 2u;
                const uint32_t bar = (((x + shift) % width) * 8u) / width;
                uvr[cx * 2u] = kBarU[bar & 7u];
                uvr[cx * 2u + 1u] = kBarV[bar & 7u];
            }
        }

        ComPtr<IMFSample> inS;
        ComPtr<IMFMediaBuffer> inB;
        ::MFCreateSample(&inS);
        ::MFCreateMemoryBuffer(static_cast<DWORD>(nv12.size()), &inB);
        BYTE* dst = nullptr;
        inB->Lock(&dst, nullptr, nullptr);
        std::memcpy(dst, nv12.data(), nv12.size());
        inB->Unlock();
        inB->SetCurrentLength(static_cast<DWORD>(nv12.size()));
        inS->AddBuffer(inB.Get());
        inS->SetSampleTime(static_cast<LONGLONG>(f * dur100ns));
        inS->SetSampleDuration(static_cast<LONGLONG>(dur100ns));
        if (enc->ProcessInput(0, inS.Get(), 0) == MF_E_NOTACCEPTING)
        {
            drainEnc();
            enc->ProcessInput(0, inS.Get(), 0);
        }
        drainEnc();
    }
    enc->ProcessMessage(MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
    enc->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
    drainEnc();

    enc.Reset();
    if (usedAct) usedAct->ShutdownObject();
    ::MFShutdown();
    ::CoUninitialize();

    std::ofstream out(outPath, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        std::cerr << "gen-stream: cannot open output file\n";
        return 1;
    }
    WriteBE32(out, 0x57534155u); // 'WSAU'
    WriteBE32(out, width);
    WriteBE32(out, height);
    WriteBE32(out, fps);
    WriteBE32(out, static_cast<uint32_t>(aus.size()));
    size_t totalBytes = 0;
    for (const auto& au : aus)
    {
        WriteBE32(out, au.flags);
        WriteBE64(out, au.ptsUs);
        WriteBE32(out, static_cast<uint32_t>(au.bytes.size()));
        out.write(reinterpret_cast<const char*>(au.bytes.data()), static_cast<std::streamsize>(au.bytes.size()));
        totalBytes += au.bytes.size();
    }
    out.flush();
    std::cout << "{\"ok\":true,\"codec\":\"" << codec << "\",\"width\":" << width
              << ",\"height\":" << height << ",\"fps\":" << fps
              << ",\"accessUnits\":" << aus.size() << ",\"bitstreamBytes\":" << totalBytes << "}\n";
    return aus.empty() ? 1 : 0;
}

}  // namespace

int wmain(int argc, wchar_t** argv)
{
    std::wstring hostGuid;
    std::string cameraModeStr = "auto";
    DWORD parentPid = 0;
    std::wstring genStreamPath;
    std::string genCodec = "h264";
    uint32_t genWidth = 1920;
    uint32_t genHeight = 1080;
    uint32_t genFrames = 90;
    uint32_t genFps = 60;

    for (int i = 1; i < argc; ++i)
    {
        const std::wstring arg = argv[i];
        if (arg == L"--host-guid" && i + 1 < argc)
        {
            hostGuid = argv[++i];
        }
        else if (arg == L"--camera-mode" && i + 1 < argc)
        {
            const std::wstring wm = argv[++i];
            cameraModeStr.clear();
            for (wchar_t ch : wm)
            {
                cameraModeStr.push_back(ch < 128 ? static_cast<char>(ch) : '?');
            }
        }
        else if (arg == L"--parent-pid" && i + 1 < argc)
        {
            parentPid = static_cast<DWORD>(std::wcstoul(argv[++i], nullptr, 10));
        }
        else if (arg == L"--gen-stream" && i + 1 < argc)
        {
            genStreamPath = argv[++i];
        }
        else if (arg == L"--codec" && i + 1 < argc)
        {
            const std::wstring wc = argv[++i];
            genCodec.clear();
            for (wchar_t ch : wc) genCodec.push_back(ch < 128 ? static_cast<char>(ch) : '?');
        }
        else if (arg == L"--width" && i + 1 < argc)
        {
            genWidth = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
        }
        else if (arg == L"--height" && i + 1 < argc)
        {
            genHeight = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
        }
        else if (arg == L"--frames" && i + 1 < argc)
        {
            genFrames = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
        }
        else if (arg == L"--fps" && i + 1 < argc)
        {
            genFps = static_cast<uint32_t>(std::wcstoul(argv[++i], nullptr, 10));
        }
    }

    if (!genStreamPath.empty())
    {
        return GenerateTestStream(genStreamPath, genCodec, genWidth, genHeight, genFrames, genFps);
    }

    if (hostGuid.empty())
    {
        std::wcerr << L"usage: wsa-media-bridge --host-guid <guid> [--camera-mode auto|physical|synthetic|disabled] [--parent-pid <pid>]\n";
        return 2;
    }

    wsa::media::CameraMode initialCamMode = wsa::media::CameraMode::Auto;
    if (cameraModeStr == "physical") initialCamMode = wsa::media::CameraMode::Physical;
    else if (cameraModeStr == "synthetic") initialCamMode = wsa::media::CameraMode::Synthetic;
    else if (cameraModeStr == "disabled") initialCamMode = wsa::media::CameraMode::Disabled;

    ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ::MFStartup(MF_VERSION);
    g_shutdownEvent = ::CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ::SetConsoleCtrlHandler(ConsoleCtrlHandler, TRUE);

    std::thread parentWatcher;
    if (parentPid != 0)
    {
        HANDLE hParent = ::OpenProcess(SYNCHRONIZE, FALSE, parentPid);
        if (hParent)
        {
            parentWatcher = std::thread([hParent] {
                HANDLE waits[2] = {hParent, g_shutdownEvent};
                const DWORD w = ::WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0)
                {
                    g_shutdown.store(true, std::memory_order_release);
                    if (g_shutdownEvent) ::SetEvent(g_shutdownEvent);
                }
                ::CloseHandle(hParent);
            });
        }
    }

    const std::wstring videoPipe = L"\\\\.\\pipe\\" + hostGuid + L"\\vsock-22358";
    const std::wstring cameraPipe = L"\\\\.\\pipe\\" + hostGuid + L"\\vsock-22359";
    const std::wstring ctrlPipe = L"\\\\.\\pipe\\" + hostGuid + L"\\wsa-media-ctrl";

    wsa::media::VideoDecodeServer videoServer(videoPipe);
    wsa::media::CameraServer cameraServer(cameraPipe, initialCamMode);
    videoServer.Start();
    cameraServer.Start();

    std::cout << "wsa_media_bridge_ready video_pipe=vsock-22358 camera_pipe=vsock-22359 "
              << BuildStatusJson(videoServer, cameraServer) << '\n'
              << std::flush;

    RunControlPipeLoop(ctrlPipe, videoServer, cameraServer);

    cameraServer.Stop();
    videoServer.Stop();
    if (parentWatcher.joinable())
    {
        parentWatcher.join();
    }
    if (g_shutdownEvent)
    {
        ::CloseHandle(g_shutdownEvent);
        g_shutdownEvent = nullptr;
    }
    ::MFShutdown();
    ::CoUninitialize();
    return 0;
}
