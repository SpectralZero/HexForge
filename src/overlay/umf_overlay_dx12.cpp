/*
 * umf_overlay_dx12.cpp — §OVERLAY: DirectX 12 in-target Dear ImGui overlay (ADR-064)
 *
 * Self-contained ImGui ImDrawData* -> D3D12 renderer:
 *  - Zero static d3d12.lib / d3d12.dll import (resolved dynamically only when
 *    GetModuleHandleW(L"d3d12.dll") is non-null).
 *  - Bounded per-swapchain table (up to 8 swapchains), keyed by IDXGISwapChain3*.
 *  - Per-backbuffer FrameCtx ring (up to 8 buffers): each owns its own
 *    ID3D12CommandAllocator + upload VB/IB grown only after bounded fence wait
 *    (immune to OBJECT_DELETED_WHILE_STILL_IN_USE).
 *  - Explicit PRESENT -> RENDER_TARGET -> PRESENT resource barriers.
 *  - Bounded 500 ms fence wait + GetDeviceRemovedReason() guard (never hangs on TDR).
 *  - Verified queue binding: exact registration (CreateSwapChainForHwnd / explicit)
 *    first, then live-device ExecuteCommandLists vtable capture (most recently
 *    submitted DIRECT queue on the exact swapchain ID3D12Device). Never submits
 *    to an unverified queue.
 */

#include "umf_overlay_dx12.hpp"
#include "umf_overlay_model.h"
#include "umf/umf.h"

#include <windows.h>
#include <d3d12.h>
#include <dxgi1_4.h>
#include <d3dcompiler.h>

#include "imgui.h"
#include "imgui_impl_win32.h"

#include <cstdio>
#include <cstring>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

namespace {

constexpr int kMaxSwapchains = 8;
constexpr int kMaxBuffers    = 8;
constexpr int kMaxDevices    = 8;
constexpr DWORD kFenceTimeoutMs = 500;

typedef HRESULT (WINAPI *PFN_D3D12SerializeRootSignature)(
    const D3D12_ROOT_SIGNATURE_DESC*, D3D_ROOT_SIGNATURE_VERSION, ID3DBlob**, ID3DBlob**);
typedef HRESULT (WINAPI *PFN_D3DCompile)(
    LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*,
    LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);
typedef void (STDMETHODCALLTYPE *ExecuteCommandListsFn)(
    ID3D12CommandQueue*, UINT, ID3D12CommandList* const*);

struct FrameCtx {
    ID3D12CommandAllocator* alloc = nullptr;
    ID3D12Resource*         vb    = nullptr;
    size_t                  vbCap = 0;
    ID3D12Resource*         ib    = nullptr;
    size_t                  ibCap = 0;
    uint64_t                fenceValue = 0;
};

struct Dx12Slot {
    bool                   used = false;
    IDXGISwapChain3*       sc = nullptr;        /* un-AddRef'd identity key */
    ID3D12Device*          device = nullptr;
    ID3D12CommandQueue*    queue = nullptr;     /* verified DIRECT queue */
    bool                   queueExact = false;  /* true if registered explicitly / via CreateSwapChain */
    bool                   queueVerified = false;
    bool                   deviceLost = false;
    bool                   rtvsReady = false;
    bool                   pipelineReady = false;
    int                    waitFrames = 0;
    int                    renderedFrames = 0;

    UINT                   bufferCount = 0;
    DXGI_FORMAT            rtvFormat = DXGI_FORMAT_UNKNOWN;
    UINT                   rtvDescSize = 0;
    ID3D12DescriptorHeap*  rtvHeap = nullptr;
    ID3D12DescriptorHeap*  srvHeap = nullptr;
    ID3D12Resource*        backbuffers[kMaxBuffers] = {};
    D3D12_CPU_DESCRIPTOR_HANDLE rtvHandles[kMaxBuffers] = {};
    FrameCtx               frames[kMaxBuffers] = {};

    ID3D12GraphicsCommandList* cmdList = nullptr;
    ID3D12RootSignature*       rootSig = nullptr;
    ID3D12PipelineState*       pso = nullptr;
    ID3D12Resource*            fontTex = nullptr;
    ID3D12Resource*            fontUpload = nullptr;

    ID3D12Fence*           fence = nullptr;
    HANDLE                 fenceEvent = nullptr;
    uint64_t               nextFence = 1;

    ImGuiContext*          imguiCtx = nullptr;
    HWND                   hwnd = nullptr;
    WNDPROC                origWndProc = nullptr;
    bool                   win32Init = false;
};

struct DevQueueEntry {
    ID3D12Device*       device = nullptr;
    ID3D12CommandQueue* lastDirectQueue = nullptr;
};

SRWLOCK g_queue_lock = SRWLOCK_INIT;
CRITICAL_SECTION g_dx12_cs;
INIT_ONCE g_dx12_cs_once = INIT_ONCE_STATIC_INIT;
Dx12Slot g_slots[kMaxSwapchains] = {};
DevQueueEntry g_devQueues[kMaxDevices] = {};

static BOOL CALLBACK init_dx12_cs_cb(PINIT_ONCE, PVOID, PVOID*) {
    InitializeCriticalSection(&g_dx12_cs);
    return TRUE;
}
static void lock_dx12()   { InitOnceExecuteOnce(&g_dx12_cs_once, init_dx12_cs_cb, nullptr, nullptr); EnterCriticalSection(&g_dx12_cs); }
static void unlock_dx12() { LeaveCriticalSection(&g_dx12_cs); }

static volatile LONG g_inflight = 0;
static volatile LONG g_shutting_down = 0;
static volatile LONG g_need_queue_capture = 0;
static bool g_exec_hooked = false;
static UmfVtableLocation g_loc_exec = {};
static ExecuteCommandListsFn g_orig_exec = nullptr;
static thread_local bool t_in_overlay_exec = false;

static PFN_D3D12SerializeRootSignature g_pfnSerializeRootSig = nullptr;
static PFN_D3DCompile g_pfnD3DCompile = nullptr;
static HMODULE g_d3dcompilerMod = nullptr;

static bool resolve_dx12_procs() {
    if (!g_pfnSerializeRootSig) {
        HMODULE d3d12 = GetModuleHandleW(L"d3d12.dll");
        if (!d3d12) return false;
        g_pfnSerializeRootSig = reinterpret_cast<PFN_D3D12SerializeRootSignature>(
            GetProcAddress(d3d12, "D3D12SerializeRootSignature"));
        if (!g_pfnSerializeRootSig) return false;
    }
    if (!g_pfnD3DCompile) {
        g_d3dcompilerMod = GetModuleHandleW(L"d3dcompiler_47.dll");
        if (!g_d3dcompilerMod) g_d3dcompilerMod = LoadLibraryW(L"d3dcompiler_47.dll");
        if (!g_d3dcompilerMod) return false;
        g_pfnD3DCompile = reinterpret_cast<PFN_D3DCompile>(
            GetProcAddress(g_d3dcompilerMod, "D3DCompile"));
        if (!g_pfnD3DCompile) return false;
    }
    return true;
}

static bool wait_fence_bounded(Dx12Slot& s, uint64_t targetVal) {
    if (!s.fence || !s.fenceEvent || !s.device) return false;
    if (s.device->GetDeviceRemovedReason() != S_OK) {
        s.deviceLost = true;
        return false;
    }
    if (s.fence->GetCompletedValue() >= targetVal) return true;
    if (FAILED(s.fence->SetEventOnCompletion(targetVal, s.fenceEvent))) return false;
    DWORD w = WaitForSingleObject(s.fenceEvent, kFenceTimeoutMs);
    if (w != WAIT_OBJECT_0) {
        if (s.device->GetDeviceRemovedReason() != S_OK) s.deviceLost = true;
        return false;
    }
    return true;
}

static void flush_slot_queue(Dx12Slot& s) {
    if (!s.queue || !s.fence || !s.fenceEvent || s.deviceLost) return;
    if (s.device && s.device->GetDeviceRemovedReason() != S_OK) {
        s.deviceLost = true;
        return;
    }
    const uint64_t val = s.nextFence++;
    if (SUCCEEDED(s.queue->Signal(s.fence, val))) {
        wait_fence_bounded(s, val);
    }
}

static void release_backbuffers(Dx12Slot& s) {
    for (int i = 0; i < kMaxBuffers; ++i) {
        if (s.backbuffers[i]) {
            s.backbuffers[i]->Release();
            s.backbuffers[i] = nullptr;
        }
    }
    s.rtvsReady = false;
}

static void release_slot_resources(Dx12Slot& s) {
    flush_slot_queue(s);
    release_backbuffers(s);

    if (s.origWndProc && s.hwnd && IsWindow(s.hwnd)) {
        SetWindowLongPtrW(s.hwnd, GWLP_WNDPROC, (LONG_PTR)s.origWndProc);
        s.origWndProc = nullptr;
    }
    if (s.imguiCtx) {
        ImGuiContext* prev = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(s.imguiCtx);
        if (s.win32Init) {
            ImGui_ImplWin32_Shutdown();
            s.win32Init = false;
        }
        ImGui::DestroyContext(s.imguiCtx);
        ImGui::SetCurrentContext(prev == s.imguiCtx ? nullptr : prev);
        s.imguiCtx = nullptr;
    }

    for (int i = 0; i < kMaxBuffers; ++i) {
        if (s.frames[i].vb) { s.frames[i].vb->Release(); s.frames[i].vb = nullptr; s.frames[i].vbCap = 0; }
        if (s.frames[i].ib) { s.frames[i].ib->Release(); s.frames[i].ib = nullptr; s.frames[i].ibCap = 0; }
        if (s.frames[i].alloc) { s.frames[i].alloc->Release(); s.frames[i].alloc = nullptr; }
        s.frames[i].fenceValue = 0;
    }
    if (s.cmdList)    { s.cmdList->Release();    s.cmdList = nullptr; }
    if (s.pso)        { s.pso->Release();        s.pso = nullptr; }
    if (s.rootSig)    { s.rootSig->Release();    s.rootSig = nullptr; }
    if (s.fontTex)    { s.fontTex->Release();    s.fontTex = nullptr; }
    if (s.fontUpload) { s.fontUpload->Release(); s.fontUpload = nullptr; }
    if (s.srvHeap)    { s.srvHeap->Release();    s.srvHeap = nullptr; }
    if (s.rtvHeap)    { s.rtvHeap->Release();    s.rtvHeap = nullptr; }
    if (s.fence)      { s.fence->Release();      s.fence = nullptr; }
    if (s.fenceEvent) { CloseHandle(s.fenceEvent); s.fenceEvent = nullptr; }
    if (s.queue)      { s.queue->Release();      s.queue = nullptr; }
    if (s.device)     { s.device->Release();     s.device = nullptr; }

    s.pipelineReady = false;
    s.queueVerified = false;
    s.queueExact = false;
    s.sc = nullptr;
    s.used = false;
}

static Dx12Slot* find_or_alloc_slot_locked(IDXGISwapChain3* sc) {
    Dx12Slot* freeSlot = nullptr;
    for (int i = 0; i < kMaxSwapchains; ++i) {
        if (g_slots[i].used && g_slots[i].sc == sc) return &g_slots[i];
        if (!g_slots[i].used && !freeSlot) freeSlot = &g_slots[i];
    }
    if (!freeSlot) return nullptr;
    *freeSlot = Dx12Slot{};
    freeSlot->used = true;
    freeSlot->sc = sc;
    return freeSlot;
}

static Dx12Slot* find_slot_locked(IDXGISwapChain3* sc) {
    for (int i = 0; i < kMaxSwapchains; ++i) {
        if (g_slots[i].used && g_slots[i].sc == sc) return &g_slots[i];
    }
    return nullptr;
}

/* Record the most recently submitted DIRECT queue for a given ID3D12Device. */
static void record_device_direct_queue(ID3D12Device* dev, ID3D12CommandQueue* q) {
    if (!dev || !q) return;
    AcquireSRWLockExclusive(&g_queue_lock);
    DevQueueEntry* freeEntry = nullptr;
    for (int i = 0; i < kMaxDevices; ++i) {
        if (g_devQueues[i].device == dev) {
            g_devQueues[i].lastDirectQueue = q;
            ReleaseSRWLockExclusive(&g_queue_lock);
            return;
        }
        if (!g_devQueues[i].device && !freeEntry) freeEntry = &g_devQueues[i];
    }
    if (freeEntry) {
        freeEntry->device = dev;
        freeEntry->lastDirectQueue = q;
    }
    ReleaseSRWLockExclusive(&g_queue_lock);
}

static ID3D12CommandQueue* lookup_device_direct_queue(ID3D12Device* dev) {
    ID3D12CommandQueue* found = nullptr;
    AcquireSRWLockShared(&g_queue_lock);
    for (int i = 0; i < kMaxDevices; ++i) {
        if (g_devQueues[i].device == dev) { found = g_devQueues[i].lastDirectQueue; break; }
    }
    ReleaseSRWLockShared(&g_queue_lock);
    return found;
}

static void STDMETHODCALLTYPE hk_execute_command_lists(
    ID3D12CommandQueue* queue, UINT numLists, ID3D12CommandList* const* lists) {
    /* Fast-path: zero locks and zero COM calls once all active swapchains have
     * bound their queue, so game worker threads never contend with Present. */
    if (InterlockedCompareExchange(&g_need_queue_capture, 0, 0) > 0 &&
        !t_in_overlay_exec && !InterlockedCompareExchange(&g_shutting_down, 0, 0) && queue) {
        D3D12_COMMAND_QUEUE_DESC desc = queue->GetDesc();
        if (desc.Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
            ID3D12Device* dev = nullptr;
            if (SUCCEEDED(queue->GetDevice(__uuidof(ID3D12Device), (void**)&dev)) && dev) {
                record_device_direct_queue(dev, queue);
                dev->Release();
            }
        }
    }
    if (g_orig_exec) g_orig_exec(queue, numLists, lists);
}

/* Arm ExecuteCommandLists vtable hook using the swapchain's own live ID3D12Device
 * so we always hook the game's Agility D3D12Core.dll runtime (never a mismatched
 * system d3d12.dll). */
static void ensure_exec_hook_on_device_locked(ID3D12Device* dev) {
    if (g_exec_hooked || !dev) return;
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* probe = nullptr;
    if (FAILED(dev->CreateCommandQueue(&qd, __uuidof(ID3D12CommandQueue), (void**)&probe)) || !probe)
        return;
    void** vt = *reinterpret_cast<void***>(probe);
    if (umf_hook_vtable(vt, 10, (void*)&hk_execute_command_lists,
                        (void**)&g_orig_exec, &g_loc_exec)) {
        g_exec_hooked = true;
        UMF_INFO("DX12 overlay: ExecuteCommandLists vtable slot 10 hooked on live device");
    } else {
        UMF_WARN("DX12 overlay: ExecuteCommandLists vtable hook refused (protected page)");
    }
    probe->Release();
}

static LRESULT CALLBACK hk_dx12_wndproc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WNDPROC orig = nullptr;
    bool blockInput = false;

    /* Never block the game's UI thread if Present is currently mid-frame:
     * TryEnterCriticalSection avoids cross-thread Present <-> WndProc deadlocks. */
    InitOnceExecuteOnce(&g_dx12_cs_once, init_dx12_cs_cb, nullptr, nullptr);
    if (TryEnterCriticalSection(&g_dx12_cs)) {
        Dx12Slot* hit = nullptr;
        for (int i = 0; i < kMaxSwapchains; ++i) {
            if (g_slots[i].used && g_slots[i].hwnd == hwnd && g_slots[i].origWndProc) {
                hit = &g_slots[i];
                orig = hit->origWndProc;
                break;
            }
        }
        if (hit && hit->imguiCtx && !InterlockedCompareExchange(&g_shutting_down, 0, 0)) {
            ImGuiContext* prev = ImGui::GetCurrentContext();
            ImGui::SetCurrentContext(hit->imguiCtx);
            ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp);
            ImGuiIO& io = ImGui::GetIO();
            const bool visible = !umf_overlay_is_hidden();
            const bool isMouse = (msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST) || msg == WM_SETCURSOR;
            const bool isKey   = (msg >= WM_KEYFIRST && msg <= WM_KEYLAST);
            if (visible && ((isMouse && io.WantCaptureMouse) || (isKey && io.WantCaptureKeyboard))) {
                blockInput = true;
            }
            ImGui::SetCurrentContext(prev);
        }
        LeaveCriticalSection(&g_dx12_cs);
    } else {
        /* Fallback read of origWndProc (immutable while hooked) so messages are never dropped. */
        for (int i = 0; i < kMaxSwapchains; ++i) {
            if (g_slots[i].used && g_slots[i].hwnd == hwnd && g_slots[i].origWndProc) {
                orig = g_slots[i].origWndProc;
                break;
            }
        }
    }

    if (blockInput) return 1;
    return orig ? CallWindowProcW(orig, hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
}

static const char* kDx12OverlayVS = R"(
cbuffer VertexBuf : register(b0) { float4x4 ProjectionMatrix; };
struct VS_IN  { float2 pos : POSITION; float2 uv : TEXCOORD0; float4 col : COLOR0; };
struct PS_IN  { float4 pos : SV_POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };
PS_IN main(VS_IN input) {
    PS_IN o;
    o.pos = mul(ProjectionMatrix, float4(input.pos.xy, 0.0f, 1.0f));
    o.col = input.col;
    o.uv  = input.uv;
    return o;
}
)";

static const char* kDx12OverlayPS = R"(
struct PS_IN { float4 pos : SV_POSITION; float4 col : COLOR0; float2 uv : TEXCOORD0; };
sampler sampler0 : register(s0);
Texture2D texture0 : register(t0);
float4 main(PS_IN input) : SV_Target {
    return input.col * texture0.Sample(sampler0, input.uv);
}
)";

static bool build_pso_for_format(Dx12Slot& s, DXGI_FORMAT fmt) {
    if (!resolve_dx12_procs() || !s.device) return false;
    if (s.pso && s.rtvFormat == fmt) return true;
    if (s.pso) { s.pso->Release(); s.pso = nullptr; }

    if (!s.rootSig) {
        D3D12_DESCRIPTOR_RANGE descRange{};
        descRange.RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        descRange.NumDescriptors = 1;
        descRange.BaseShaderRegister = 0;
        descRange.RegisterSpace = 0;
        descRange.OffsetInDescriptorsFromTableStart = 0;

        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.ShaderRegister = 0;
        params[0].Constants.RegisterSpace = 0;
        params[0].Constants.Num32BitValues = 16;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_VERTEX;

        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 1;
        params[1].DescriptorTable.pDescriptorRanges = &descRange;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_STATIC_SAMPLER_DESC sampler{};
        sampler.Filter = D3D12_FILTER_MIN_MAG_MIP_LINEAR;
        sampler.AddressU = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressV = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.AddressW = D3D12_TEXTURE_ADDRESS_MODE_CLAMP;
        sampler.ComparisonFunc = D3D12_COMPARISON_FUNC_ALWAYS;
        sampler.ShaderRegister = 0;
        sampler.RegisterSpace = 0;
        sampler.ShaderVisibility = D3D12_SHADER_VISIBILITY_PIXEL;

        D3D12_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.NumParameters = 2;
        rsDesc.pParameters = params;
        rsDesc.NumStaticSamplers = 1;
        rsDesc.pStaticSamplers = &sampler;
        rsDesc.Flags = D3D12_ROOT_SIGNATURE_FLAG_ALLOW_INPUT_ASSEMBLER_INPUT_LAYOUT |
                       D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
                       D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
                       D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS;

        ID3DBlob* blob = nullptr;
        ID3DBlob* errBlob = nullptr;
        HRESULT hr = g_pfnSerializeRootSig(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1, &blob, &errBlob);
        if (errBlob) errBlob->Release();
        if (FAILED(hr) || !blob) return false;
        hr = s.device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                           __uuidof(ID3D12RootSignature), (void**)&s.rootSig);
        blob->Release();
        if (FAILED(hr) || !s.rootSig) return false;
    }

    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;
    ID3DBlob* errBlob = nullptr;
    if (FAILED(g_pfnD3DCompile(kDx12OverlayVS, std::strlen(kDx12OverlayVS), nullptr, nullptr, nullptr,
                               "main", "vs_5_0", 0, 0, &vsBlob, &errBlob))) {
        if (errBlob) errBlob->Release();
        return false;
    }
    if (errBlob) { errBlob->Release(); errBlob = nullptr; }
    if (FAILED(g_pfnD3DCompile(kDx12OverlayPS, std::strlen(kDx12OverlayPS), nullptr, nullptr, nullptr,
                               "main", "ps_5_0", 0, 0, &psBlob, &errBlob))) {
        if (errBlob) errBlob->Release();
        vsBlob->Release();
        return false;
    }
    if (errBlob) errBlob->Release();

    D3D12_INPUT_ELEMENT_DESC layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,   0, (UINT)offsetof(ImDrawVert, pos), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,   0, (UINT)offsetof(ImDrawVert, uv),  D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
        { "COLOR",    0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, (UINT)offsetof(ImDrawVert, col), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 },
    };

    D3D12_GRAPHICS_PIPELINE_STATE_DESC psoDesc{};
    psoDesc.pRootSignature = s.rootSig;
    psoDesc.VS = { vsBlob->GetBufferPointer(), vsBlob->GetBufferSize() };
    psoDesc.PS = { psBlob->GetBufferPointer(), psBlob->GetBufferSize() };
    psoDesc.InputLayout = { layout, 3 };
    psoDesc.PrimitiveTopologyType = D3D12_PRIMITIVE_TOPOLOGY_TYPE_TRIANGLE;
    psoDesc.NumRenderTargets = 1;
    psoDesc.RTVFormats[0] = fmt;
    psoDesc.SampleDesc.Count = 1;
    psoDesc.SampleMask = UINT_MAX;
    psoDesc.RasterizerState.FillMode = D3D12_FILL_MODE_SOLID;
    psoDesc.RasterizerState.CullMode = D3D12_CULL_MODE_NONE;
    psoDesc.RasterizerState.DepthClipEnable = TRUE;
    psoDesc.BlendState.RenderTarget[0].BlendEnable = TRUE;
    psoDesc.BlendState.RenderTarget[0].SrcBlend = D3D12_BLEND_SRC_ALPHA;
    psoDesc.BlendState.RenderTarget[0].DestBlend = D3D12_BLEND_INV_SRC_ALPHA;
    psoDesc.BlendState.RenderTarget[0].BlendOp = D3D12_BLEND_OP_ADD;
    psoDesc.BlendState.RenderTarget[0].SrcBlendAlpha = D3D12_BLEND_ONE;
    psoDesc.BlendState.RenderTarget[0].DestBlendAlpha = D3D12_BLEND_INV_SRC_ALPHA;
    psoDesc.BlendState.RenderTarget[0].BlendOpAlpha = D3D12_BLEND_OP_ADD;
    psoDesc.BlendState.RenderTarget[0].RenderTargetWriteMask = D3D12_COLOR_WRITE_ENABLE_ALL;

    HRESULT hr = s.device->CreateGraphicsPipelineState(&psoDesc, __uuidof(ID3D12PipelineState), (void**)&s.pso);
    vsBlob->Release();
    psBlob->Release();
    if (FAILED(hr) || !s.pso) return false;
    s.rtvFormat = fmt;
    return true;
}

static bool upload_font_atlas(Dx12Slot& s) {
    if (s.fontTex) return true;
    unsigned char* pixels = nullptr;
    int width = 0, height = 0;
    ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
    if (!pixels || width <= 0 || height <= 0) return false;

    D3D12_HEAP_PROPERTIES defHeap{};
    defHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    D3D12_RESOURCE_DESC texDesc{};
    texDesc.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    texDesc.Width = (UINT64)width;
    texDesc.Height = (UINT)height;
    texDesc.DepthOrArraySize = 1;
    texDesc.MipLevels = 1;
    texDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    texDesc.SampleDesc.Count = 1;
    texDesc.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;
    if (FAILED(s.device->CreateCommittedResource(&defHeap, D3D12_HEAP_FLAG_NONE, &texDesc,
                                                 D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                                 __uuidof(ID3D12Resource), (void**)&s.fontTex)))
        return false;

    const UINT rowPitch = ((UINT)width * 4 + D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1) &
                          ~(D3D12_TEXTURE_DATA_PITCH_ALIGNMENT - 1);
    const UINT uploadSize = rowPitch * (UINT)height;

    D3D12_HEAP_PROPERTIES upHeap{};
    upHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC upDesc{};
    upDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    upDesc.Width = uploadSize;
    upDesc.Height = 1;
    upDesc.DepthOrArraySize = 1;
    upDesc.MipLevels = 1;
    upDesc.SampleDesc.Count = 1;
    upDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(s.device->CreateCommittedResource(&upHeap, D3D12_HEAP_FLAG_NONE, &upDesc,
                                                 D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                                 __uuidof(ID3D12Resource), (void**)&s.fontUpload)))
        return false;

    void* mapped = nullptr;
    D3D12_RANGE rr{0, 0};
    if (FAILED(s.fontUpload->Map(0, &rr, &mapped)) || !mapped) return false;
    for (int y = 0; y < height; ++y) {
        std::memcpy(static_cast<uint8_t*>(mapped) + (size_t)y * rowPitch,
                    pixels + (size_t)y * width * 4, (size_t)width * 4);
    }
    s.fontUpload->Unmap(0, nullptr);

    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource = s.fontUpload;
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    srcLoc.PlacedFootprint.Footprint.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srcLoc.PlacedFootprint.Footprint.Width = (UINT)width;
    srcLoc.PlacedFootprint.Footprint.Height = (UINT)height;
    srcLoc.PlacedFootprint.Footprint.Depth = 1;
    srcLoc.PlacedFootprint.Footprint.RowPitch = rowPitch;

    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource = s.fontTex;
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dstLoc.SubresourceIndex = 0;

    s.frames[0].alloc->Reset();
    s.cmdList->Reset(s.frames[0].alloc, nullptr);
    s.cmdList->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

    D3D12_RESOURCE_BARRIER bar{};
    bar.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bar.Transition.pResource = s.fontTex;
    bar.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    bar.Transition.StateBefore = D3D12_RESOURCE_STATE_COPY_DEST;
    bar.Transition.StateAfter = D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    s.cmdList->ResourceBarrier(1, &bar);
    s.cmdList->Close();

    ID3D12CommandList* cl = s.cmdList;
    t_in_overlay_exec = true;
    s.queue->ExecuteCommandLists(1, &cl);
    t_in_overlay_exec = false;
    flush_slot_queue(s);

    D3D12_SHADER_RESOURCE_VIEW_DESC srvDesc{};
    srvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    srvDesc.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
    srvDesc.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
    srvDesc.Texture2D.MipLevels = 1;
    s.device->CreateShaderResourceView(s.fontTex, &srvDesc, s.srvHeap->GetCPUDescriptorHandleForHeapStart());
    ImGui::GetIO().Fonts->SetTexID((ImTextureID)s.srvHeap->GetGPUDescriptorHandleForHeapStart().ptr);
    return true;
}

static bool rebuild_rtvs(Dx12Slot& s) {
    release_backbuffers(s);
    if (!s.sc || !s.device) return false;
    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(s.sc->GetDesc(&desc))) return false;
    UINT count = desc.BufferCount;
    if (count == 0 || count > kMaxBuffers) count = kMaxBuffers;
    s.bufferCount = count;

    if (!s.rtvHeap) {
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
        hd.NumDescriptors = kMaxBuffers;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE;
        if (FAILED(s.device->CreateDescriptorHeap(&hd, __uuidof(ID3D12DescriptorHeap), (void**)&s.rtvHeap)))
            return false;
        s.rtvDescSize = s.device->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_RTV);
    }

    D3D12_CPU_DESCRIPTOR_HANDLE h = s.rtvHeap->GetCPUDescriptorHandleForHeapStart();
    DXGI_FORMAT fmt = DXGI_FORMAT_R8G8B8A8_UNORM;
    for (UINT i = 0; i < count; ++i) {
        if (FAILED(s.sc->GetBuffer(i, __uuidof(ID3D12Resource), (void**)&s.backbuffers[i])) || !s.backbuffers[i]) {
            release_backbuffers(s);
            return false;
        }
        if (i == 0) fmt = s.backbuffers[i]->GetDesc().Format;
        s.device->CreateRenderTargetView(s.backbuffers[i], nullptr, h);
        s.rtvHandles[i] = h;
        h.ptr += s.rtvDescSize;
    }

    if (!build_pso_for_format(s, fmt)) {
        release_backbuffers(s);
        return false;
    }
    s.rtvsReady = true;
    return true;
}

static bool ensure_slot_initialized(Dx12Slot& s) {
    if (s.pipelineReady) return true;
    if (!s.sc || !s.device || !s.queue || !s.queueVerified) return false;
    if (!resolve_dx12_procs()) return false;

    DXGI_SWAP_CHAIN_DESC desc{};
    if (FAILED(s.sc->GetDesc(&desc))) return false;
    if (!s.hwnd) s.hwnd = desc.OutputWindow;

    if (!s.srvHeap) {
        D3D12_DESCRIPTOR_HEAP_DESC shd{};
        shd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        shd.NumDescriptors = 1;
        shd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        if (FAILED(s.device->CreateDescriptorHeap(&shd, __uuidof(ID3D12DescriptorHeap), (void**)&s.srvHeap)))
            return false;
    }
    if (!s.fence) {
        if (FAILED(s.device->CreateFence(0, D3D12_FENCE_FLAG_NONE, __uuidof(ID3D12Fence), (void**)&s.fence)))
            return false;
        s.fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!s.fenceEvent) return false;
    }
    for (int i = 0; i < kMaxBuffers; ++i) {
        if (!s.frames[i].alloc) {
            if (FAILED(s.device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                        __uuidof(ID3D12CommandAllocator),
                                                        (void**)&s.frames[i].alloc)))
                return false;
        }
    }
    if (!s.cmdList) {
        if (FAILED(s.device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                               s.frames[0].alloc, nullptr,
                                               __uuidof(ID3D12GraphicsCommandList),
                                               (void**)&s.cmdList)))
            return false;
        s.cmdList->Close();
    }

    if (!s.imguiCtx) {
        s.imguiCtx = ImGui::CreateContext();
        ImGuiContext* prev = ImGui::GetCurrentContext();
        ImGui::SetCurrentContext(s.imguiCtx);
        ImGui::GetIO().IniFilename = nullptr;
        ImGui::GetIO().LogFilename = nullptr;
        ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
        umf_overlay_apply_modern_theme();
        if (s.hwnd && IsWindow(s.hwnd)) {
            ImGui_ImplWin32_Init(s.hwnd);
            s.win32Init = true;
            s.origWndProc = (WNDPROC)SetWindowLongPtrW(s.hwnd, GWLP_WNDPROC, (LONG_PTR)hk_dx12_wndproc);
        }
        bool fontOk = upload_font_atlas(s);
        ImGui::SetCurrentContext(prev);
        if (!fontOk) return false;
    }

    if (!rebuild_rtvs(s)) return false;
    s.pipelineReady = true;
    UMF_INFO("DX12 overlay initialized on swapchain %p (buffers=%u, fmt=%d, exactQueue=%d)",
             (void*)s.sc, (unsigned)s.bufferCount, (int)s.rtvFormat, s.queueExact ? 1 : 0);
    return true;
}

static bool ensure_upload_buffer(ID3D12Device* dev, ID3D12Resource** buf, size_t* cap, size_t need) {
    if (*buf && *cap >= need) return true;
    if (*buf) { (*buf)->Release(); *buf = nullptr; *cap = 0; }
    size_t allocBytes = need < 65536 ? 65536 : (need + 65535) & ~(size_t)65535;
    D3D12_HEAP_PROPERTIES hp{};
    hp.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_RESOURCE_DESC rd{};
    rd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    rd.Width = allocBytes;
    rd.Height = 1;
    rd.DepthOrArraySize = 1;
    rd.MipLevels = 1;
    rd.SampleDesc.Count = 1;
    rd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
    if (FAILED(dev->CreateCommittedResource(&hp, D3D12_HEAP_FLAG_NONE, &rd,
                                            D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                            __uuidof(ID3D12Resource), (void**)buf)))
        return false;
    *cap = allocBytes;
    return true;
}

static void draw_shared_overlay_ui() {
    static bool prevInsertDown = false;
    const bool insertDown = (GetAsyncKeyState(VK_INSERT) & 0x8000) != 0;
    const bool modDown = ((GetAsyncKeyState(VK_CONTROL) | GetAsyncKeyState(VK_MENU) |
                           GetAsyncKeyState(VK_SHIFT)) & 0x8000) != 0;
    if (insertDown && !prevInsertDown && !modDown) {
        umf_overlay_set_hidden(!umf_overlay_is_hidden());
    }
    prevInsertDown = insertDown;

    /* Transient non-interactive HUD toasts (always visible even when Insert hides main panel). */
    UmfOverlayToast toasts[UMF_OVERLAY_MAX_TOASTS];
    int nToasts = umf_overlay_toast_snapshot(toasts, UMF_OVERLAY_MAX_TOASTS, GetTickCount64());
    if (nToasts > 0) {
        ImGuiIO& io = ImGui::GetIO();
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 16.0f, 16.0f), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
        ImGui::SetNextWindowBgAlpha(0.86f);
        ImGuiWindowFlags tflags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                  ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                  ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
        if (ImGui::Begin("##HexForgeHudToastsDX12", nullptr, tflags)) {
            for (int ti = 0; ti < nToasts; ++ti) {
                ImVec4 col = toasts[ti].kind == 1 ? ImVec4(0.24f, 0.90f, 0.54f, 1.0f)
                           : toasts[ti].kind == 2 ? ImVec4(0.95f, 0.65f, 0.25f, 1.0f)
                                                  : ImVec4(0.76f, 0.80f, 0.96f, 1.0f);
                ImGui::TextColored(col, "%s", toasts[ti].text);
            }
        }
        ImGui::End();
    }

    if (umf_overlay_is_hidden()) return;

    ImGui::SetNextWindowPos(ImVec2(24, 24), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowBgAlpha(0.85f);
    ImGui::Begin("HexForge", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
    int count = umf_overlay_model_count();
    if (count <= 0) {
        ImGui::TextDisabled("No cheats yet - add them in the Trainer tab.");
    } else {
        for (int i = 0; i < count; ++i) {
            UmfOverlayRow row{};
            if (!umf_overlay_model_get(i, &row)) continue;
            bool on = row.on != 0;
            ImGui::PushID(i);
            if (ImGui::Checkbox(row.label, &on)) {
                int st = umf_overlay_model_toggle(i);
                char msg[96];
                std::snprintf(msg, sizeof(msg), "%s: %s", row.label, st ? "ON" : "OFF");
                umf_overlay_toast_push(msg, st ? 1 : 2, 1800, GetTickCount64());
            }
            if (row.hasStepper && row.paramName[0]) {
                double cur = umf_param_get(row.paramName, row.paramMin, nullptr);
                ImGui::SameLine(0, 8);
                if (ImGui::SmallButton("<")) {
                    cur -= row.paramStep;
                    if (cur < row.paramMin) cur = row.paramMin;
                    umf_param_set(row.paramName, cur);
                    char msg[96];
                    std::snprintf(msg, sizeof(msg), "%s: %.3g", row.label, cur);
                    umf_overlay_toast_push(msg, 0, 1500, GetTickCount64());
                }
                ImGui::SameLine(0, 4);
                ImGui::Text("%.3g", cur);
                ImGui::SameLine(0, 4);
                if (ImGui::SmallButton(">")) {
                    cur += row.paramStep;
                    if (cur > row.paramMax) cur = row.paramMax;
                    umf_param_set(row.paramName, cur);
                    char msg[96];
                    std::snprintf(msg, sizeof(msg), "%s: %.3g", row.label, cur);
                    umf_overlay_toast_push(msg, 0, 1500, GetTickCount64());
                }
            }
            ImGui::PopID();
        }
    }
    ImGui::End();
}

static void render_draw_data(Dx12Slot& s, ImDrawData* dd, UINT bbIdx) {
    if (!dd || dd->DisplaySize.x <= 0.0f || dd->DisplaySize.y <= 0.0f) return;
    if (bbIdx >= s.bufferCount || !s.backbuffers[bbIdx]) return;
    FrameCtx& f = s.frames[bbIdx];

    /* Wait for this frame context's previous GPU work BEFORE resetting its
     * allocator or growing its VB/IB (prevents OBJECT_DELETED_WHILE_STILL_IN_USE). */
    if (f.fenceValue != 0 && !wait_fence_bounded(s, f.fenceValue)) return;

    const size_t vbBytes = (size_t)dd->TotalVtxCount * sizeof(ImDrawVert);
    const size_t ibBytes = (size_t)dd->TotalIdxCount * sizeof(ImDrawIdx);
    if (vbBytes == 0 || ibBytes == 0) return;
    if (!ensure_upload_buffer(s.device, &f.vb, &f.vbCap, vbBytes)) return;
    if (!ensure_upload_buffer(s.device, &f.ib, &f.ibCap, ibBytes)) return;

    void* vtxDst = nullptr;
    void* idxDst = nullptr;
    D3D12_RANGE rr{0, 0};
    if (FAILED(f.vb->Map(0, &rr, &vtxDst)) || !vtxDst) return;
    if (FAILED(f.ib->Map(0, &rr, &idxDst)) || !idxDst) { f.vb->Unmap(0, nullptr); return; }
    ImDrawVert* vOut = static_cast<ImDrawVert*>(vtxDst);
    ImDrawIdx*  iOut = static_cast<ImDrawIdx*>(idxDst);
    for (int n = 0; n < dd->CmdListsCount; ++n) {
        const ImDrawList* cl = dd->CmdLists[n];
        std::memcpy(vOut, cl->VtxBuffer.Data, (size_t)cl->VtxBuffer.Size * sizeof(ImDrawVert));
        std::memcpy(iOut, cl->IdxBuffer.Data, (size_t)cl->IdxBuffer.Size * sizeof(ImDrawIdx));
        vOut += cl->VtxBuffer.Size;
        iOut += cl->IdxBuffer.Size;
    }
    f.vb->Unmap(0, nullptr);
    f.ib->Unmap(0, nullptr);

    if (FAILED(f.alloc->Reset())) return;
    if (FAILED(s.cmdList->Reset(f.alloc, s.pso))) return;

    /* Explicit barrier: PRESENT -> RENDER_TARGET */
    D3D12_RESOURCE_BARRIER bar{};
    bar.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    bar.Transition.pResource = s.backbuffers[bbIdx];
    bar.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    bar.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    bar.Transition.StateAfter  = D3D12_RESOURCE_STATE_RENDER_TARGET;
    s.cmdList->ResourceBarrier(1, &bar);

    D3D12_VIEWPORT vp{};
    vp.Width = dd->DisplaySize.x;
    vp.Height = dd->DisplaySize.y;
    vp.MinDepth = 0.0f;
    vp.MaxDepth = 1.0f;
    s.cmdList->RSSetViewports(1, &vp);
    s.cmdList->OMSetRenderTargets(1, &s.rtvHandles[bbIdx], FALSE, nullptr);

    ID3D12DescriptorHeap* heaps[] = { s.srvHeap };
    s.cmdList->SetDescriptorHeaps(1, heaps);
    s.cmdList->SetGraphicsRootSignature(s.rootSig);

    const float L = dd->DisplayPos.x;
    const float R = dd->DisplayPos.x + dd->DisplaySize.x;
    const float T = dd->DisplayPos.y;
    const float B = dd->DisplayPos.y + dd->DisplaySize.y;
    const float mvp[4][4] = {
        { 2.0f / (R - L),    0.0f,              0.0f, 0.0f },
        { 0.0f,              2.0f / (T - B),    0.0f, 0.0f },
        { 0.0f,              0.0f,              0.5f, 0.0f },
        { (R + L) / (L - R), (T + B) / (B - T), 0.5f, 1.0f },
    };
    s.cmdList->SetGraphicsRoot32BitConstants(0, 16, mvp, 0);
    s.cmdList->SetGraphicsRootDescriptorTable(1, s.srvHeap->GetGPUDescriptorHandleForHeapStart());

    D3D12_VERTEX_BUFFER_VIEW vbv{};
    vbv.BufferLocation = f.vb->GetGPUVirtualAddress();
    vbv.SizeInBytes = (UINT)vbBytes;
    vbv.StrideInBytes = sizeof(ImDrawVert);
    s.cmdList->IASetVertexBuffers(0, 1, &vbv);

    D3D12_INDEX_BUFFER_VIEW ibv{};
    ibv.BufferLocation = f.ib->GetGPUVirtualAddress();
    ibv.SizeInBytes = (UINT)ibBytes;
    ibv.Format = sizeof(ImDrawIdx) == 2 ? DXGI_FORMAT_R16_UINT : DXGI_FORMAT_R32_UINT;
    s.cmdList->IASetIndexBuffer(&ibv);
    s.cmdList->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

    int globalVtxOffset = 0;
    int globalIdxOffset = 0;
    for (int n = 0; n < dd->CmdListsCount; ++n) {
        const ImDrawList* cl = dd->CmdLists[n];
        for (int ci = 0; ci < cl->CmdBuffer.Size; ++ci) {
            const ImDrawCmd& pcmd = cl->CmdBuffer[ci];
            if (pcmd.UserCallback) continue;
            D3D12_RECT r{
                (LONG)(pcmd.ClipRect.x - dd->DisplayPos.x),
                (LONG)(pcmd.ClipRect.y - dd->DisplayPos.y),
                (LONG)(pcmd.ClipRect.z - dd->DisplayPos.x),
                (LONG)(pcmd.ClipRect.w - dd->DisplayPos.y)
            };
            if (r.right <= r.left || r.bottom <= r.top) continue;
            s.cmdList->RSSetScissorRects(1, &r);
            s.cmdList->DrawIndexedInstanced(pcmd.ElemCount, 1,
                                            pcmd.IdxOffset + (UINT)globalIdxOffset,
                                            (INT)pcmd.VtxOffset + globalVtxOffset, 0);
        }
        globalIdxOffset += cl->IdxBuffer.Size;
        globalVtxOffset += cl->VtxBuffer.Size;
    }

    /* Explicit barrier: RENDER_TARGET -> PRESENT */
    bar.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    bar.Transition.StateAfter  = D3D12_RESOURCE_STATE_PRESENT;
    s.cmdList->ResourceBarrier(1, &bar);

    if (FAILED(s.cmdList->Close())) return;

    ID3D12CommandList* execList = s.cmdList;
    t_in_overlay_exec = true;
    s.queue->ExecuteCommandLists(1, &execList);
    t_in_overlay_exec = false;

    const uint64_t fv = s.nextFence++;
    if (SUCCEEDED(s.queue->Signal(s.fence, fv))) {
        f.fenceValue = fv;
    }
    ++s.renderedFrames;
}

} // namespace

bool umf_overlay_dx12_is_dx12_swapchain(void* swapchain) {
    if (!swapchain || !GetModuleHandleW(L"d3d12.dll")) return false;
    IDXGISwapChain* sc = static_cast<IDXGISwapChain*>(swapchain);
    ID3D12Device* dev = nullptr;
    HRESULT hr = sc->GetDevice(__uuidof(ID3D12Device), (void**)&dev);
    if (SUCCEEDED(hr) && dev) {
        dev->Release();
        return true;
    }
    return false;
}

bool umf_overlay_dx12_register_queue(void* swapchain, void* command_queue) {
    if (!swapchain || !command_queue) return false;
    IDXGISwapChain* baseSc = static_cast<IDXGISwapChain*>(swapchain);
    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(baseSc->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3)) || !sc3)
        return false;
    ID3D12Device* scDev = nullptr;
    if (FAILED(sc3->GetDevice(__uuidof(ID3D12Device), (void**)&scDev)) || !scDev) {
        sc3->Release();
        return false;
    }
    ID3D12CommandQueue* q = static_cast<ID3D12CommandQueue*>(command_queue);
    D3D12_COMMAND_QUEUE_DESC qd = q->GetDesc();
    ID3D12Device* qDev = nullptr;
    bool devMatch = (qd.Type == D3D12_COMMAND_LIST_TYPE_DIRECT) &&
                    SUCCEEDED(q->GetDevice(__uuidof(ID3D12Device), (void**)&qDev)) &&
                    (qDev == scDev);
    if (qDev) qDev->Release();
    if (!devMatch) {
        scDev->Release();
        sc3->Release();
        return false;
    }

    lock_dx12();
    Dx12Slot* slot = find_or_alloc_slot_locked(sc3);
    if (slot) {
        if (slot->device != scDev) {
            if (slot->device) slot->device->Release();
            slot->device = scDev;
            slot->device->AddRef();
        }
        if (slot->queue != q) {
            if (slot->queue) slot->queue->Release();
            slot->queue = q;
            slot->queue->AddRef();
        }
        slot->queueExact = true;
        slot->queueVerified = true;
    }
    unlock_dx12();

    scDev->Release();
    sc3->Release();
    return slot != nullptr;
}

bool umf_overlay_dx12_init(void* swapchain, void* command_queue, void* hwnd) {
    if (!swapchain || !command_queue) return false;
    InterlockedExchange(&g_shutting_down, 0);
    if (!umf_overlay_dx12_register_queue(swapchain, command_queue)) return false;

    IDXGISwapChain* baseSc = static_cast<IDXGISwapChain*>(swapchain);
    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(baseSc->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3)) || !sc3)
        return false;

    lock_dx12();
    Dx12Slot* slot = find_slot_locked(sc3);
    bool ok = false;
    if (slot) {
        if (hwnd) slot->hwnd = static_cast<HWND>(hwnd);
        ok = ensure_slot_initialized(*slot);
    }
    unlock_dx12();
    sc3->Release();
    return ok;
}

void umf_overlay_dx12_on_present(void* swapchain) {
    if (!swapchain || InterlockedCompareExchange(&g_shutting_down, 0, 0)) return;
    if (!GetModuleHandleW(L"d3d12.dll")) return;

    InterlockedIncrement(&g_inflight);
    IDXGISwapChain* baseSc = static_cast<IDXGISwapChain*>(swapchain);
    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(baseSc->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3)) || !sc3) {
        InterlockedDecrement(&g_inflight);
        return;
    }

    lock_dx12();
    Dx12Slot* slot = find_or_alloc_slot_locked(sc3);
    if (slot && !slot->deviceLost) {
        if (!slot->device) {
            ID3D12Device* dev = nullptr;
            if (SUCCEEDED(sc3->GetDevice(__uuidof(ID3D12Device), (void**)&dev)) && dev) {
                slot->device = dev;
            }
        }
        if (slot->device && !slot->queueVerified) {
            InterlockedExchange(&g_need_queue_capture, 1);
            ensure_exec_hook_on_device_locked(slot->device);
            ID3D12CommandQueue* obs = lookup_device_direct_queue(slot->device);
            if (obs) {
                slot->queue = obs;
                slot->queue->AddRef();
                slot->queueVerified = true;
                /* Check if any other slot still needs queue capture. */
                bool anyNeed = false;
                for (int k = 0; k < kMaxSwapchains; ++k)
                    if (g_slots[k].used && !g_slots[k].queueVerified) anyNeed = true;
                if (!anyNeed) InterlockedExchange(&g_need_queue_capture, 0);
            } else {
                /* Expected on first 1-2 frames of late inject; skip silently. */
                ++slot->waitFrames;
            }
        }
        if (slot->queueVerified && !slot->pipelineReady) {
            ensure_slot_initialized(*slot);
        }
        if (slot->pipelineReady && !slot->rtvsReady) {
            rebuild_rtvs(*slot);
        }
        if (slot->pipelineReady && slot->rtvsReady && slot->imguiCtx) {
            const UINT bbIdx = sc3->GetCurrentBackBufferIndex();
            ImGuiContext* prev = ImGui::GetCurrentContext();
            ImGui::SetCurrentContext(slot->imguiCtx);
            if (slot->win32Init) {
                ImGui_ImplWin32_NewFrame();
            } else {
                ImGui::GetIO().DeltaTime = 1.0f / 60.0f;
            }
            if (ImGui::GetIO().DisplaySize.x <= 0.0f || ImGui::GetIO().DisplaySize.y <= 0.0f) {
                DXGI_SWAP_CHAIN_DESC sd{};
                if (SUCCEEDED(sc3->GetDesc(&sd))) {
                    ImGui::GetIO().DisplaySize = ImVec2(
                        (float)(sd.BufferDesc.Width ? sd.BufferDesc.Width : 1920),
                        (float)(sd.BufferDesc.Height ? sd.BufferDesc.Height : 1080));
                }
            }
            ImGui::NewFrame();
            draw_shared_overlay_ui();
            ImGui::Render();
            render_draw_data(*slot, ImGui::GetDrawData(), bbIdx);
            ImGui::SetCurrentContext(prev);
        }
    }
    unlock_dx12();

    sc3->Release();
    InterlockedDecrement(&g_inflight);
}

void umf_overlay_dx12_on_resize_pre(void* swapchain) {
    if (!swapchain) return;
    IDXGISwapChain* baseSc = static_cast<IDXGISwapChain*>(swapchain);
    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(baseSc->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3)) || !sc3)
        return;

    lock_dx12();
    Dx12Slot* slot = find_slot_locked(sc3);
    if (slot) {
        flush_slot_queue(*slot);
        release_backbuffers(*slot);
    }
    unlock_dx12();
    sc3->Release();
}

void umf_overlay_dx12_on_resize_post(void* swapchain) {
    /* RTVs rebuild lazily on the next Present once DXGI settles. */
    (void)swapchain;
}

int umf_overlay_dx12_inflight_count(void) {
    return (int)InterlockedCompareExchange(&g_inflight, 0, 0);
}

bool umf_overlay_dx12_quiesce(uint32_t timeout_ms) {
    InterlockedExchange(&g_shutting_down, 1);
    if (g_exec_hooked) {
        umf_unhook_vtable(&g_loc_exec);
        g_exec_hooked = false;
        g_orig_exec = nullptr;
    }
    const ULONGLONG deadline = GetTickCount64() + timeout_ms;
    while (umf_overlay_dx12_inflight_count() > 0) {
        if (GetTickCount64() >= deadline) return false;
        Sleep(5);
    }
    umf_overlay_dx12_shutdown();
    return umf_overlay_dx12_inflight_count() == 0;
}

void umf_overlay_dx12_shutdown(void) {
    InterlockedExchange(&g_shutting_down, 1);
    InterlockedExchange(&g_need_queue_capture, 0);
    if (g_exec_hooked) {
        umf_unhook_vtable(&g_loc_exec);
        g_exec_hooked = false;
        g_orig_exec = nullptr;
    }
    lock_dx12();
    for (int i = 0; i < kMaxSwapchains; ++i) {
        if (g_slots[i].used) release_slot_resources(g_slots[i]);
    }
    unlock_dx12();
    AcquireSRWLockExclusive(&g_queue_lock);
    for (int i = 0; i < kMaxDevices; ++i) {
        g_devQueues[i] = {};
    }
    ReleaseSRWLockExclusive(&g_queue_lock);
}

int umf_overlay_dx12_rendered_frames(void* swapchain) {
    if (!swapchain) return 0;
    IDXGISwapChain* baseSc = static_cast<IDXGISwapChain*>(swapchain);
    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(baseSc->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3)) || !sc3)
        return 0;
    int n = 0;
    lock_dx12();
    Dx12Slot* slot = find_slot_locked(sc3);
    if (slot) n = slot->renderedFrames;
    unlock_dx12();
    sc3->Release();
    return n;
}

bool umf_overlay_dx12_is_queue_verified(void* swapchain) {
    if (!swapchain) return false;
    IDXGISwapChain* baseSc = static_cast<IDXGISwapChain*>(swapchain);
    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(baseSc->QueryInterface(__uuidof(IDXGISwapChain3), (void**)&sc3)) || !sc3)
        return false;
    bool v = false;
    lock_dx12();
    Dx12Slot* slot = find_slot_locked(sc3);
    if (slot) v = slot->queueVerified;
    unlock_dx12();
    sc3->Release();
    return v;
}
