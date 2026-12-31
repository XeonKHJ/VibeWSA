#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_5.h>
#include <psapi.h>
#include <wrl/client.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "wsa_bench_core.h"

using Microsoft::WRL::ComPtr;

namespace {

double GetProcessWorkingSetMb() {
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    pmc.cb = sizeof(pmc);
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        return static_cast<double>(pmc.WorkingSetSize) / (1024.0 * 1024.0);
    }
    return 0.0;
}

uint64_t FileTimeToU64(const FILETIME& ft) {
    return (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
}

uint64_t GetProcessCpu100Ns() {
    FILETIME create_ft{}, exit_ft{}, kernel_ft{}, user_ft{};
    if (GetProcessTimes(GetCurrentProcess(), &create_ft, &exit_ft, &kernel_ft, &user_ft)) {
        return FileTimeToU64(kernel_ft) + FileTimeToU64(user_ft);
    }
    return 0;
}

double QueryAdapterLocalVramMb(IDXGIAdapter* adapter) {
    ComPtr<IDXGIAdapter3> adapter3;
    if (adapter && SUCCEEDED(adapter->QueryInterface(IID_PPV_ARGS(&adapter3)))) {
        DXGI_QUERY_VIDEO_MEMORY_INFO info{};
        if (SUCCEEDED(adapter3->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &info))) {
            return static_cast<double>(info.CurrentUsage) / (1024.0 * 1024.0);
        }
    }
    return 0.0;
}

std::string WideToUtf8(const wchar_t* ws) {
    if (!ws || !*ws) {
        return "";
    }
    const int n = WideCharToMultiByte(CP_UTF8, 0, ws, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) {
        return "";
    }
    std::string out(static_cast<size_t>(n - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws, -1, out.data(), n, nullptr, nullptr);
    return out;
}

static constexpr const char* kHlslShader = R"(
cbuffer SceneCB : register(b0) {
    column_major float4x4 uMvp;
    column_major float4x4 uModel;
    float4 uParams; // x = timeSec
};

struct VSIn {
    float3 pos : POSITION;
    float3 normal : NORMAL;
    float3 color : COLOR0;
};

struct PSIn {
    float4 pos : SV_POSITION;
    float3 worldNormal : TEXCOORD0;
    float3 localPos : TEXCOORD1;
    float3 color : COLOR0;
};

PSIn VSMain(VSIn vin) {
    PSIn o;
    float4 p = float4(vin.pos, 1.0);
    o.pos = mul(uMvp, p);
    // Clip-space Z remap from OpenGL [-w, w] to D3D [0, w]
    o.pos.z = 0.5 * (o.pos.z + o.pos.w);
    o.worldNormal = normalize(mul((float3x3)uModel, vin.normal));
    o.localPos = vin.pos;
    o.color = vin.color;
    return o;
}

float4 PSMain(PSIn pin) : SV_TARGET {
    float t = uParams.x;
    float3 L = normalize(float3(0.45, 0.75, 0.55));
    float ndl = saturate(dot(normalize(pin.worldNormal), L));
    float wave = 0.0;
    [unroll]
    for (int i = 1; i <= 8; ++i) {
        float fi = (float)i;
        wave += sin(pin.localPos.x * 4.5 * fi + t * 2.1) * cos(pin.localPos.y * 4.5 * fi - t * 1.3);
    }
    float lit = 0.28 + 0.68 * ndl + 0.04 * wave;
    float3 rgb = saturate(pin.color * lit);
    return float4(rgb, 1.0);
}
)";

struct alignas(16) SceneConstants {
    float mvp[16];
    float model[16];
    float params[4];
};

LRESULT CALLBACK BenchWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int RunGpuBench(int target_hz, double duration_sec, int width, int height) {
    const auto init_t0 = std::chrono::steady_clock::now();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = BenchWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"WsaBenchHostD3D11Wnd";
    RegisterClassExW(&wc);

    RECT rc{0, 0, width, height};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExW(
        WS_EX_TOOLWINDOW,
        wc.lpszClassName,
        L"WSA Host D3D11 Benchmark",
        WS_OVERLAPPEDWINDOW,
        40,
        40,
        rc.right - rc.left,
        rc.bottom - rc.top,
        nullptr,
        nullptr,
        wc.hInstance,
        nullptr);
    if (!hwnd) {
        std::fprintf(stderr, "CreateWindowExW failed\n");
        return 1;
    }
    ShowWindow(hwnd, SW_SHOWNOACTIVATE);

    ComPtr<IDXGIFactory5> factory5;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory5)))) {
        std::fprintf(stderr, "CreateDXGIFactory1(IDXGIFactory5) failed\n");
        DestroyWindow(hwnd);
        return 1;
    }

    BOOL allow_tearing = FALSE;
    factory5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow_tearing, sizeof(allow_tearing));

    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    if (FAILED(D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_HARDWARE,
            nullptr,
            0,
            &fl,
            1,
            D3D11_SDK_VERSION,
            &dev,
            nullptr,
            &ctx))) {
        std::fprintf(stderr, "D3D11CreateDevice(HARDWARE) failed\n");
        DestroyWindow(hwnd);
        return 1;
    }

    ComPtr<IDXGIDevice> dxgi_dev;
    ComPtr<IDXGIAdapter> adapter;
    std::string adapter_name = "unknown";
    if (SUCCEEDED(dev.As(&dxgi_dev)) && SUCCEEDED(dxgi_dev->GetAdapter(&adapter))) {
        DXGI_ADAPTER_DESC desc{};
        if (SUCCEEDED(adapter->GetDesc(&desc))) {
            adapter_name = WideToUtf8(desc.Description);
        }
    }

    DXGI_SWAP_CHAIN_DESC1 scd{};
    scd.Width = static_cast<UINT>(width);
    scd.Height = static_cast<UINT>(height);
    scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = 3;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.Flags = allow_tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

    ComPtr<IDXGISwapChain1> sc1;
    if (FAILED(factory5->CreateSwapChainForHwnd(dev.Get(), hwnd, &scd, nullptr, nullptr, &sc1))) {
        std::fprintf(stderr, "CreateSwapChainForHwnd failed\n");
        DestroyWindow(hwnd);
        return 1;
    }
    factory5->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

    ComPtr<ID3D11Texture2D> back_buf;
    ComPtr<ID3D11RenderTargetView> rtv;
    if (FAILED(sc1->GetBuffer(0, IID_PPV_ARGS(&back_buf))) ||
        FAILED(dev->CreateRenderTargetView(back_buf.Get(), nullptr, &rtv))) {
        std::fprintf(stderr, "CreateRenderTargetView failed\n");
        DestroyWindow(hwnd);
        return 1;
    }

    D3D11_TEXTURE2D_DESC dsd{};
    dsd.Width = static_cast<UINT>(width);
    dsd.Height = static_cast<UINT>(height);
    dsd.MipLevels = 1;
    dsd.ArraySize = 1;
    dsd.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    dsd.SampleDesc.Count = 1;
    dsd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    ComPtr<ID3D11Texture2D> depth_tex;
    ComPtr<ID3D11DepthStencilView> dsv;
    if (FAILED(dev->CreateTexture2D(&dsd, nullptr, &depth_tex)) ||
        FAILED(dev->CreateDepthStencilView(depth_tex.Get(), nullptr, &dsv))) {
        std::fprintf(stderr, "CreateDepthStencilView failed\n");
        DestroyWindow(hwnd);
        return 1;
    }

    ComPtr<ID3DBlob> vs_blob, ps_blob, err_blob;
    if (FAILED(D3DCompile(kHlslShader, std::strlen(kHlslShader), "bench.hlsl", nullptr, nullptr, "VSMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &vs_blob, &err_blob)) ||
        FAILED(D3DCompile(kHlslShader, std::strlen(kHlslShader), "bench.hlsl", nullptr, nullptr, "PSMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &ps_blob, &err_blob))) {
        std::fprintf(stderr, "D3DCompile failed\n");
        DestroyWindow(hwnd);
        return 1;
    }

    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    dev->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &vs);
    dev->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(), nullptr, &ps);

    D3D11_INPUT_ELEMENT_DESC ied[3] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 24, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    ComPtr<ID3D11InputLayout> layout;
    dev->CreateInputLayout(ied, 3, vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), &layout);

    const std::vector<float> verts = wsa_bench::BuildBenchmarkSceneVertices();
    const UINT vert_count = static_cast<UINT>(verts.size() / 9);

    D3D11_BUFFER_DESC vbd{};
    vbd.ByteWidth = static_cast<UINT>(verts.size() * sizeof(float));
    vbd.Usage = D3D11_USAGE_IMMUTABLE;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    D3D11_SUBRESOURCE_DATA vsrd{verts.data(), 0, 0};
    ComPtr<ID3D11Buffer> vb;
    dev->CreateBuffer(&vbd, &vsrd, &vb);

    D3D11_BUFFER_DESC cbd{};
    cbd.ByteWidth = sizeof(SceneConstants);
    cbd.Usage = D3D11_USAGE_DYNAMIC;
    cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    ComPtr<ID3D11Buffer> cb;
    dev->CreateBuffer(&cbd, nullptr, &cb);

    D3D11_RASTERIZER_DESC rsd{};
    rsd.FillMode = D3D11_FILL_SOLID;
    rsd.CullMode = D3D11_CULL_NONE;
    ComPtr<ID3D11RasterizerState> rs;
    dev->CreateRasterizerState(&rsd, &rs);

    D3D11_QUERY_DESC qd{D3D11_QUERY_EVENT, 0};
    ComPtr<ID3D11Query> gpu_done_query;
    dev->CreateQuery(&qd, &gpu_done_query);

    HANDLE hi_timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    if (!hi_timer) {
        hi_timer = CreateWaitableTimerW(nullptr, TRUE, nullptr);
    }

    D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height), 0.0f, 1.0f};
    const UINT stride = 9 * sizeof(float);
    const UINT offset = 0;

    auto draw_one_frame = [&](float t_sec) -> double {
        const auto f0 = std::chrono::steady_clock::now();
        const float clear_rgba[4] = {0.06f, 0.09f, 0.14f, 1.0f};
        ID3D11RenderTargetView* rtv_ptr = rtv.Get();
        ctx->OMSetRenderTargets(1, &rtv_ptr, dsv.Get());
        ctx->RSSetViewports(1, &vp);
        ctx->RSSetState(rs.Get());
        ctx->ClearRenderTargetView(rtv.Get(), clear_rgba);
        ctx->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1.0f, 0);

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(cb.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
            auto* sc = static_cast<SceneConstants*>(mapped.pData);
            wsa_bench::ComputeSceneMvp(
                t_sec,
                static_cast<float>(width) / static_cast<float>(height),
                0.0f,
                0.0f,
                -5.2f,
                sc->mvp,
                sc->model);
            sc->params[0] = t_sec;
            sc->params[1] = sc->params[2] = sc->params[3] = 0.0f;
            ctx->Unmap(cb.Get(), 0);
        }

        ctx->IASetInputLayout(layout.Get());
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ID3D11Buffer* vb_ptr = vb.Get();
        ctx->IASetVertexBuffers(0, 1, &vb_ptr, &stride, &offset);
        ctx->VSSetShader(vs.Get(), nullptr, 0);
        ID3D11Buffer* cb_ptr = cb.Get();
        ctx->VSSetConstantBuffers(0, 1, &cb_ptr);
        ctx->PSSetShader(ps.Get(), nullptr, 0);
        ctx->PSSetConstantBuffers(0, 1, &cb_ptr);
        ctx->Draw(vert_count, 0);
        ctx->End(gpu_done_query.Get());

        const UINT present_flags = allow_tearing ? DXGI_PRESENT_ALLOW_TEARING : 0;
        const UINT sync_interval = allow_tearing ? 0 : 1;
        sc1->Present(sync_interval, present_flags);

        BOOL query_done = FALSE;
        while (ctx->GetData(gpu_done_query.Get(), &query_done, sizeof(query_done), 0) == S_FALSE) {
            YieldProcessor();
        }
        const auto f1 = std::chrono::steady_clock::now();
        return wsa_bench::ElapsedMs(f0, f1);
    };

    // First frame cold startup timing + 15 warmup frames
    draw_one_frame(0.0f);
    const double first_frame_ms = wsa_bench::ElapsedMs(init_t0, std::chrono::steady_clock::now());
    for (int w = 0; w < 15; ++w) {
        draw_one_frame(0.01f * static_cast<float>(w));
    }

    SYSTEM_INFO sys_info{};
    GetSystemInfo(&sys_info);
    const double logical_cpus = std::max(1.0, static_cast<double>(sys_info.dwNumberOfProcessors));

    std::vector<double> gpu_latencies_ms;
    gpu_latencies_ms.reserve(static_cast<size_t>(target_hz * duration_sec + 64));

    const double period_sec = (target_hz > 0) ? (1.0 / static_cast<double>(target_hz)) : 0.0;
    const auto bench_start = std::chrono::steady_clock::now();
    const uint64_t cpu_start_100ns = GetProcessCpu100Ns();
    double peak_vram_mb = QueryAdapterLocalVramMb(adapter.Get());
    uint64_t frames = 0;

    while (true) {
        MSG msg{};
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        const auto now = std::chrono::steady_clock::now();
        const double elapsed_sec = std::chrono::duration<double>(now - bench_start).count();
        if (elapsed_sec >= duration_sec) {
            break;
        }

        const double gpu_ms = draw_one_frame(static_cast<float>(elapsed_sec));
        gpu_latencies_ms.push_back(gpu_ms);
        ++frames;
        if ((frames & 31ULL) == 0ULL) {
            peak_vram_mb = std::max(peak_vram_mb, QueryAdapterLocalVramMb(adapter.Get()));
        }

        if (period_sec > 0.0 && hi_timer) {
            const auto next_deadline = bench_start + std::chrono::duration<double>(static_cast<double>(frames) * period_sec);
            const auto after_draw = std::chrono::steady_clock::now();
            if (next_deadline > after_draw) {
                const auto wait_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(next_deadline - after_draw).count();
                if (wait_ns > 400000) {
                    LARGE_INTEGER due{};
                    due.QuadPart = -static_cast<LONGLONG>((wait_ns - 250000) / 100);
                    SetWaitableTimer(hi_timer, &due, 0, nullptr, nullptr, FALSE);
                    WaitForSingleObject(hi_timer, 50);
                }
                while (std::chrono::steady_clock::now() < next_deadline) {
                    YieldProcessor();
                }
            }
        }
    }

    const auto bench_end = std::chrono::steady_clock::now();
    const double total_sec = std::max(1e-6, std::chrono::duration<double>(bench_end - bench_start).count());
    const uint64_t cpu_delta_100ns = GetProcessCpu100Ns() - cpu_start_100ns;
    const double cpu_sec = static_cast<double>(cpu_delta_100ns) * 1e-7;
    const double host_cpu_pct = (cpu_sec / (total_sec * logical_cpus)) * 100.0;
    peak_vram_mb = std::max(peak_vram_mb, QueryAdapterLocalVramMb(adapter.Get()));
    const double ws_mb = GetProcessWorkingSetMb();

    std::sort(gpu_latencies_ms.begin(), gpu_latencies_ms.end());
    const double p50_ms = gpu_latencies_ms.empty() ? 0.0 : gpu_latencies_ms[gpu_latencies_ms.size() * 50 / 100];
    const double p95_ms = gpu_latencies_ms.empty() ? 0.0 : gpu_latencies_ms[std::min(gpu_latencies_ms.size() - 1, gpu_latencies_ms.size() * 95 / 100)];
    const double fps = static_cast<double>(frames) / total_sec;

    if (hi_timer) {
        CloseHandle(hi_timer);
    }
    DestroyWindow(hwnd);

    std::printf(
        "WSA_BENCH_GPU_JSON={\"platform\":\"host_win_x64\",\"adapter\":\"%s\",\"target_hz\":%d,\"width\":%d,\"height\":%d,"
        "\"frames\":%llu,\"elapsed_sec\":%.3f,\"fps\":%.3f,\"gpu_latency_p50_ms\":%.3f,\"gpu_latency_p95_ms\":%.3f,"
        "\"host_cpu_pct\":%.3f,\"vram_mb\":%.2f,\"working_set_mb\":%.2f,\"first_frame_ms\":%.2f}\n",
        adapter_name.c_str(),
        target_hz,
        width,
        height,
        static_cast<unsigned long long>(frames),
        total_sec,
        fps,
        p50_ms,
        p95_ms,
        host_cpu_pct,
        peak_vram_mb,
        ws_mb,
        first_frame_ms);
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    const auto proc_t0 = std::chrono::steady_clock::now();
    // Opt out of Windows 11 background console EcoQoS so Lunar Lake Thread Director
    // schedules native host benchmarks on Performance cores rather than LPE cores.
    PROCESS_POWER_THROTTLING_STATE throttling{};
    throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    throttling.StateMask = 0;
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof(throttling));
    SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);

    std::string mode = "cpu";
    int samples = 5;
    int hz = 60;
    double seconds = 4.0;
    int width = 1280;
    int height = 720;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--mode" && i + 1 < argc) {
            mode = argv[++i];
        } else if (arg == "--samples" && i + 1 < argc) {
            samples = std::max(1, std::atoi(argv[++i]));
        } else if (arg == "--hz" && i + 1 < argc) {
            hz = std::atoi(argv[++i]);
        } else if (arg == "--seconds" && i + 1 < argc) {
            seconds = std::max(0.5, std::atof(argv[++i]));
        } else if (arg == "--width" && i + 1 < argc) {
            width = std::max(320, std::atoi(argv[++i]));
        } else if (arg == "--height" && i + 1 < argc) {
            height = std::max(240, std::atoi(argv[++i]));
        } else if (arg == "--startup-only") {
            const double startup_ms = wsa_bench::ElapsedMs(proc_t0, std::chrono::steady_clock::now());
            std::printf(
                "WSA_BENCH_STARTUP_JSON={\"platform\":\"host_win_x64\",\"startup_ms\":%.3f,\"working_set_mb\":%.2f}\n",
                startup_ms,
                GetProcessWorkingSetMb());
            return 0;
        } else {
            std::fprintf(stderr, "Unknown argument: %s\n", arg.c_str());
            return 2;
        }
    }

    if (mode == "cpu") {
        const auto suite = wsa_bench::RunCpuBenchmarkSuite(samples);
        const double ws_mb = GetProcessWorkingSetMb();
        const std::string cpu_json = wsa_bench::FormatCpuSuiteJson(suite);
        std::printf(
            "WSA_BENCH_CPU_JSON={\"platform\":\"host_win_x64\",\"working_set_mb\":%.2f,\"suite\":%s}\n",
            ws_mb,
            cpu_json.c_str());
        return suite.roundtrip_ok ? 0 : 1;
    }
    if (mode == "gpu") {
        return RunGpuBench(hz, seconds, width, height);
    }

    std::fprintf(stderr, "Unsupported --mode: %s (expected cpu or gpu)\n", mode.c_str());
    return 2;
}
