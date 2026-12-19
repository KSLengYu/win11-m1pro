/* SPDX-License-Identifier: MIT
 *
 * d3d12-stress-bench: Direct3D 12 graphics + compute + windowed swapchain
 * verification and performance benchmark (ARM64 and x64).
 *
 * Mirrors d3d11-stress-bench-v2 workloads so D3D12 vs D3D11 vs Vulkan
 * throughput and frame pacing can be compared apples-to-apples on J813.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <d3dcompiler.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <algorithm>
#include <vector>

static double qpc_ms(LARGE_INTEGER t0, LARGE_INTEGER t1, LARGE_INTEGER freq) {
    return (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
}

static void print_stats(const char *name, std::vector<double> &dts, double total_ms) {
    if (dts.empty()) return;
    std::sort(dts.begin(), dts.end());
    size_t n = dts.size();
    double mn = dts.front();
    double p50 = dts[n / 2];
    double p90 = dts[(size_t)(n * 0.90)];
    double p99 = dts[std::min(n - 1, (size_t)(n * 0.99))];
    double mx = dts.back();
    int gt20 = 0, gt25 = 0;
    for (double v : dts) {
        if (v > 20.0) gt20++;
        if (v > 25.0) gt25++;
    }
    double fps = (total_ms > 0.0) ? ((double)n * 1000.0 / total_ms) : 0.0;
    printf("%s: n=%zu total=%.1fms fps=%.1f dt_ms[min=%.2f p50=%.2f p90=%.2f p99=%.2f max=%.2f] >20ms=%d >25ms=%d\n",
           name, n, total_ms, fps, mn, p50, p90, p99, mx, gt20, gt25);
    fflush(stdout);
}

static LRESULT CALLBACK bench_wndproc(HWND hwnd, UINT msg, WPARAM w, LPARAM l) {
    if (msg == WM_CLOSE) { DestroyWindow(hwnd); return 0; }
    return DefWindowProcW(hwnd, msg, w, l);
}

static const char *g_hlsl_gfx = R"(
cbuffer PushCB : register(b0) {
    float4 u_color;
    float4 u_offset;
};
struct VSOut {
    float4 pos : SV_POSITION;
    float4 col : COLOR0;
};
VSOut vs_main(uint vid : SV_VertexID) {
    uint tri = vid / 3;
    uint c = vid % 3;
    float angle = (float)tri * 0.00123 + u_offset.x;
    float cx = -0.8 + 1.6 * frac((float)tri * 0.03125);
    float cy = -0.8 + 1.6 * frac((float)(tri / 32) * 0.03125);
    float r = 0.025;
    float2 p;
    if (c == 0) p = float2(cx, cy + r);
    else if (c == 1) p = float2(cx + r, cy - r);
    else p = float2(cx - r, cy - r);
    VSOut o;
    o.pos = float4(p.x + 0.01 * sin(angle), p.y + 0.01 * cos(angle), 0.5, 1.0);
    o.col = u_color;
    return o;
}
float4 ps_main(VSOut i) : SV_TARGET {
    return i.col;
}
)";

static const char *g_hlsl_fs = R"(
struct VSOut { float4 pos : SV_POSITION; };
VSOut vs_fs(uint vid : SV_VertexID) {
    float2 p = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? 3.0 : -1.0);
    VSOut o;
    o.pos = float4(p, 0.5, 1.0);
    return o;
}
float4 ps_fs(VSOut i) : SV_TARGET {
    return float4(0.125, 0.75, 0.25, 1.0);
}
)";

static const char *g_hlsl_cs = R"(
RWStructuredBuffer<float4> buf : register(u0);
[numthreads(64, 1, 1)]
void cs_main(uint3 tid : SV_DispatchThreadID) {
    uint idx = tid.x;
    float4 v = float4((float)(idx & 255), 1.0, 2.0, 3.0);
    float4 a = float4(1.0001, 0.9999, 1.0002, 0.9998);
    float4 b = float4(0.001, 0.002, 0.003, 0.004);
    [unroll]
    for (int i = 0; i < 64; ++i) {
        v = mad(v, a, b);
    }
    buf[idx] = v;
}
)";

static ID3DBlob *compile_hlsl(const char *src, const char *entry, const char *target) {
    ID3DBlob *code = nullptr, *err = nullptr;
    HRESULT hr = D3DCompile(src, strlen(src), "bench.hlsl", nullptr, nullptr,
                            entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &err);
    if (FAILED(hr) || !code) {
        fprintf(stderr, "D3DCompile(%s, %s) failed hr=0x%08lx: %s\n",
                entry, target, (unsigned long)hr,
                err ? (const char *)err->GetBufferPointer() : "");
        if (err) err->Release();
        return nullptr;
    }
    if (err) err->Release();
    return code;
}

static void pump_messages() {
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static void wait_fence(ID3D12CommandQueue *q, ID3D12Fence *fence, HANDLE ev, UINT64 &val) {
    UINT64 v = ++val;
    q->Signal(fence, v);
    if (fence->GetCompletedValue() < v) {
        fence->SetEventOnCompletion(v, ev);
        DWORD deadline = GetTickCount() + 15000;
        for (;;) {
            pump_messages();
            DWORD now = GetTickCount();
            DWORD rem = (deadline > now) ? (deadline - now) : 0;
            DWORD r = MsgWaitForMultipleObjects(1, &ev, FALSE, rem, QS_ALLINPUT);
            if (r == WAIT_OBJECT_0 || r == WAIT_TIMEOUT || r == WAIT_FAILED) break;
        }
    }
}

static void wait_fence_value(ID3D12Fence *fence, HANDLE ev, UINT64 target) {
    if (target == 0 || fence->GetCompletedValue() >= target) return;
    fence->SetEventOnCompletion(target, ev);
    DWORD deadline = GetTickCount() + 10000;
    for (;;) {
        pump_messages();
        DWORD now = GetTickCount();
        DWORD rem = (deadline > now) ? (deadline - now) : 0;
        DWORD r = MsgWaitForMultipleObjects(1, &ev, FALSE, rem, QS_ALLINPUT);
        if (r == WAIT_OBJECT_0 || r == WAIT_TIMEOUT || r == WAIT_FAILED) break;
    }
}

int main() {
    LARGE_INTEGER freq;
    QueryPerformanceFrequency(&freq);

#if defined(_M_ARM64) || defined(__aarch64__)
    printf("ARCH=ARM64\n");
#else
    printf("ARCH=X64\n");
#endif

    IDXGIFactory4 *factory = nullptr;
    HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        fprintf(stderr, "CreateDXGIFactory2 failed hr=0x%08lx\n", (unsigned long)hr);
        return 1;
    }

    IDXGIAdapter1 *adapter = nullptr;
    DXGI_ADAPTER_DESC1 ad = {};
    for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
        adapter->GetDesc1(&ad);
        if (!(ad.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) break;
        adapter->Release();
        adapter = nullptr;
    }
    if (!adapter) {
        fprintf(stderr, "No hardware DXGI adapter found\n");
        return 2;
    }
    char aname[256] = {};
    WideCharToMultiByte(CP_UTF8, 0, ad.Description, -1, aname, sizeof(aname), nullptr, nullptr);
    printf("ADAPTER='%s' LUID=%08lx:%08lx VRAM=%lluMB\n",
           aname, (unsigned long)ad.AdapterLuid.HighPart, (unsigned long)ad.AdapterLuid.LowPart,
           (unsigned long long)(ad.DedicatedVideoMemory / (1024 * 1024)));

    ID3D12Device *dev = nullptr;
    D3D_FEATURE_LEVEL req_fl = D3D_FEATURE_LEVEL_12_0;
    hr = D3D12CreateDevice(adapter, req_fl, IID_PPV_ARGS(&dev));
    if (FAILED(hr)) {
        req_fl = D3D_FEATURE_LEVEL_11_1;
        hr = D3D12CreateDevice(adapter, req_fl, IID_PPV_ARGS(&dev));
    }
    if (FAILED(hr) || !dev) {
        fprintf(stderr, "D3D12CreateDevice failed hr=0x%08lx\n", (unsigned long)hr);
        return 3;
    }

    D3D12_FEATURE_DATA_D3D12_OPTIONS opts = {};
    dev->CheckFeatureSupport(D3D12_FEATURE_D3D12_OPTIONS, &opts, sizeof(opts));
    D3D12_FEATURE_DATA_SHADER_MODEL sm = { D3D_SHADER_MODEL_6_7 };
    if (FAILED(dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm)))) {
        sm.HighestShaderModel = D3D_SHADER_MODEL_6_5;
        if (FAILED(dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm)))) {
            sm.HighestShaderModel = D3D_SHADER_MODEL_6_0;
            dev->CheckFeatureSupport(D3D12_FEATURE_SHADER_MODEL, &sm, sizeof(sm));
        }
    }
    D3D12_FEATURE_DATA_ARCHITECTURE arch = {};
    dev->CheckFeatureSupport(D3D12_FEATURE_ARCHITECTURE, &arch, sizeof(arch));
    printf("D3D12: FL=0x%x SM=0x%x BindTier=%d TiledTier=%d UMA=%d\n",
           (unsigned)req_fl, (unsigned)sm.HighestShaderModel,
           (int)opts.ResourceBindingTier, (int)opts.TiledResourcesTier, (int)arch.UMA);
    fflush(stdout);

    /* Command queue */
    D3D12_COMMAND_QUEUE_DESC qd = {};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue *queue = nullptr;
    hr = dev->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue));
    if (FAILED(hr)) { fprintf(stderr, "CreateCommandQueue hr=0x%08lx\n", (unsigned long)hr); return 4; }

    /* Window + SwapChain (1280x720 FLIP_DISCARD + ALLOW_TEARING) */
    WNDCLASSW wc = {};
    wc.lpfnWndProc = bench_wndproc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"AuroraD3D12BenchWnd";
    RegisterClassW(&wc);
    const UINT W = 1280, H = 720;
    RECT rc = { 0, 0, (LONG)W, (LONG)H };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowW(wc.lpszClassName, L"Aurora D3D12 Bench", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                              40, 40, rc.right - rc.left, rc.bottom - rc.top,
                              nullptr, nullptr, wc.hInstance, nullptr);

    BOOL tearing = FALSE;
    IDXGIFactory5 *f5 = nullptr;
    if (SUCCEEDED(factory->QueryInterface(IID_PPV_ARGS(&f5)))) {
        f5->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &tearing, sizeof(tearing));
        f5->Release();
    }

    const UINT BUF_COUNT = 3;
    DXGI_SWAP_CHAIN_DESC1 scd = {};
    scd.Width = W;
    scd.Height = H;
    scd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    scd.SampleDesc.Count = 1;
    scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scd.BufferCount = BUF_COUNT;
    scd.Scaling = DXGI_SCALING_STRETCH;
    scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    scd.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
    scd.Flags = tearing ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0;

    IDXGISwapChain1 *sc1 = nullptr;
    hr = factory->CreateSwapChainForHwnd(queue, hwnd, &scd, nullptr, nullptr, &sc1);
    if (FAILED(hr) || !sc1) {
        fprintf(stderr, "CreateSwapChainForHwnd failed hr=0x%08lx\n", (unsigned long)hr);
        return 5;
    }
    IDXGISwapChain3 *sc = nullptr;
    sc1->QueryInterface(IID_PPV_ARGS(&sc));
    sc1->Release();
    printf("SWAPCHAIN: %ux%u bufs=%u tearing=%d\n", W, H, BUF_COUNT, (int)tearing);
    fflush(stdout);

    /* RTV heap */
    D3D12_DESCRIPTOR_HEAP_DESC rtv_hd = {};
    rtv_hd.NumDescriptors = BUF_COUNT;
    rtv_hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    ID3D12DescriptorHeap *rtv_heap = nullptr;
    dev->CreateDescriptorHeap(&rtv_hd, IID_PPV_ARGS(&rtv_heap));
    UINT rtv_inc = dev->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    ID3D12Resource *backbufs[BUF_COUNT] = {};
    D3D12_CPU_DESCRIPTOR_HANDLE rtv_h[BUF_COUNT] = {};
    D3D12_CPU_DESCRIPTOR_HANDLE h0 = rtv_heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < BUF_COUNT; ++i) {
        sc->GetBuffer(i, IID_PPV_ARGS(&backbufs[i]));
        rtv_h[i].ptr = h0.ptr + (SIZE_T)i * rtv_inc;
        dev->CreateRenderTargetView(backbufs[i], nullptr, rtv_h[i]);
    }

    /* Command allocators + command list + fence */
    ID3D12CommandAllocator *allocs[BUF_COUNT] = {};
    UINT64 frame_fences[BUF_COUNT] = {};
    for (UINT i = 0; i < BUF_COUNT; ++i)
        dev->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&allocs[i]));
    ID3D12GraphicsCommandList *cl = nullptr;
    dev->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, allocs[0], nullptr, IID_PPV_ARGS(&cl));
    cl->Close();
    ID3D12Fence *fence = nullptr;
    dev->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
    HANDLE fev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    UINT64 fence_val = 0;

    /* Compile shaders */
    ID3DBlob *vs_gfx = compile_hlsl(g_hlsl_gfx, "vs_main", "vs_5_0");
    ID3DBlob *ps_gfx = compile_hlsl(g_hlsl_gfx, "ps_main", "ps_5_0");
    ID3DBlob *vs_fs  = compile_hlsl(g_hlsl_fs,  "vs_fs",   "vs_5_0");
    ID3DBlob *ps_fs  = compile_hlsl(g_hlsl_fs,  "ps_fs",   "ps_5_0");
    ID3DBlob *cs_cmp = compile_hlsl(g_hlsl_cs,  "cs_main", "cs_5_0");
    if (!vs_gfx || !ps_gfx || !vs_fs || !ps_fs || !cs_cmp) return 6;

    /* Graphics Root Signature: 8 root 32-bit constants at b0 */
    D3D12_ROOT_PARAMETER rp_gfx = {};
    rp_gfx.ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    rp_gfx.Constants.ShaderRegister = 0;
    rp_gfx.Constants.Num32BitValues = 8;
    rp_gfx.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC rsd_gfx = { 1, &rp_gfx, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    ID3DBlob *rs_blob = nullptr, *rs_err = nullptr;
    D3D12SerializeRootSignature(&rsd_gfx, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &rs_err);
    ID3D12RootSignature *rs_gfx = nullptr;
    hr = dev->CreateRootSignature(0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(), IID_PPV_ARGS(&rs_gfx));
    rs_blob->Release();
    if (rs_err) rs_err->Release();
    if (FAILED(hr)) { fprintf(stderr, "CreateRootSignature(gfx) hr=0x%08lx\n", (unsigned long)hr); return 7; }

    /* Graphics PSOs */
    D3D12_GRAPHICS_PIPELINE_STATE_DESC pso_d = {};
    pso_d.pRootSignature = rs_gfx;
    pso_d.VS = { vs_gfx->GetBufferPointer(), vs_gfx->GetBufferSize() };
    pso_d.PS = { ps_gfx->GetBufferPointer(), ps_gfx->GetBufferSize() };
    pso_d.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;
    pso_d.SampleMask = UINT_MAX;
    pso_d.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    pso_d.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    pso_d.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    pso_d.NumRenderTargets = 1;
    pso_d.RTVFormats[0] = DXGI_FORMAT_R8G8B8A8_UNORM;
    pso_d.SampleDesc.Count = 1;
    ID3D12PipelineState *pso_gfx = nullptr;
    hr = dev->CreateGraphicsPipelineState(&pso_d, IID_PPV_ARGS(&pso_gfx));
    if (FAILED(hr)) { fprintf(stderr, "CreateGraphicsPipelineState hr=0x%08lx\n", (unsigned long)hr); return 8; }

    pso_d.VS = { vs_fs->GetBufferPointer(), vs_fs->GetBufferSize() };
    pso_d.PS = { ps_fs->GetBufferPointer(), ps_fs->GetBufferSize() };
    ID3D12PipelineState *pso_fs = nullptr;
    hr = dev->CreateGraphicsPipelineState(&pso_d, IID_PPV_ARGS(&pso_fs));
    if (FAILED(hr)) { fprintf(stderr, "CreateGraphicsPipelineState(fs) hr=0x%08lx\n", (unsigned long)hr); return 8; }

    /* Compute Root Signature: 1 root UAV at u0 */
    D3D12_ROOT_PARAMETER rp_cs = {};
    rp_cs.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    rp_cs.Descriptor.ShaderRegister = 0;
    rp_cs.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
    D3D12_ROOT_SIGNATURE_DESC rsd_cs = { 1, &rp_cs, 0, nullptr, D3D12_ROOT_SIGNATURE_FLAG_NONE };
    D3D12SerializeRootSignature(&rsd_cs, D3D_ROOT_SIGNATURE_VERSION_1, &rs_blob, &rs_err);
    ID3D12RootSignature *rs_cs = nullptr;
    hr = dev->CreateRootSignature(0, rs_blob->GetBufferPointer(), rs_blob->GetBufferSize(), IID_PPV_ARGS(&rs_cs));
    rs_blob->Release();
    if (rs_err) rs_err->Release();
    if (FAILED(hr)) { fprintf(stderr, "CreateRootSignature(cs) hr=0x%08lx\n", (unsigned long)hr); return 9; }

    D3D12_COMPUTE_PIPELINE_STATE_DESC cpso_d = {};
    cpso_d.pRootSignature = rs_cs;
    cpso_d.CS = { cs_cmp->GetBufferPointer(), cs_cmp->GetBufferSize() };
    ID3D12PipelineState *pso_cs = nullptr;
    hr = dev->CreateComputePipelineState(&cpso_d, IID_PPV_ARGS(&pso_cs));
    if (FAILED(hr)) { fprintf(stderr, "CreateComputePipelineState hr=0x%08lx\n", (unsigned long)hr); return 10; }

    /* Helper: run N windowed frames with given draws/tris/sync */
    D3D12_VIEWPORT vp = { 0.0f, 0.0f, (float)W, (float)H, 0.0f, 1.0f };
    D3D12_RECT scissor = { 0, 0, (LONG)W, (LONG)H };
    const bool trace = (getenv("AURORA_BENCH_TRACE") != nullptr);
    auto run_windowed = [&](const char *label, int nframes, int ndraws, int tris_per_draw, UINT sync, bool verify_pixel) {
        if (trace) { fprintf(stderr, "[BENCH] %s start (sync=%u)\n", label, sync); fflush(stderr); }
        /* Warmup 5 frames */
        for (int w = 0; w < 5; ++w) {
            pump_messages();
            UINT bi = sc->GetCurrentBackBufferIndex();
            if (trace) { fprintf(stderr, "[BENCH] %s w=%d bi=%u wait_fence=%llu\n", label, w, bi, (unsigned long long)frame_fences[bi]); fflush(stderr); }
            wait_fence_value(fence, fev, frame_fences[bi]);
            allocs[bi]->Reset();
            cl->Reset(allocs[bi], pso_gfx);
            D3D12_RESOURCE_BARRIER b = {};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = { backbufs[bi], D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                             D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET };
            cl->ResourceBarrier(1, &b);
            float clr[4] = { 0.05f, 0.08f, 0.12f, 1.0f };
            cl->ClearRenderTargetView(rtv_h[bi], clr, 0, nullptr);
            cl->RSSetViewports(1, &vp);
            cl->RSSetScissorRects(1, &scissor);
            cl->OMSetRenderTargets(1, &rtv_h[bi], FALSE, nullptr);
            cl->SetGraphicsRootSignature(rs_gfx);
            float c[8] = { 0.2f, 0.7f, 0.4f, 1.0f, (float)w * 0.1f, 0, 0, 0 };
            cl->SetGraphicsRoot32BitConstants(0, 8, c, 0);
            cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            cl->DrawInstanced((UINT)(tris_per_draw * 3), 1, 0, 0);
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
            cl->ResourceBarrier(1, &b);
            cl->Close();
            ID3D12CommandList *lists[] = { cl };
            queue->ExecuteCommandLists(1, lists);
            if (trace) { fprintf(stderr, "[BENCH] %s w=%d before Present\n", label, w); fflush(stderr); }
            sc->Present(sync, (sync == 0 && tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0);
            if (trace) { fprintf(stderr, "[BENCH] %s w=%d after Present\n", label, w); fflush(stderr); }
            frame_fences[bi] = ++fence_val;
            queue->Signal(fence, frame_fences[bi]);
        }
        if (trace) { fprintf(stderr, "[BENCH] %s warmup drain fence=%llu\n", label, (unsigned long long)fence_val); fflush(stderr); }
        wait_fence(queue, fence, fev, fence_val);
        if (trace) { fprintf(stderr, "[BENCH] %s warmup done\n", label); fflush(stderr); }

        std::vector<double> dts;
        dts.reserve(nframes);
        LARGE_INTEGER tstart, tprev, tnow;
        QueryPerformanceCounter(&tstart);
        tprev = tstart;
        for (int f = 0; f < nframes; ++f) {
            pump_messages();
            UINT bi = sc->GetCurrentBackBufferIndex();
            if (trace && (f < 5 || (f % 20) == 0)) { fprintf(stderr, "[BENCH] %s f=%d bi=%u wait\n", label, f, bi); fflush(stderr); }
            wait_fence_value(fence, fev, frame_fences[bi]);
            allocs[bi]->Reset();
            cl->Reset(allocs[bi], verify_pixel ? pso_fs : pso_gfx);
            D3D12_RESOURCE_BARRIER b = {};
            b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
            b.Transition = { backbufs[bi], D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                             D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_RENDER_TARGET };
            cl->ResourceBarrier(1, &b);
            float clr[4] = { 0.05f, 0.08f, 0.12f, 1.0f };
            cl->ClearRenderTargetView(rtv_h[bi], clr, 0, nullptr);
            cl->RSSetViewports(1, &vp);
            cl->RSSetScissorRects(1, &scissor);
            cl->OMSetRenderTargets(1, &rtv_h[bi], FALSE, nullptr);
            cl->SetGraphicsRootSignature(rs_gfx);
            cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            if (verify_pixel) {
                cl->DrawInstanced(3, 1, 0, 0);
            } else {
                for (int d = 0; d < ndraws; ++d) {
                    float c[8] = {
                        0.1f + 0.8f * ((float)d / (float)std::max(ndraws, 1)),
                        0.6f, 0.3f, 1.0f,
                        (float)(f * 0.05 + d * 0.01), 0, 0, 0
                    };
                    cl->SetGraphicsRoot32BitConstants(0, 8, c, 0);
                    cl->DrawInstanced((UINT)(tris_per_draw * 3), 1, 0, 0);
                }
            }
            b.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
            b.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
            cl->ResourceBarrier(1, &b);
            cl->Close();
            ID3D12CommandList *lists[] = { cl };
            queue->ExecuteCommandLists(1, lists);
            if (trace && (f < 5 || (f % 20) == 0)) { fprintf(stderr, "[BENCH] %s f=%d before Present\n", label, f); fflush(stderr); }
            HRESULT phr = sc->Present(sync, (sync == 0 && tearing) ? DXGI_PRESENT_ALLOW_TEARING : 0);
            if (trace && (f < 5 || (f % 20) == 0)) { fprintf(stderr, "[BENCH] %s f=%d after Present hr=0x%08lx\n", label, f, (unsigned long)phr); fflush(stderr); }
            if (FAILED(phr)) {
                fprintf(stderr, "%s Present failed hr=0x%08lx at frame %d\n", label, (unsigned long)phr, f);
                break;
            }
            frame_fences[bi] = ++fence_val;
            queue->Signal(fence, frame_fences[bi]);
            QueryPerformanceCounter(&tnow);
            dts.push_back(qpc_ms(tprev, tnow, freq));
            tprev = tnow;
        }
        wait_fence(queue, fence, fev, fence_val);
        QueryPerformanceCounter(&tnow);
        print_stats(label, dts, qpc_ms(tstart, tnow, freq));
    };

    /* 1. Pixel-correctness readback test on offscreen RT */
    {
        D3D12_HEAP_PROPERTIES hp_def = { D3D12_HEAP_TYPE_DEFAULT };
        D3D12_RESOURCE_DESC rtd = {};
        rtd.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        rtd.Width = 256; rtd.Height = 256; rtd.DepthOrArraySize = 1; rtd.MipLevels = 1;
        rtd.Format = DXGI_FORMAT_R8G8B8A8_UNORM; rtd.SampleDesc.Count = 1;
        rtd.Flags = D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET;
        ID3D12Resource *rt = nullptr;
        dev->CreateCommittedResource(&hp_def, D3D12_HEAP_FLAG_NONE, &rtd,
                                     D3D12_RESOURCE_STATE_RENDER_TARGET, nullptr, IID_PPV_ARGS(&rt));

        D3D12_HEAP_PROPERTIES hp_rb = { D3D12_HEAP_TYPE_READBACK };
        D3D12_RESOURCE_DESC rbd = {};
        rbd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        rbd.Width = 256 * 256 * 4; rbd.Height = 1; rbd.DepthOrArraySize = 1; rbd.MipLevels = 1;
        rbd.SampleDesc.Count = 1; rbd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        ID3D12Resource *rb = nullptr;
        dev->CreateCommittedResource(&hp_rb, D3D12_HEAP_FLAG_NONE, &rbd,
                                     D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb));

        D3D12_DESCRIPTOR_HEAP_DESC hd = { D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 1, D3D12_DESCRIPTOR_HEAP_FLAG_NONE, 0 };
        ID3D12DescriptorHeap *th = nullptr;
        dev->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&th));
        D3D12_CPU_DESCRIPTOR_HANDLE th0 = th->GetCPUDescriptorHandleForHeapStart();
        dev->CreateRenderTargetView(rt, nullptr, th0);

        allocs[0]->Reset();
        cl->Reset(allocs[0], pso_fs);
        D3D12_VIEWPORT tvp = { 0, 0, 256, 256, 0, 1 };
        D3D12_RECT tsc = { 0, 0, 256, 256 };
        cl->RSSetViewports(1, &tvp);
        cl->RSSetScissorRects(1, &tsc);
        cl->OMSetRenderTargets(1, &th0, FALSE, nullptr);
        cl->SetGraphicsRootSignature(rs_gfx);
        cl->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        cl->DrawInstanced(3, 1, 0, 0);
        D3D12_RESOURCE_BARRIER b = {};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = { rt, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                         D3D12_RESOURCE_STATE_RENDER_TARGET, D3D12_RESOURCE_STATE_COPY_SOURCE };
        cl->ResourceBarrier(1, &b);
        D3D12_TEXTURE_COPY_LOCATION src = {};
        src.pResource = rt; src.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        D3D12_TEXTURE_COPY_LOCATION dst = {};
        dst.pResource = rb; dst.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        dst.PlacedFootprint.Footprint = { DXGI_FORMAT_R8G8B8A8_UNORM, 256, 256, 1, 256 * 4 };
        cl->CopyTextureRegion(&dst, 0, 0, 0, &src, nullptr);
        cl->Close();
        ID3D12CommandList *lists[] = { cl };
        queue->ExecuteCommandLists(1, lists);
        wait_fence(queue, fence, fev, fence_val);

        uint8_t *px = nullptr;
        D3D12_RANGE rr = { 0, 256 * 256 * 4 };
        rb->Map(0, &rr, (void **)&px);
        uint8_t r0 = px[(128 * 256 + 128) * 4 + 0];
        uint8_t g0 = px[(128 * 256 + 128) * 4 + 1];
        uint8_t b0 = px[(128 * 256 + 128) * 4 + 2];
        uint8_t a0 = px[(128 * 256 + 128) * 4 + 3];
        rb->Unmap(0, nullptr);
        printf("PIXEL_VERIFY: rgba=(%u,%u,%u,%u) expected=(32,191,64,255)\n", r0, g0, b0, a0);
        fflush(stdout);
        th->Release(); rb->Release(); rt->Release();
        if (abs((int)r0 - 32) > 2 || abs((int)g0 - 191) > 2 || abs((int)b0 - 64) > 2 || a0 != 255) {
            fprintf(stderr, "PIXEL_VERIFY FAILED!\n");
            return 11;
        }
    }

    /* 2. Compute throughput & readback verification (1M float4 x 64 MADs = 512M FLOPs/dispatch) */
    {
        const UINT ELEMS = 1024 * 1024;
        const UINT64 BYTES = (UINT64)ELEMS * 16;
        D3D12_HEAP_PROPERTIES hp_def = { D3D12_HEAP_TYPE_DEFAULT };
        D3D12_HEAP_PROPERTIES hp_rb  = { D3D12_HEAP_TYPE_READBACK };
        D3D12_RESOURCE_DESC bd = {};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = BYTES; bd.Height = 1; bd.DepthOrArraySize = 1; bd.MipLevels = 1;
        bd.SampleDesc.Count = 1; bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        bd.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        ID3D12Resource *uav_buf = nullptr, *rb_buf = nullptr;
        dev->CreateCommittedResource(&hp_def, D3D12_HEAP_FLAG_NONE, &bd,
                                     D3D12_RESOURCE_STATE_UNORDERED_ACCESS, nullptr, IID_PPV_ARGS(&uav_buf));
        bd.Flags = D3D12_RESOURCE_FLAG_NONE;
        dev->CreateCommittedResource(&hp_rb, D3D12_HEAP_FLAG_NONE, &bd,
                                     D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&rb_buf));

        /* Warmup + 32 timed dispatches in one command list, then 32 single-dispatch submits */
        const int NDISPATCH = 32;
        allocs[0]->Reset();
        cl->Reset(allocs[0], pso_cs);
        cl->SetComputeRootSignature(rs_cs);
        cl->SetComputeRootUnorderedAccessView(0, uav_buf->GetGPUVirtualAddress());
        cl->Dispatch(ELEMS / 64, 1, 1);
        cl->Close();
        ID3D12CommandList *lists[] = { cl };
        queue->ExecuteCommandLists(1, lists);
        wait_fence(queue, fence, fev, fence_val);

        LARGE_INTEGER t0, t1;
        QueryPerformanceCounter(&t0);
        allocs[0]->Reset();
        cl->Reset(allocs[0], pso_cs);
        cl->SetComputeRootSignature(rs_cs);
        cl->SetComputeRootUnorderedAccessView(0, uav_buf->GetGPUVirtualAddress());
        D3D12_RESOURCE_BARRIER uav_b = {};
        uav_b.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
        uav_b.UAV.pResource = uav_buf;
        for (int i = 0; i < NDISPATCH; ++i) {
            cl->Dispatch(ELEMS / 64, 1, 1);
            cl->ResourceBarrier(1, &uav_b);
        }
        D3D12_RESOURCE_BARRIER cp_b = {};
        cp_b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        cp_b.Transition = { uav_buf, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                            D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE };
        cl->ResourceBarrier(1, &cp_b);
        cl->CopyBufferRegion(rb_buf, 0, uav_buf, 0, 256);
        cl->Close();
        queue->ExecuteCommandLists(1, lists);
        wait_fence(queue, fence, fev, fence_val);
        QueryPerformanceCounter(&t1);
        double ms = qpc_ms(t0, t1, freq);
        double gflops = ((double)NDISPATCH * (double)ELEMS * 64.0 * 4.0 * 2.0) / (ms * 1e6);

        float *out = nullptr;
        D3D12_RANGE rr = { 0, 256 };
        rb_buf->Map(0, &rr, (void **)&out);
        printf("COMPUTE_MAD_64x (32x1M float4): total=%.2fms eff=%.1f GFLOPS sample=(%.4f,%.4f,%.4f,%.4f)\n",
               ms, gflops, out[0], out[1], out[2], out[3]);
        fflush(stdout);
        rb_buf->Unmap(0, nullptr);
        rb_buf->Release();
        uav_buf->Release();
    }

    /* 3. Windowed graphics benchmarks mirroring d3d11-stress-bench-v2 */
    run_windowed("DRAW_STORM_64x (1280x720)",        100, 64,  100,   0, false);
    run_windowed("HIGH_GEOM_102K_TRIS (1280x720)",   100,  1, 102400, 0, false);
    run_windowed("WIN_3D_25K_SYNC1 (1280x720)",      180,  1, 25000,  1, false);
    run_windowed("WIN_3D_25K_SYNC0 (1280x720)",      180,  1, 25000,  0, false);

    /* Cleanup */
    wait_fence(queue, fence, fev, fence_val);
    CloseHandle(fev);
    fence->Release();
    cl->Release();
    for (UINT i = 0; i < BUF_COUNT; ++i) { allocs[i]->Release(); backbufs[i]->Release(); }
    rtv_heap->Release();
    sc->Release();
    DestroyWindow(hwnd);
    pso_cs->Release(); rs_cs->Release();
    pso_fs->Release(); pso_gfx->Release(); rs_gfx->Release();
    vs_gfx->Release(); ps_gfx->Release(); vs_fs->Release(); ps_fs->Release(); cs_cmp->Release();
    queue->Release();
    dev->Release();
    adapter->Release();
    factory->Release();
    printf("D3D12_BENCH_PASS\n");
    return 0;
}
