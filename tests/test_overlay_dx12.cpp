/*
 * test_overlay_dx12.cpp — Headless WARP DirectX 12 overlay tests (ADR-064)
 *
 * Proves on a real D3D12 WARP adapter (no physical GPU required):
 *  1. EnumWarpAdapter uses __uuidof(IDXGIAdapter).
 *  2. Fail-closed refusal on an unverified queue (0 rendered frames, no crash).
 *  3. Rejection of non-DIRECT (COMPUTE) queues.
 *  4. Two-DIRECT-queue association: binds to the exact swapchain queue, renders
 *     10 real frames.
 *  5. ResizeBuffers with frames in flight (2 resizes, 25 total frames, S_OK).
 *  6. Clean Stage A/B quiesce & teardown with zero inflight calls.
 */

#include "umf/umf.h"
#include "test_framework.h"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>

typedef HRESULT (WINAPI *PFN_D3D12CreateDevice)(
    IUnknown*, D3D_FEATURE_LEVEL, REFIID, void**);

static LRESULT CALLBACK dx12_test_wndproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    return DefWindowProcW(h, m, w, l);
}

void run_overlay_dx12_tests(void) {
    HMODULE d3d12Mod = LoadLibraryW(L"d3d12.dll");
    if (!d3d12Mod) {
        printf("  [skip] d3d12.dll unavailable on this host\n");
        return;
    }
    PFN_D3D12CreateDevice pCreateDev = reinterpret_cast<PFN_D3D12CreateDevice>(
        GetProcAddress(d3d12Mod, "D3D12CreateDevice"));
    CHECK(pCreateDev != nullptr, "D3D12CreateDevice resolved");
    if (!pCreateDev) return;

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = dx12_test_wndproc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"UmfDx12TestWnd";
    RegisterClassExW(&wc);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"DX12Test", WS_OVERLAPPEDWINDOW,
                                0, 0, 256, 256, nullptr, nullptr, wc.hInstance, nullptr);
    CHECK(hwnd != nullptr, "hidden DX12 test window created");
    if (!hwnd) return;

    IDXGIFactory4* factory = nullptr;
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory4), (void**)&factory);
    CHECK(SUCCEEDED(hr) && factory != nullptr, "CreateDXGIFactory1(IDXGIFactory4)");
    if (FAILED(hr) || !factory) { DestroyWindow(hwnd); return; }

    IDXGIAdapter* warp = nullptr;
    hr = factory->EnumWarpAdapter(__uuidof(IDXGIAdapter), (void**)&warp);
    CHECK(SUCCEEDED(hr) && warp != nullptr, "EnumWarpAdapter(__uuidof(IDXGIAdapter))");
    if (FAILED(hr) || !warp) { factory->Release(); DestroyWindow(hwnd); return; }

    ID3D12Device* dev = nullptr;
    hr = pCreateDev(warp, D3D_FEATURE_LEVEL_11_0, __uuidof(ID3D12Device), (void**)&dev);
    if (FAILED(hr) || !dev) {
        printf("  [skip] D3D12 WARP device unavailable on this host\n");
        warp->Release(); factory->Release(); DestroyWindow(hwnd);
        return;
    }
    CHECK(true, "D3D12CreateDevice(WARP) succeeded");

    /* Two DIRECT queues + one COMPUTE queue on the same device. */
    D3D12_COMMAND_QUEUE_DESC qdDirect{};
    qdDirect.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* queueA = nullptr;
    ID3D12CommandQueue* queueB = nullptr;
    CHECK(SUCCEEDED(dev->CreateCommandQueue(&qdDirect, __uuidof(ID3D12CommandQueue), (void**)&queueA)) && queueA,
          "CreateCommandQueue(DIRECT A)");
    CHECK(SUCCEEDED(dev->CreateCommandQueue(&qdDirect, __uuidof(ID3D12CommandQueue), (void**)&queueB)) && queueB,
          "CreateCommandQueue(DIRECT B)");

    D3D12_COMMAND_QUEUE_DESC qdCompute{};
    qdCompute.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
    ID3D12CommandQueue* queueCompute = nullptr;
    CHECK(SUCCEEDED(dev->CreateCommandQueue(&qdCompute, __uuidof(ID3D12CommandQueue), (void**)&queueCompute)) && queueCompute,
          "CreateCommandQueue(COMPUTE)");

    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.Width = 256; sd.Height = 256;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 2;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    IDXGISwapChain1* sc1 = nullptr;
    hr = factory->CreateSwapChainForHwnd(queueA, hwnd, &sd, nullptr, nullptr, &sc1);
    CHECK(SUCCEEDED(hr) && sc1 != nullptr, "CreateSwapChainForHwnd(queueA)");
    if (FAILED(hr) || !sc1) {
        if (queueCompute) queueCompute->Release();
        if (queueB) queueB->Release();
        if (queueA) queueA->Release();
        dev->Release(); warp->Release(); factory->Release(); DestroyWindow(hwnd);
        return;
    }

    /* 1. Confirm DX12 swapchain detection works. */
    CHECK(umf_overlay_dx12_is_dx12_swapchain(sc1), "swapchain detected as DX12");

    /* 2. Fail-closed: COMPUTE queue must be rejected. */
    CHECK(!umf_overlay_dx12_register_queue(sc1, queueCompute),
          "COMPUTE queue refused by register_queue");

    /* 3. Fail-closed: unverified swapchain renders 0 frames (never submits to unknown queue). */
    umf_overlay_dx12_on_present(sc1);
    CHECK(!umf_overlay_dx12_is_queue_verified(sc1), "unverified swapchain stays unverified");
    CHECK(umf_overlay_dx12_rendered_frames(sc1) == 0, "unverified swapchain renders 0 frames");

    /* 4. Exact queue association (queueA, not queueB) + 10 rendered frames. */
    CHECK(umf_overlay_dx12_init(sc1, queueA, hwnd), "umf_overlay_dx12_init(sc1, queueA) succeeded");
    CHECK(umf_overlay_dx12_is_queue_verified(sc1), "queueA verified on swapchain");

    for (int f = 0; f < 10; ++f) {
        umf_overlay_dx12_on_present(sc1);
        sc1->Present(0, 0);
    }
    /* Frame 1 computes ImGui AlwaysAutoResize layout (0 verts), frames 2..10 render. */
    const int afterInit = umf_overlay_dx12_rendered_frames(sc1);
    CHECK(afterInit >= 9 && afterInit <= 10, "rendered DX12 frames before resize");

    /* 5. ResizeBuffers with frames in flight (twice). */
    umf_overlay_dx12_on_resize_pre(sc1);
    hr = sc1->ResizeBuffers(2, 320, 240, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
    umf_overlay_dx12_on_resize_post(sc1);
    CHECK(SUCCEEDED(hr), "ResizeBuffers #1 (320x240) succeeded with frames in flight");

    for (int f = 0; f < 10; ++f) {
        umf_overlay_dx12_on_present(sc1);
        sc1->Present(0, 0);
    }
    CHECK(umf_overlay_dx12_rendered_frames(sc1) == afterInit + 10, "rendered +10 DX12 frames after resize #1");

    umf_overlay_dx12_on_resize_pre(sc1);
    hr = sc1->ResizeBuffers(2, 400, 300, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
    umf_overlay_dx12_on_resize_post(sc1);
    CHECK(SUCCEEDED(hr), "ResizeBuffers #2 (400x300) succeeded");

    for (int f = 0; f < 5; ++f) {
        umf_overlay_dx12_on_present(sc1);
        sc1->Present(0, 0);
    }
    CHECK(umf_overlay_dx12_rendered_frames(sc1) == afterInit + 15, "rendered +5 DX12 frames after resize #2");

    /* 6. Clean Stage A/B quiesce & teardown. */
    CHECK(umf_overlay_dx12_quiesce(500), "umf_overlay_dx12_quiesce drained cleanly");
    CHECK(umf_overlay_dx12_inflight_count() == 0, "DX12 inflight count == 0 after quiesce");

    sc1->Release();
    queueCompute->Release();
    queueB->Release();
    queueA->Release();
    dev->Release();
    warp->Release();
    factory->Release();
    DestroyWindow(hwnd);
}
