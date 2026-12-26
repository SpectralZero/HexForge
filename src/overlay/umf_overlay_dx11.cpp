/*
 * umf_overlay_dx11.cpp — §OVERLAY: in-target Dear ImGui Direct3D 11 overlay
 *
 * Draws a transparent ImGui UI over any D3D11 application by hooking the
 * swapchain's Present (and ResizeBuffers) through the vtable strategy, and
 * routing input by subclassing the window procedure. This is the in-target
 * UI surface mods draw onto; it is deliberately minimal (no chrome, no
 * window manager) because it lives inside the host process.
 *
 * The vtable-hook strategy is used because it reuses the engine's existing,
 * tested hook path; if the DXGI vtable page cannot be written (e.g. HVCI),
 * init fails cleanly.
 */

#include "umf/umf.h"

#include <d3d11.h>
#include <dxgi.h>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"
#include "umf_overlay_model.h"
#include "umf_overlay_dx12.hpp"
#include <cstdio>
/* Declared (not included) to avoid pulling the dxgi1_*.h chain. */
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(
    HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

typedef HRESULT (STDMETHODCALLTYPE *PresentFn)(IDXGISwapChain*, UINT, UINT);
typedef HRESULT (STDMETHODCALLTYPE *ResizeBuffersFn)(
    IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

static IDXGISwapChain*        g_swapchain  = nullptr;
static ID3D11Device*          g_device     = nullptr;
static ID3D11DeviceContext*   g_context    = nullptr;
static ID3D11RenderTargetView* g_rtv       = nullptr;
static HWND                   g_hwnd       = nullptr;
static WNDPROC                g_orig_wndproc = nullptr;

static UmfVtableLocation g_loc_present;
static UmfVtableLocation g_loc_resize;
static PresentFn         g_orig_present  = nullptr;
static ResizeBuffersFn   g_orig_resize   = nullptr;

static bool            g_ready       = false;
static bool            g_active      = false;
static bool            g_in_frame    = false;
static bool            g_block_input = true;  /* consume clicks over the overlay window so game buttons behind it don't trigger */
static UmfOverlayFrameFn g_frame_cb = nullptr;

/* Create the RTV from the swapchain's buffer 0. Returns false (and logs the exact
 * reason) if the backbuffer cannot be wrapped — the classic silent-invisible case
 * is an HDR/10-bit backbuffer whose format the caller assumed was RGBA8, where
 * CreateRenderTargetView fails and every later draw targets nothing. */
static bool create_rtv() {
    if (!g_swapchain || !g_device) return false;
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
    ID3D11Texture2D* back = nullptr;
    HRESULT hr = g_swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
    if (FAILED(hr) || !back) {
        UMF_ERROR("Overlay: GetBuffer(0) failed (hr=0x%08lX)", (unsigned long)hr);
        return false;
    }
    D3D11_TEXTURE2D_DESC desc{};
    back->GetDesc(&desc);
    hr = g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
    if (FAILED(hr) || !g_rtv) {
        UMF_ERROR("Overlay: CreateRenderTargetView failed on format %d (hr=0x%08lX); "
                  "overlay cannot draw over this backbuffer",
                  (int)desc.Format, (unsigned long)hr);
        return false;
    }
    UMF_INFO("Overlay: RTV ready (%ux%u, format %d)", desc.Width, desc.Height, (int)desc.Format);
    return true;
}

/* ── Atomic in-flight drain gate for safe teardown (ADR-052) ── */
static volatile LONG g_overlay_inflight    = 0;
static volatile LONG g_overlay_quiescing   = 0;
static volatile LONG g_overlay_user_hidden = 0; /* Insert key hides overlay completely */
static HWND          g_probe_hwnd          = nullptr;

extern "C" void umf_overlay_set_hidden(bool hidden) {
    InterlockedExchange(&g_overlay_user_hidden, hidden ? 1L : 0L);
}
extern "C" bool umf_overlay_is_hidden(void) {
    return InterlockedCompareExchange(&g_overlay_user_hidden, 0, 0) != 0;
}

/* ── WndProc subclass ── */
static LRESULT CALLBACK hk_wndproc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    InterlockedIncrement(&g_overlay_inflight);
    WNDPROC orig = g_orig_wndproc;
    if (InterlockedCompareExchange(&g_overlay_quiescing, 0, 0) != 0) {
        InterlockedDecrement(&g_overlay_inflight);
        return orig ? CallWindowProcW(orig, h, msg, wp, lp) : DefWindowProcW(h, msg, wp, lp);
    }
    const bool userHidden = InterlockedCompareExchange(&g_overlay_user_hidden, 0, 0) != 0;
    if (g_active && g_ready && !userHidden)
        ImGui_ImplWin32_WndProcHandler(h, msg, wp, lp);

    if (g_active && g_block_input && g_ready && !userHidden) {
        ImGuiIO& io = ImGui::GetIO();
        switch (msg) {
            case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_RBUTTONDOWN:
            case WM_RBUTTONUP:   case WM_MBUTTONDOWN: case WM_MBUTTONUP:
            case WM_MOUSEWHEEL:  case WM_MOUSEMOVE:
                if (io.WantCaptureMouse) {
                    InterlockedDecrement(&g_overlay_inflight);
                    return 1;
                }
                break;
            case WM_KEYDOWN: case WM_KEYUP: case WM_CHAR:
            case WM_SYSKEYDOWN: case WM_SYSKEYUP:
                if (io.WantCaptureKeyboard) {
                    InterlockedDecrement(&g_overlay_inflight);
                    return 1;
                }
                break;
            default: break;
        }
    }
    LRESULT res = orig ? CallWindowProcW(orig, h, msg, wp, lp) : DefWindowProcW(h, msg, wp, lp);
    InterlockedDecrement(&g_overlay_inflight);
    return res;
}

/* ── Present hook ── */
static HRESULT STDMETHODCALLTYPE hk_present(IDXGISwapChain* sc, UINT sync,
                                            UINT flags) {
    InterlockedIncrement(&g_overlay_inflight);
    if (InterlockedCompareExchange(&g_overlay_quiescing, 0, 0) != 0) {
        HRESULT hr = g_orig_present(sc, sync, flags);
        InterlockedDecrement(&g_overlay_inflight);
        return hr;
    }
    static LONG presentCount = 0;
    if (InterlockedIncrement(&presentCount) == 1)
        UMF_INFO("Overlay: first Present reached the hook");
    if (umf_overlay_dx12_is_dx12_swapchain(sc)) {
        umf_lua_frame_tick();
        umf_overlay_dx12_on_present(sc);
        HRESULT hr = g_orig_present(sc, sync, flags);
        InterlockedDecrement(&g_overlay_inflight);
        return hr;
    }
    if (!g_ready && !g_in_frame) {
        g_in_frame = true;   /* guard against re-entrancy during init */
        g_swapchain = sc;

        /* Capture the real swapchain's device. If this fails the swapchain is not
         * D3D11 (e.g. a D3D12 game); the hook stays armed so a D3D11 swapchain in
         * the same process could still be caught, but nothing draws here. */
        if (SUCCEEDED(sc->GetDevice(__uuidof(ID3D11Device), (void**)&g_device))
            && g_device) {
            g_device->GetImmediateContext(&g_context);
            const bool rtvOk = create_rtv();

            ImGui::CreateContext();
            ImGuiIO& io = ImGui::GetIO();
            io.ConfigWindowsMoveFromTitleBarOnly = true;
            /* Never write imgui.ini/imgui.log into the game's directory. */
            io.IniFilename = nullptr;
            io.LogFilename = nullptr;
            umf_overlay_apply_modern_theme();

            HWND hwnd = g_hwnd;
            DXGI_SWAP_CHAIN_DESC d{};
            if (SUCCEEDED(sc->GetDesc(&d))) {
                if (!hwnd) hwnd = d.OutputWindow;
            }
            if (hwnd) {
                g_hwnd = hwnd;
                ImGui_ImplWin32_Init(hwnd);
                g_orig_wndproc = (WNDPROC)SetWindowLongPtrW(
                    hwnd, GWLP_WNDPROC, (LONG_PTR)hk_wndproc);
            }
            ImGui_ImplDX11_Init(g_device, g_context);
            /* ImGui_ImplWin32_NewFrame sizes the frame from the window client
             * rect; if the window rect is unavailable (some borderless/exclusive
             * setups) fall back to the swapchain's buffer size so ImGui does not
             * lay the UI out against a zero-sized viewport and skip drawing. */
            if (io.DisplaySize.x <= 0 || io.DisplaySize.y <= 0) {
                io.DisplaySize = ImVec2((float)(d.BufferDesc.Width ? d.BufferDesc.Width : 1920),
                                        (float)(d.BufferDesc.Height ? d.BufferDesc.Height : 1080));
            }
            g_ready = true;
            UMF_INFO("Overlay: D3D11 swapchain captured; drawing enabled (rtv %s)",
                     rtvOk ? "ok" : "NULL - will not draw");
        } else {
            UMF_WARN("Overlay: Present hook fired but the swapchain is not D3D11 "
                     "(likely a DirectX 12 target); overlay cannot draw here");
        }
        g_in_frame = false;
    }

    /* Per-frame Lua callbacks run even while the visual overlay is disabled, so
     * a script's tick does not depend on the overlay toggle. */
    umf_lua_frame_tick();

    /* Rising-edge Insert poll inside Present: works even in Raw Input / DirectInput
     * games (e.g. RE Engine) that bypass WM_KEYDOWN in WndProc. Only fires when
     * the game window is foreground and no Ctrl/Shift/Alt modifier is held. */
    {
        static bool prevInsDown = false;
        const bool fgOk = (!g_hwnd || GetForegroundWindow() == g_hwnd);
        const bool insDown = fgOk &&
            ((GetAsyncKeyState(VK_INSERT)  & 0x8000) != 0) &&
            ((GetAsyncKeyState(VK_CONTROL) & 0x8000) == 0) &&
            ((GetAsyncKeyState(VK_SHIFT)   & 0x8000) == 0) &&
            ((GetAsyncKeyState(VK_MENU)    & 0x8000) == 0);
        if (insDown && !prevInsDown) {
            LONG prev = InterlockedCompareExchange(&g_overlay_user_hidden, 0, 0);
            LONG next = prev ? 0L : 1L;
            InterlockedExchange(&g_overlay_user_hidden, next);
            UMF_INFO("Overlay: %s via Insert key (Present poll)", next ? "hidden" : "visible");
        }
        prevInsDown = insDown;
    }

    const bool panelHidden = InterlockedCompareExchange(&g_overlay_user_hidden, 0, 0) != 0;
    UmfOverlayToast hudToasts[UMF_OVERLAY_MAX_TOASTS];
    const int hudToastCount = umf_overlay_toast_snapshot(hudToasts, UMF_OVERLAY_MAX_TOASTS, GetTickCount64());

    /* Render when the main panel is visible OR when transient HUD toasts are active
     * (toasts are strictly non-interactive so Insert-hidden mode stays zero-interference). */
    if (g_active && g_ready && g_context && (!panelHidden || hudToastCount > 0)) {
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        if (!panelHidden && g_frame_cb) g_frame_cb();
        if (hudToastCount > 0) {
            const ImGuiIO& io = ImGui::GetIO();
            ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 24.0f, 24.0f), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
            ImGui::SetNextWindowBgAlpha(0.84f);
            ImGui::Begin("##hf_hud_toasts", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                         ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav |
                         ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
            for (int ti = 0; ti < hudToastCount; ++ti) {
                ImVec4 col = hudToasts[ti].kind == 1 ? ImVec4(0.24f, 0.88f, 0.54f, 1.0f)
                           : hudToasts[ti].kind == 2 ? ImVec4(1.0f, 0.72f, 0.32f, 1.0f)
                                                     : ImVec4(0.75f, 0.72f, 1.0f, 1.0f);
                ImGui::TextColored(col, "%s", hudToasts[ti].text);
            }
            ImGui::End();
        }
        ImGui::Render();
        ImDrawData* draw = ImGui::GetDrawData();
        /* Diagnose the invisible-overlay case: log, once, whether a frame with
         * vertices was actually produced and the size it was laid out against. */
        static LONG loggedFrames = 0;
        if (InterlockedIncrement(&loggedFrames) == 1) {
            const ImGuiIO& io = ImGui::GetIO();
            UMF_INFO("Overlay: first draw frame: display %.0fx%.0f, vertices %d, rtv %s, cb %s",
                     io.DisplaySize.x, io.DisplaySize.y,
                     draw ? draw->TotalVtxCount : -1, g_rtv ? "ok" : "NULL",
                     g_frame_cb ? "set" : "NULL");
        }
        if (g_rtv && draw && draw->TotalVtxCount > 0) {
            g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
            ImGui_ImplDX11_RenderDrawData(draw);
        }
    }

    HRESULT hr = g_orig_present(sc, sync, flags);
    InterlockedDecrement(&g_overlay_inflight);
    return hr;
}

/* ── ResizeBuffers hook ── */
static HRESULT STDMETHODCALLTYPE hk_resize(IDXGISwapChain* sc, UINT count,
                                           UINT w, UINT h, DXGI_FORMAT fmt,
                                           UINT flags) {
    InterlockedIncrement(&g_overlay_inflight);
    if (InterlockedCompareExchange(&g_overlay_quiescing, 0, 0) != 0) {
        HRESULT hr = g_orig_resize(sc, count, w, h, fmt, flags);
        InterlockedDecrement(&g_overlay_inflight);
        return hr;
    }
    if (umf_overlay_dx12_is_dx12_swapchain(sc)) {
        umf_overlay_dx12_on_resize_pre(sc);
        HRESULT hr = g_orig_resize(sc, count, w, h, fmt, flags);
        umf_overlay_dx12_on_resize_post(sc);
        InterlockedDecrement(&g_overlay_inflight);
        return hr;
    }
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
    HRESULT hr = g_orig_resize(sc, count, w, h, fmt, flags);
    if (g_ready) {
        create_rtv();
        if (w && h) ImGui::GetIO().DisplaySize = ImVec2((float)w, (float)h);
    }
    InterlockedDecrement(&g_overlay_inflight);
    return hr;
}

/* ════════════════════════════════════════════════════════════════
 * Public API
 * ════════════════════════════════════════════════════════════════ */

bool umf_overlay_dx11_init(void* swapchain, void* hwnd) {
    if (g_active) return true;
    if (!swapchain) return false;

    g_swapchain = (IDXGISwapChain*)swapchain;
    g_hwnd      = (HWND)hwnd;

    void** vtable = *(void***)swapchain;   /* first member is the vtable ptr */

    if (!umf_hook_vtable(vtable, 8, (void*)&hk_present,
                         (void**)&g_orig_present, &g_loc_present)) {
        UMF_ERROR("Overlay: failed to hook Present (vtable)");
        return false;
    }
    if (!umf_hook_vtable(vtable, 13, (void*)&hk_resize,
                         (void**)&g_orig_resize, &g_loc_resize)) {
        umf_unhook_vtable(&g_loc_present);
        UMF_ERROR("Overlay: failed to hook ResizeBuffers (vtable)");
        return false;
    }

    g_active = true;
    InterlockedExchange(&g_overlay_quiescing, 0);
    UMF_INFO("DX11 overlay installed (Present/ResizeBuffers hooked)");
    return true;
}

void umf_overlay_dx11_shutdown(void) {
    InterlockedExchange(&g_overlay_quiescing, 1);
    if (g_active) {
        g_active = false;

        if (g_hwnd && g_orig_wndproc) {
            SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)g_orig_wndproc);
            g_orig_wndproc = nullptr;
        }

        if (g_ready) {
            ImGui_ImplDX11_Shutdown();
            if (g_hwnd) ImGui_ImplWin32_Shutdown();
            ImGui::DestroyContext();
            g_ready = false;
        }

        if (g_rtv)      { g_rtv->Release();      g_rtv = nullptr; }
        if (g_context)  { g_context->Release();  g_context = nullptr; }
        if (g_device)   { g_device->Release();   g_device = nullptr; }

        umf_unhook_vtable(&g_loc_resize);
        umf_unhook_vtable(&g_loc_present);

        g_swapchain = nullptr;
        g_hwnd = nullptr;
        UMF_INFO("DX11 overlay removed");
    }
    umf_overlay_dx12_shutdown();
    if (g_probe_hwnd) {
        DestroyWindow(g_probe_hwnd);
        g_probe_hwnd = nullptr;
        UnregisterClassW(L"UmfOverlayProbe", GetModuleHandleW(nullptr));
    }
}

int umf_overlay_dx11_inflight_count(void) {
    return (int)InterlockedCompareExchange(&g_overlay_inflight, 0, 0);
}

bool umf_overlay_dx11_quiesce(uint32_t timeout_ms) {
    InterlockedExchange(&g_overlay_quiescing, 1);
    g_active = false;
    /* Restore vtable slots and WndProc first so no new calls enter hooks. */
    if (g_hwnd && g_orig_wndproc) {
        SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC, (LONG_PTR)g_orig_wndproc);
        g_orig_wndproc = nullptr;
    }
    umf_unhook_vtable(&g_loc_resize);
    umf_unhook_vtable(&g_loc_present);

    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)timeout_ms;
    while (InterlockedCompareExchange(&g_overlay_inflight, 0, 0) > 0 &&
           GetTickCount64() < deadline) {
        Sleep(5);
    }
    bool drained = (InterlockedCompareExchange(&g_overlay_inflight, 0, 0) == 0);
    if (drained) {
        if (g_ready) {
            ImGui_ImplDX11_Shutdown();
            if (g_hwnd) ImGui_ImplWin32_Shutdown();
            ImGui::DestroyContext();
            g_ready = false;
        }
        if (g_rtv)      { g_rtv->Release();      g_rtv = nullptr; }
        if (g_context)  { g_context->Release();  g_context = nullptr; }
        if (g_device)   { g_device->Release();   g_device = nullptr; }
        g_swapchain = nullptr;
        g_hwnd = nullptr;
        if (g_probe_hwnd) {
            DestroyWindow(g_probe_hwnd);
            g_probe_hwnd = nullptr;
            UnregisterClassW(L"UmfOverlayProbe", GetModuleHandleW(nullptr));
        }
        UMF_INFO("DX11 overlay quiesced and removed cleanly");
    } else {
        UMF_WARN("DX11 overlay quiesce timed out with %d call(s) still in flight",
                 umf_overlay_dx11_inflight_count());
    }
    bool dx12_drained = umf_overlay_dx12_quiesce(timeout_ms);
    return drained && dx12_drained;
}

void umf_overlay_set_frame_callback(UmfOverlayFrameFn fn) { g_frame_cb = fn; }
void umf_overlay_block_input(bool block) { g_block_input = block; }
bool umf_overlay_is_active(void) { return g_active; }

/* Default frame callback: draw the cheat list the tool pushed, with a checkbox
 * per row. Clicking a checkbox flips the model and queues the index, which the
 * tool polls over IPC and then applies in its own process (where the Target and
 * the patch engine live). The overlay never patches anything itself. */
static void draw_overlay_model() {
    if (!umf_overlay_model_enabled()) return;
    const int count = umf_overlay_model_count();

    static LONG logged = 0;
    if (InterlockedIncrement(&logged) == 1)
        UMF_INFO("Overlay: drawing model, enabled=1, rows=%d", count);

    // Always submit a window, even with zero rows. Returning early on an empty
    // model produced 0 vertices and looked identical to "overlay not drawing at
    // all"; a placeholder proves the graphics path and tells the user why it is
    // empty (no Trainer cheats pushed yet).
    ImGui::SetNextWindowSize(ImVec2(340, 0), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(40, 80), ImGuiCond_FirstUseEver);
    ImGui::Begin("HexForge", nullptr, ImGuiWindowFlags_AlwaysAutoResize);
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
                snprintf(msg, sizeof(msg), "%s: %s", row.label, st ? "ON" : "OFF");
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
                    snprintf(msg, sizeof(msg), "%s: %.3g", row.label, cur);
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
                    snprintf(msg, sizeof(msg), "%s: %.3g", row.label, cur);
                    umf_overlay_toast_push(msg, 0, 1500, GetTickCount64());
                }
            }
            ImGui::PopID();
        }
    }
    ImGui::End();
}

/* Universal auto-hook: create a throwaway device+swapchain only to reach the
 * shared DXGI Present vtable, hook it, then release the dummy. Every swapchain
 * of the same DXGI version shares that vtable in dxgi.dll, so the game's own
 * Present will call hk_present, which captures its real swapchain and finishes
 * init. Nothing is drawn until a swapchain actually presents. Fail-closed: if any
 * step fails, nothing is hooked and false is returned. */
bool umf_overlay_dx11_auto_init() {
    if (g_active) return true;

    /* A real (but hidden) window, not GetDesktopWindow(). DXGI commonly rejects
     * the desktop window as a swapchain output with DXGI_ERROR_INVALID_CALL, which
     * made the probe device fail and the overlay never arm. A tiny hidden window
     * of our own is the reliable target for the throwaway swapchain. */
    if (!g_probe_hwnd) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"UmfOverlayProbe";
        RegisterClassExW(&wc);   // idempotent enough; ignore ERROR_CLASS_ALREADY_EXISTS
        g_probe_hwnd = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
                                       0, 0, 64, 64, nullptr, nullptr, wc.hInstance, nullptr);
    }
    if (!g_probe_hwnd) {
        UMF_ERROR("Overlay: could not create the probe window (%lu)", GetLastError());
        return false;
    }

    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferCount = 1;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow = g_probe_hwnd;
    desc.SampleDesc.Count = 1;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGISwapChain* swap = nullptr;
    D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
    D3D_FEATURE_LEVEL got{};
    const D3D_DRIVER_TYPE types[] = {D3D_DRIVER_TYPE_HARDWARE, D3D_DRIVER_TYPE_WARP};
    HRESULT hr = E_FAIL;
    for (D3D_DRIVER_TYPE type : types) {
        hr = D3D11CreateDeviceAndSwapChain(nullptr, type, nullptr, 0, levels,
                                           (UINT)(sizeof(levels) / sizeof(levels[0])),
                                           D3D11_SDK_VERSION, &desc, &swap, &device, &got, &context);
        if (SUCCEEDED(hr)) break;
    }
    if (FAILED(hr) || !swap) {
        UMF_ERROR("Overlay: could not create the probe device for the Present vtable (hr=0x%08lX)", (unsigned long)hr);
        return false;
    }

    /* get_orig_present was already used for the explicit init; use separate
     * storage so both entry points stay independent. */
    if (!umf_hook_vtable(*(void***)swap, 8, (void*)&hk_present,
                         (void**)&g_orig_present, &g_loc_present)) {
        UMF_ERROR("Overlay: vtable Present hook failed (protected page / HVCI)");
        swap->Release(); context->Release(); device->Release();
        return false;
    }
    if (!umf_hook_vtable(*(void***)swap, 13, (void*)&hk_resize,
                         (void**)&g_orig_resize, &g_loc_resize)) {
        umf_unhook_vtable(&g_loc_present);
        swap->Release(); context->Release(); device->Release();
        UMF_ERROR("Overlay: vtable ResizeBuffers hook failed");
        return false;
    }

    /* The dummy is only a handle on the vtable; the hook lives in dxgi.dll. */
    swap->Release();
    context->Release();
    device->Release();

    if (!g_frame_cb) g_frame_cb = draw_overlay_model;
    g_active = true;
    UMF_INFO("DX11 overlay armed (Present vtable hooked; waiting for a present)");
    return true;
}

/* Draw helpers — every ImGui call stays inside the module that owns the
 * ImGui context (the runtime), so hosts linked against a second static
 * copy of ImGui are unaffected. */
void umf_imgui_begin(const char* title) { ImGui::Begin(title); }
void umf_imgui_text(const char* text)   { ImGui::TextUnformatted(text); }
void umf_imgui_end(void)                { ImGui::End(); }

void umf_overlay_apply_modern_theme(void) {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding    = 8.0f;
    s.FrameRounding     = 6.0f;
    s.GrabRounding      = 6.0f;
    s.PopupRounding     = 8.0f;
    s.ScrollbarRounding = 12.0f;
    s.WindowPadding     = ImVec2(12, 12);
    s.FramePadding      = ImVec2(10, 6);
    s.ItemSpacing       = ImVec2(8, 6);
    s.WindowBorderSize  = 1.0f;
    s.FrameBorderSize   = 0.0f;

    ImVec4* c = s.Colors;
    c[ImGuiCol_WindowBg]       = ImVec4(0.10f, 0.11f, 0.13f, 0.94f);
    c[ImGuiCol_Border]         = ImVec4(0.24f, 0.26f, 0.30f, 0.80f);
    c[ImGuiCol_FrameBg]        = ImVec4(0.16f, 0.17f, 0.20f, 1.00f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.20f, 0.22f, 0.26f, 1.00f);
    c[ImGuiCol_Button]         = ImVec4(0.20f, 0.22f, 0.26f, 1.00f);
    c[ImGuiCol_ButtonHovered]  = ImVec4(0.26f, 0.30f, 0.36f, 1.00f);
    c[ImGuiCol_Header]         = ImVec4(0.22f, 0.26f, 0.32f, 1.00f);
    c[ImGuiCol_CheckMark]      = ImVec4(0.42f, 0.78f, 0.95f, 1.00f);
    c[ImGuiCol_SliderGrab]     = ImVec4(0.42f, 0.78f, 0.95f, 1.00f);
    c[ImGuiCol_Text]           = ImVec4(0.92f, 0.93f, 0.95f, 1.00f);
    c[ImGuiCol_TextDisabled]   = ImVec4(0.55f, 0.57f, 0.60f, 1.00f);
}
