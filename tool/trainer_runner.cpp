// trainer_runner.cpp — the standalone trainer that Hexforge exports.
//
// A single, reusable executable: "Export Trainer" in the main tool copies this
// exe and appends the chosen cheat table as an overlay (see trainer.cpp). On
// launch the runner reads that embedded table, auto-attaches to the named game,
// and presents a compact hotkey window: a feature list with hotkeys where
// Toggle cheats lock a value on/off and Set-once cheats write a value when fired.
//
// The runner is self-contained (ADR-035): the runtime DLL, fonts and OFL texts
// are embedded as RCDATA. A Kind 5 Lua cheat extracts the runtime to
// %TEMP%\hexforge-runtime-<hash>.dll, injects it over the verified LoadLibrary
// path, connects to \\.\pipe\umf-studio-<pid> with a bounded wait, sends evalLua
// and cleans up the temp DLL on exit. The overlay and speedhack also come from
// the injected runtime.

#include "backend.hpp"
#include "trainer.hpp"
#include "cheat_health.hpp"
#include "theme.hpp"
#include "brand.hpp"
#include "fonts.hpp"
#include "embedded_runtime.hpp"
#include "ipc.hpp"

#include "update_check.hpp"
#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include <d3d11.h>
#include <dxgi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>

#include <string>
#include <vector>
#include <algorithm>
#include <ctime>
#include <cmath>
#include <cstring>

// ── D3D11 plumbing ───────────────────────────────────────────────────────────
static ID3D11Device*           g_device = nullptr;
static ID3D11DeviceContext*    g_ctx = nullptr;
static IDXGISwapChain*         g_swap = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static UINT                    g_resizeW = 0, g_resizeH = 0;

// ── Logo texture ─────────────────────────────────────────────────────────────
static ID3D11ShaderResourceView* g_logoSRV = nullptr;
static int g_logoW = 0, g_logoH = 0;

static ID3D11ShaderResourceView* LoadIconTexture(ID3D11Device* dev, HINSTANCE hInst,
                                                  int resId, int* outW, int* outH) {
    HICON hIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(resId),
                                    IMAGE_ICON, 256, 256, LR_DEFAULTCOLOR);
    if (!hIcon) hIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(resId),
                                          IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
    if (!hIcon) return nullptr;

    ICONINFO ii = {};
    if (!GetIconInfo(hIcon, &ii)) { DestroyIcon(hIcon); return nullptr; }
    HBITMAP bmp = ii.hbmColor ? ii.hbmColor : ii.hbmMask;
    if (!bmp) {
        DestroyIcon(hIcon);
        return nullptr;
    }
    BITMAP bm = {};
    GetObject(bmp, sizeof(bm), &bm);
    int w = bm.bmWidth, h = bm.bmHeight;
    if (w <= 0 || h <= 0) {
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
        DestroyIcon(hIcon); return nullptr;
    }

    HDC hdc = GetDC(nullptr);
    if (!hdc) {
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
        DestroyIcon(hIcon); return nullptr;
    }
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    std::vector<uint8_t> px((size_t)w * (size_t)h * 4);
    int dibLines = GetDIBits(hdc, bmp, 0, h, px.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, hdc);
    if (dibLines == 0) {
        if (ii.hbmColor) DeleteObject(ii.hbmColor);
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
        DestroyIcon(hIcon); return nullptr;
    }

    for (int i = 0; i < w * h; ++i) {
        std::swap(px[i * 4 + 0], px[i * 4 + 2]);
        if (px[i * 4 + 3] == 0 && (px[i * 4] | px[i * 4 + 1] | px[i * 4 + 2]))
            px[i * 4 + 3] = 255;
    }
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    DestroyIcon(hIcon);

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {};
    sd.pSysMem = px.data(); sd.SysMemPitch = w * 4;
    ID3D11Texture2D* tex = nullptr;
    dev->CreateTexture2D(&td, &sd, &tex);
    if (!tex) return nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    dev->CreateShaderResourceView(tex, nullptr, &srv);
    tex->Release();
    if (outW) *outW = w;
    if (outH) *outH = h;
    return srv;
}

// ── Cover image (decoded from embedded PNG/JPG via WIC) ──────────────────────
static ID3D11ShaderResourceView* g_gameSRV = nullptr;
static int g_gameW = 0, g_gameH = 0;

static ID3D11ShaderResourceView* LoadTextureFromImageBytes(ID3D11Device* dev,
                                                           const uint8_t* data, size_t size,
                                                           int* outW, int* outH) {
    if (!data || size == 0) return nullptr;
    IWICImagingFactory* fac = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&fac))))
        return nullptr;

    ID3D11ShaderResourceView* srv = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    do {
        if (FAILED(fac->CreateStream(&stream))) break;
        if (FAILED(stream->InitializeFromMemory((BYTE*)data, (DWORD)size))) break;
        if (FAILED(fac->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnLoad, &dec))) break;
        if (FAILED(dec->GetFrame(0, &frame))) break;
        if (FAILED(fac->CreateFormatConverter(&conv))) break;
        if (FAILED(conv->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
                                    nullptr, 0.0, WICBitmapPaletteTypeCustom)))
            break;
        UINT w = 0, h = 0;
        conv->GetSize(&w, &h);
        if (!w || !h) break;
        std::vector<uint8_t> px((size_t)w * h * 4);
        if (FAILED(conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()))) break;

        D3D11_TEXTURE2D_DESC td = {};
        td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA sd = {};
        sd.pSysMem = px.data(); sd.SysMemPitch = w * 4;
        ID3D11Texture2D* tex = nullptr;
        if (SUCCEEDED(dev->CreateTexture2D(&td, &sd, &tex)) && tex) {
            dev->CreateShaderResourceView(tex, nullptr, &srv);
            tex->Release();
            if (outW) *outW = (int)w;
            if (outH) *outH = (int)h;
        }
    } while (false);

    if (conv) conv->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    if (stream) stream->Release();
    fac->Release();
    return srv;
}

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

static void CreateRTV() {
    ID3D11Texture2D* back = nullptr;
    g_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
    if (back) { g_device->CreateRenderTargetView(back, nullptr, &g_rtv); back->Release(); }
}
static void CleanupRTV() { if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; } }
static bool CreateDeviceD3D(HWND hwnd) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width = (UINT)(std::max)(1L, rc.right - rc.left);
    sd.BufferDesc.Height = (UINT)(std::max)(1L, rc.bottom - rc.top);
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL fl;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                               levels, 2, D3D11_SDK_VERSION, &sd, &g_swap,
                                               &g_device, &fl, &g_ctx);
    if (hr == DXGI_ERROR_UNSUPPORTED)
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                           levels, 2, D3D11_SDK_VERSION, &sd, &g_swap,
                                           &g_device, &fl, &g_ctx);
    if (FAILED(hr)) return false;
    CreateRTV();
    return true;
}
static void CleanupDeviceD3D() {
    CleanupRTV();
    if (g_swap) { g_swap->Release(); g_swap = nullptr; }
    if (g_ctx) { g_ctx->Release(); g_ctx = nullptr; }
    if (g_device) { g_device->Release(); g_device = nullptr; }
}

// ── runner state ─────────────────────────────────────────────────────────────
struct Runner {
    hx::Target target;
    hx::TrainerDoc doc;
    std::string status = "looking for game...";
    bool attached = false;
    double nextProbe = 0.0;   // seconds; throttle attach / liveness probing
    std::vector<hx::CheatHealthReport> health;
    bool healthValidated = false;
    bool healthBuildChanged = false;
    uint32_t healthRecordedStamp = 0;
    uint32_t healthLiveStamp = 0;

    // Embedded runtime + IPC state (ADR-035). The runtime is injected only
    // when a Lua cheat exists (or the overlay/speedhack needs it), and is
    // re-injected for a new target pid.
    hx::RuntimeClient rt;
    uint32_t runtimePid = 0;
    bool runtimeAttempted = false;
    bool runtimeInjected = false;
    double nextRuntimeRetry = 0.0;
    uint64_t luaPending = 0;
    int luaPendingCheat = -1;
    bool luaPendingEnable = false;
    double luaPendingStart = 0.0;
    bool overlayArmed = false;
    double overlayNextSync = 0.0;
    bool showAbout = false;
    double startTime = (double)GetTickCount64() / 1000.0;
};

static const char* runner_health_glyph(hx::CheatHealth h) {
    switch (h) {
        case hx::CheatHealth::Healthy: return "OK";
        case hx::CheatHealth::Changed: return "!";
        case hx::CheatHealth::Broken: return "X";
        case hx::CheatHealth::Paused: return "||";
        case hx::CheatHealth::Unknown: return "?";
    }
    return "?";
}

static void runner_validate_health(Runner& r) {
    if (!r.target.attached()) return;
    auto summary = hx::validate_trainer_health(r.target, r.doc);
    r.health = std::move(summary.reports);
    r.healthBuildChanged = summary.moduleBuildChanged;
    r.healthRecordedStamp = summary.recordedTimeDateStamp;
    r.healthLiveStamp = summary.liveTimeDateStamp;
    r.healthValidated = true;
}

static Runner* g_run = nullptr;
static HWND    g_hwnd = nullptr;
static const int HK_BASE = 0xC000;

static std::string runner_json_escape(const std::string& in) {
    std::string o;
    o.reserve(in.size() + 8);
    for (char c : in) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if ((unsigned char)c < 0x20) { char b[8]; snprintf(b, 8, "\\u%04x", c); o += b; }
                else o += c;
        }
    }
    return o;
}

static std::string runner_json_string(const std::string& json, const char* key) {
    std::string pat = std::string("\"") + key + "\":\"";
    size_t p = json.find(pat);
    if (p == std::string::npos) return {};
    p += pat.size();
    std::string out;
    for (; p < json.size(); ++p) {
        char c = json[p];
        if (c == '"') break;
        if (c == '\\' && p + 1 < json.size()) {
            char e = json[++p];
            switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                default:  out += e;    break;
            }
        } else out += c;
    }
    return out;
}

static bool runner_lua_ok(const std::string& res) {
    return res.find("\"ok\":true") != std::string::npos;
}

static std::string runner_lua_text(const std::string& res) {
    if (runner_lua_ok(res)) return "ok";
    std::string err = runner_json_string(res, "error");
    return err.empty() ? res : ("error: " + err);
}

static bool runner_has_lua(const hx::TrainerDoc& doc) {
    for (const auto& c : doc.cheats) if (hx::is_lua_cheat(c)) return true;
    return false;
}

// Tear the runtime session state down: the pipe closes and transient Lua
// enable/disable state is forgotten. The extracted temp DLL is removed when it
// is no longer mapped by a live target.
static void runner_runtime_disconnect(Runner& r, bool cleanupFile) {
    if (r.rt.connected()) r.rt.disconnect();
    r.runtimeInjected = false;
    r.runtimePid = 0;
    r.luaPending = 0;
    r.luaPendingCheat = -1;
    r.overlayArmed = false;
    for (auto& c : r.doc.cheats) {
        if (!hx::is_lua_cheat(c)) continue;
        c.rtLuaOn = false;
        c.rtLuaPending = false;
    }
    if (cleanupFile) hx::cleanup_runtime(nullptr);
}

// Extract + inject the embedded runtime into the attached target and connect
// its IPC pipe. Bounded wait is inside inject_runtime; connection retries
// briefly for the pipe server thread to reach ConnectNamedPipe.
static bool runner_ensure_runtime(Runner& r, double now, std::string* why = nullptr) {
    if (!r.attached || !r.target.pid()) return false;
    const uint32_t pid = r.target.pid();
    if (r.runtimeInjected && r.runtimePid == pid && r.rt.connected()) return true;
    if (r.runtimePid != pid) {
        if (r.rt.connected()) r.rt.disconnect();
        r.runtimeInjected = false;
        r.runtimePid = 0;
        r.runtimeAttempted = false;
        r.luaPending = 0;
        r.luaPendingCheat = -1;
        r.overlayArmed = false;
    }
    if (now < r.nextRuntimeRetry) return false;
    r.nextRuntimeRetry = now + 5.0;
    const bool firstAttempt = !r.runtimeAttempted;
    r.runtimeAttempted = true;
    std::string error;
    if (!r.runtimeInjected) {
        if (!hx::inject_runtime(pid, &error)) {
            if (why) *why = error;
            r.status = "runtime injection failed: " + error;
            return false;
        }
        r.runtimeInjected = true;
        r.runtimePid = pid;
    }
    bool connected = false;
    // Never stall the UI thread: allow up to 3 brief polls (60 ms total) on the
    // very first inject, and a single non-blocking attempt on subsequent retries
    // (e.g. if Studio currently holds the pipe).
    const int attempts = firstAttempt ? 3 : 1;
    for (int i = 0; i < attempts; ++i) {
        if (r.rt.connect(pid, error)) { connected = true; break; }
        if (i + 1 < attempts) Sleep(20);
    }
    if (!connected) {
        if (why) *why = error.empty() ? "runtime pipe busy (close Studio if connected)" : error;
        r.status = "runtime pipe busy - close Studio or wait (" + (why ? *why : error) + ")";
        return false;
    }
    r.overlayNextSync = 0.0;
    r.overlayArmed = true;
    return true;
}

// Non-injecting connect for non-Lua trainers: if umf_runtime.dll is already
// loaded in the target (e.g. injected by Studio), attach to the shared
// multi-client pipe (ADR-058) for overlay handoff and HUD toasts without ever
// injecting a DLL on its own.
static bool runner_try_connect_existing_runtime(Runner& r, double now) {
    if (!r.attached || !r.target.pid()) return false;
    const uint32_t pid = r.target.pid();
    if (r.runtimePid == pid && r.rt.connected()) return true;
    if (r.runtimePid != pid) {
        if (r.rt.connected()) r.rt.disconnect();
        r.runtimeInjected = false;
        r.runtimePid = 0;
        r.overlayArmed = false;
    }
    if (now < r.nextRuntimeRetry) return false;
    r.nextRuntimeRetry = now + 2.0;
    std::string err;
    if (!r.rt.connect(pid, err)) return false;
    r.runtimePid = pid;
    r.overlayNextSync = 0.0;
    r.overlayArmed = true;
    return true;
}

static void runner_overlay_push(Runner& r) {
    // Delta check: skip redundant IPC pushes when the cheat list & on/off state
    // are unchanged (also paired with double-buffered staging in the runtime).
    static std::string lastSig;
    static uint32_t lastPid = 0;
    if (!r.rt.connected()) { lastPid = 0; lastSig.clear(); return; }
    if (r.overlayNextSync == 0.0) { lastPid = 0; lastSig.clear(); }
    std::string sig;
    for (const auto& c : r.doc.cheats) {
        sig += c.label;
        sig += '|';
        sig += std::to_string(c.hotkey);
        sig += '|';
        sig += ((c.freeze || c.rtApplied || c.rtLuaOn) ? '1' : '0');
        sig += '\n';
    }
    if (lastPid == r.runtimePid && sig == lastSig) return;
    lastPid = r.runtimePid;
    lastSig = std::move(sig);

    std::string err;
    r.rt.call("overlayBegin", "null", err);
    for (const auto& c : r.doc.cheats) {
        std::string params = "{\"label\":\"" + runner_json_escape(c.label) + "\",\"hotkey\":\"" +
                             std::to_string(c.hotkey) + "\",\"on\":\"" +
                             ((c.freeze || c.rtApplied || c.rtLuaOn) ? "1" : "0") + "\"";
        if (c.uiControl == 2 && c.paramName[0]) {
            char pbuf[160];
            snprintf(pbuf, sizeof(pbuf),
                     ",\"paramName\":\"%s\",\"paramMin\":\"%.4g\",\"paramMax\":\"%.4g\",\"paramStep\":\"%.4g\"",
                     c.paramName, (double)c.paramMin, (double)c.paramMax, (double)c.paramStep);
            params += pbuf;
        }
        params += "}";
        r.rt.call("overlayRow", params, err);
    }
    r.rt.call("overlayEnd", "null", err);
}

static void runner_overlay_poll(Runner& r) {
    if (!r.rt.connected()) return;
    for (int guard = 0; guard < 64; ++guard) {
        std::string err;
        std::string res = r.rt.call("overlayPoll", "null", err);
        if (res.empty()) {
            if (!r.rt.connected()) runner_runtime_disconnect(r, false);
            return;
        }
        int index = -1, on = 0;
        size_t ip = res.find("\"index\":");
        size_t op = res.find("\"on\":");
        if (ip != std::string::npos) index = atoi(res.c_str() + ip + 8);
        if (op != std::string::npos) on = atoi(res.c_str() + op + 5);
        if (index < 0) return;
        if ((size_t)index < r.doc.cheats.size()) {
            hx::Cheat& c = r.doc.cheats[(size_t)index];
            c.freeze = on != 0;
        }
    }
}

// Submit a Lua chunk over the runtime pipe. Non-blocking: the reply is
// collected by runner_poll_lua on a later frame. cheatIndex >= 0 marks a
// Kind 5 toggle (enable/disable).
static void runner_lua_submit(Runner& r, const std::string& code, int cheatIndex, bool enable,
                              double now) {
    if (!r.rt.connected()) {
        if (cheatIndex >= 0 && (size_t)cheatIndex < r.doc.cheats.size())
            r.doc.cheats[(size_t)cheatIndex].rtError = "runtime is not connected";
        return;
    }
    if (r.luaPending) return;
    std::string err;
    uint64_t id = r.rt.request("evalLua", "{\"code\":\"" + runner_json_escape(code) + "\"}", err);
    if (!id) {
        if (cheatIndex >= 0 && (size_t)cheatIndex < r.doc.cheats.size())
            r.doc.cheats[(size_t)cheatIndex].rtError = "evalLua failed: " + err;
        r.status = "Lua request failed: " + err;
        return;
    }
    r.luaPending = id;
    r.luaPendingStart = now;
    r.luaPendingCheat = cheatIndex;
    r.luaPendingEnable = enable;
    if (cheatIndex >= 0 && (size_t)cheatIndex < r.doc.cheats.size()) {
        hx::Cheat& c = r.doc.cheats[(size_t)cheatIndex];
        c.rtLuaPending = true;
        c.rtError.clear();
    }
}

static void runner_poll_lua(Runner& r) {
    if (!r.luaPending) return;
    std::string res;
    if (!r.rt.take_result(r.luaPending, res)) {
        if (!r.rt.connected()) {
            r.luaPending = 0;
            if (r.luaPendingCheat >= 0 && (size_t)r.luaPendingCheat < r.doc.cheats.size()) {
                hx::Cheat& c = r.doc.cheats[(size_t)r.luaPendingCheat];
                c.rtLuaPending = false;
                c.rtError = "runtime disconnected while Lua was running";
            }
            r.luaPendingCheat = -1;
        }
        return;
    }
    const bool ok = runner_lua_ok(res);
    const std::string text = runner_lua_text(res);
    if (r.luaPendingCheat >= 0 && (size_t)r.luaPendingCheat < r.doc.cheats.size()) {
        hx::Cheat& c = r.doc.cheats[(size_t)r.luaPendingCheat];
        c.rtLuaPending = false;
        if (ok) {
            c.rtLuaOn = r.luaPendingEnable;
            c.rtError.clear();
        } else {
            if (r.luaPendingEnable) c.freeze = false;
            c.rtError = text;
            r.status = std::string("Lua cheat '") + c.label + "' failed: " + text;
        }
    }
    r.luaPending = 0;
    r.luaPendingCheat = -1;
}

static void runner_tick_lua(Runner& r, double now) {
    if (!r.attached || !r.rt.connected()) return;
    runner_poll_lua(r);
    if (r.rt.connected()) {
        runner_overlay_poll(r);
        if (now >= r.overlayNextSync) {
            runner_overlay_push(r);
            r.overlayNextSync = now + 1.0;
        }
    }
    for (size_t ci = 0; ci < r.doc.cheats.size(); ++ci) {
        hx::Cheat& cheat = r.doc.cheats[ci];
        if (!hx::is_lua_cheat(cheat)) continue;
        if (r.luaPending) break;
        if (cheat.rtLuaPending) continue;
        if (cheat.freeze && !cheat.rtLuaOn) {
            if (cheat.script.empty()) { cheat.freeze = false; cheat.rtError = "no enable script"; continue; }
            runner_lua_submit(r, cheat.script, (int)ci, /*enable=*/true, now);
        } else if (!cheat.freeze && cheat.rtLuaOn) {
            if (!cheat.scriptOff.empty()) runner_lua_submit(r, cheat.scriptOff, (int)ci, false, now);
            else { cheat.rtLuaOn = false; cheat.rtError.clear(); }
        }
    }
}

static void runner_log_cleanup_note(const std::string& note) {
    if (note.empty()) return;
    OutputDebugStringA(("[HexForge Trainer] " + note + "\n").c_str());
    wchar_t tmp[MAX_PATH]{};
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    if (!n || n >= MAX_PATH) return;
    std::wstring logPath = std::wstring(tmp, n) + L"hexforge-trainer.log";
    HANDLE h = CreateFileW(logPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        std::string line = note + "\r\n";
        DWORD put = 0;
        WriteFile(h, line.data(), (DWORD)line.size(), &put, nullptr);
        CloseHandle(h);
    }
}

static bool prepare_runner_close() noexcept {
    if (!g_run) return true;
    try {
        std::string error;
        bool stopped = g_run->target.retry_debugger_cleanup(&error);
        std::string debuggerError = stopped ? std::string() : error;
        // Lua cheats live in the injected runtime's sandbox: run each stored
        // DISABLE chunk synchronously while the pipe is still connected.
        if (g_run->rt.connected()) {
            for (auto& c : g_run->doc.cheats) {
                if (!hx::is_lua_cheat(c)) continue;
                if (c.rtLuaOn && !c.scriptOff.empty()) {
                    std::string rpcErr;
                    std::string res = g_run->rt.call(
                        "evalLua", "{\"code\":\"" + runner_json_escape(c.scriptOff) + "\"}", rpcErr);
                    c.rtLuaPending = false;
                    c.rtLuaOn = false;
                    c.freeze = false;
                    if (res.empty() || !runner_lua_ok(res)) {
                        c.rtError = res.empty() ? rpcErr : runner_lua_text(res);
                    }
                } else {
                    c.rtLuaOn = false;
                    c.rtLuaPending = false;
                    c.freeze = false;
                }
            }
            std::string oerr;
            g_run->rt.call("overlayDisable", "null", oerr);
            g_run->rt.disconnect();
        }
        bool undone = hx::disable_code_cheats(g_run->target, g_run->doc.cheats, &error);
        std::string undoError = undone ? std::string() : error;
        bool recoveriesClean = true;
        for (const auto& recovery : hx::process_activity_recoveries()) {
            if (!hx::retry_process_activity(recovery.recoveryID, &error)) {
                recoveriesClean = false;
                g_run->status = "close delayed; remote execution recovery: " + error;
            }
        }
        for (const auto& recovery : hx::orphaned_debugger_recoveries()) {
            if (!hx::retry_orphaned_debugger_recovery(recovery.recoveryID, &error)) {
                recoveriesClean = false;
                g_run->status = "close delayed; retained debugger recovery: " + error;
            }
        }
        for (const auto& recovery : hx::orphaned_target_recoveries()) {
            if (!hx::retry_orphaned_target_recovery(recovery.recoveryID, &error)) {
                recoveriesClean = false;
                g_run->status = "close delayed; retained target recovery: " + error;
            }
        }
        if (!stopped) { g_run->status = "close delayed; debugger recovery remains owned: " + debuggerError; return false; }
        if (!undone) { g_run->status = "close delayed; code undo remains owned: " + undoError; return false; }
        if (!recoveriesClean) return false;
        if (!g_run->target.detach(&error)) {
            // A Retired cave (bytes restored, cave memory retained) can never be
            // released by a live detach by design: its memory is freed only when
            // the exact target exits. Refusing forever left the window unable to
            // close (the reported "trainer .exe hangs on X"). Allow the process to
            // exit when retention is the only debt; the cave memory stays in the
            // target until it exits, which is exactly the lifetime the rule keeps.
            const auto owners = g_run->target.exec_allocations();
            const bool onlyRetired = !owners.empty() &&
                std::all_of(owners.begin(), owners.end(), [](const hx::ExecAllocationStatus& c) {
                    return c.life == hx::ExecAllocationLife::Retired;
                });
            if (onlyRetired) {
                g_run->status = "closing with retained executable cave(s); their memory stays in the target until it exits";
                g_run->runtimeInjected = false;
                g_run->runtimePid = 0;
                g_run->overlayArmed = false;
                g_run->attached = false;
                std::string cleanupMsg;
                if (!hx::cleanup_runtime(&cleanupMsg) && !cleanupMsg.empty()) {
                    g_run->status = cleanupMsg;
                    runner_log_cleanup_note(cleanupMsg);
                }
                return true;
            }
            g_run->status = "close delayed; target cleanup or executable lifetime remains owned: " + error;
            return false;
        }
        g_run->runtimeInjected = false;
        g_run->runtimePid = 0;
        g_run->overlayArmed = false;
        g_run->attached = false;
        std::string cleanupMsg;
        if (!hx::cleanup_runtime(&cleanupMsg) && !cleanupMsg.empty()) {
            g_run->status = cleanupMsg;
            runner_log_cleanup_note(cleanupMsg);
        }
        return true;
    } catch (...) {
        // A failed message-boundary cleanup must keep the owner/window alive.
        return false;
    }
}

static std::string w2u(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}
static std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return (char)tolower(c); });
    return s;
}

// Apply a Set-once cheat right now (write its value a single time).
static void fire_set_once(Runner& r, int idx) {
    if (!r.attached || idx < 0 || idx >= (int)r.doc.cheats.size()) return;
    hx::Cheat& c = r.doc.cheats[idx];
    hx::apply_value_cheat(r.target, c);
}

// Freeze honoring the freeze mode: locked / floor / cap.
static void apply_freeze(Runner& r, hx::Cheat& c) {
    hx::apply_value_cheat(r.target, c, true);
}

static constexpr int HK_TRAINER_FRONT = 0x7101;
static bool g_trainerPinnedTopmost = false;

static void on_hotkey(WPARAM id) {
    if ((int)id == HK_TRAINER_FRONT) {
        hx::toggle_window_priority_front(g_hwnd, g_trainerPinnedTopmost);
        return;
    }
    int idx = (int)id - HK_BASE;
    if (!g_run || idx < 0 || idx >= (int)g_run->doc.cheats.size()) return;
    hx::Cheat& c = g_run->doc.cheats[idx];
    if (c.mode == 1 && hx::is_value_cheat(c)) {
        fire_set_once(*g_run, idx);
        if (g_run->rt.connected()) {
            std::string terr;
            g_run->rt.call("overlayToast",
                           "{\"text\":\"" + runner_json_escape(std::string(c.label) + ": APPLIED") + "\",\"kind\":\"1\"}",
                           terr);
        }
    } else {
        c.freeze = !c.freeze;                      // Toggle freeze
        if (g_run->rt.connected()) {
            std::string terr;
            g_run->rt.call("overlayToast",
                           "{\"text\":\"" + runner_json_escape(std::string(c.label) + (c.freeze ? ": ON" : ": OFF")) +
                           "\",\"kind\":\"" + (c.freeze ? "1" : "2") + "\"}",
                           terr);
        }
    }
}

static bool g_hkRegistered[64] = {};
static bool g_hkPrevDown[64] = {};
static double g_nextHkRetry = 0.0;

static void sync_hotkeys(Runner& r) {
    if (!g_hwnd) return;
    for (int i = 0; i < 64; ++i) {
        UnregisterHotKey(g_hwnd, HK_BASE + i);
        g_hkRegistered[i] = false;
        g_hkPrevDown[i] = false;
    }
    for (size_t i = 0; i < r.doc.cheats.size() && i < 64; ++i) {
        if (r.doc.cheats[i].hotkey) {
            g_hkRegistered[i] = RegisterHotKey(g_hwnd, HK_BASE + (int)i,
                                               hx::hk_mods_of(r.doc.cheats[i].hotkey),
                                               hx::hk_vk_of(r.doc.cheats[i].hotkey)) != 0;
        }
    }
}

// Fallback for hotkeys whose RegisterHotKey failed (e.g. Studio also open and
// holding F1/F2): retries OS registration every 1s and polls edge-triggered
// GetAsyncKeyState in the meantime so trainer hotkeys always work in-game.
static void poll_unregistered_hotkeys(Runner& r, double now) {
    if (!g_hwnd) return;
    const bool retryOs = (now >= g_nextHkRetry);
    if (retryOs) g_nextHkRetry = now + 1.0;
    const bool ctrlDown  = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool altDown   = (GetAsyncKeyState(VK_MENU)    & 0x8000) != 0;
    const bool shiftDown = (GetAsyncKeyState(VK_SHIFT)   & 0x8000) != 0;
    for (size_t i = 0; i < r.doc.cheats.size() && i < 64; ++i) {
        const int hk = r.doc.cheats[i].hotkey;
        if (!hk || g_hkRegistered[i]) continue;
        const UINT mods = hx::hk_mods_of(hk);
        const UINT vk   = hx::hk_vk_of(hk);
        if (retryOs) {
            if (RegisterHotKey(g_hwnd, HK_BASE + (int)i, mods, vk)) {
                g_hkRegistered[i] = true;
                g_hkPrevDown[i] = false;
                continue;
            }
        }
        const bool modsMatch = (((mods & MOD_CONTROL) != 0) == ctrlDown) &&
                               (((mods & MOD_ALT)     != 0) == altDown) &&
                               (((mods & MOD_SHIFT)   != 0) == shiftDown);
        const bool down = modsMatch && ((GetAsyncKeyState((int)vk) & 0x8000) != 0);
        if (down && !g_hkPrevDown[i]) {
            on_hotkey((WPARAM)(HK_BASE + (int)i));
        }
        g_hkPrevDown[i] = down;
    }
}

static uint32_t find_pid_by_name(const std::string& name) {
    std::string want = lower(name);
    for (const auto& p : hx::list_processes())
        if (lower(w2u(p.name)) == want) return p.pid;
    return 0;
}

// The held process handle is authoritative. A missing name-enumeration entry
// (or another matching PID) is not proof that this attachment has exited.
static void maintain_attach(Runner& r, double now) {
    if (now < r.nextProbe) return;
    r.nextProbe = now + 1.0;
    if (r.doc.target.empty()) { r.status = "no target process set in this trainer"; return; }

    std::string err;
    hx::TargetLife life = r.target.liveness(&err);
    r.attached = r.target.attached();
    if (life == hx::TargetLife::QueryFailed) {
        r.status = "process liveness is unknown; attachment and undo retained: " + err;
        return;
    }
    if (life == hx::TargetLife::Running) {
        for (const auto& activity : hx::process_activity_recoveries()) if (activity.pid == r.target.pid() && !activity.processExited) {
            r.status = "remote execution retains this process; cleanup must finish before mutation";
            return;
        }
        if (r.target.debugger_status().pending()) {
            r.status = "debugger transaction/recovery owns the process; mutation paused";
            return;
        }
        if (!r.target.retry_write_cleanup(&err)) {
            r.status = "memory cleanup pending; attachment retained: " + err;
            return;
        }
        if (runner_has_lua(r.doc) && !(r.runtimeInjected && r.runtimePid == r.target.pid() && r.rt.connected())) {
            std::string why;
            if (runner_ensure_runtime(r, now, &why)) {
                r.status = "attached to " + r.doc.target + "  (pid " + std::to_string(r.target.pid()) +
                           ", runtime connected)";
            } else if (!why.empty()) {
                r.status = "attached to " + r.doc.target + "  (pid " + std::to_string(r.target.pid()) +
                           ") - runtime: " + why;
            }
        } else if (!runner_has_lua(r.doc)) {
            if (runner_try_connect_existing_runtime(r, now)) {
                r.status = "attached to " + r.doc.target + "  (pid " + std::to_string(r.target.pid()) +
                           ", shared runtime connected)";
            } else {
                r.status = "attached to " + r.doc.target + "  (pid " + std::to_string(r.target.pid()) + ")";
            }
        } else {
            r.status = "attached to " + r.doc.target + "  (pid " + std::to_string(r.target.pid()) + ")";
        }
        return;
    }
    if (life == hx::TargetLife::Exited) {
        if (!r.target.detach(&err)) {
            r.status = "exited process cleanup pending: " + err;
            return;
        }
        r.attached = false;
        hx::reset_code_cheat_state(r.doc.cheats);
        runner_runtime_disconnect(r, true);
    }
    uint32_t pid = find_pid_by_name(r.doc.target);
    if (!pid) {
        r.status = "waiting for " + r.doc.target + " to start...";
        return;
    }
    if (r.target.attach(pid, err)) {
        r.attached = true;
        runner_validate_health(r);
        hx::reset_code_cheat_state(r.doc.cheats);   // fresh process, fresh patches
        runner_runtime_disconnect(r, false);
        r.status = "attached to " + r.doc.target + "  (pid " + std::to_string(pid) + ")";
        if (runner_has_lua(r.doc)) {
            std::string why;
            if (runner_ensure_runtime(r, now, &why)) {
                r.status = "attached to " + r.doc.target + "  (pid " + std::to_string(pid) +
                           ", runtime connected)";
            } else if (!why.empty()) {
                r.status = "attached to " + r.doc.target + "  (pid " + std::to_string(pid) +
                           ") - runtime: " + why;
            }
        } else if (runner_try_connect_existing_runtime(r, now)) {
            r.status = "attached to " + r.doc.target + "  (pid " + std::to_string(pid) +
                       ", shared runtime connected)";
        }
    } else {
        r.attached = r.target.attached();
        r.status = "found " + r.doc.target + " but attach failed (run as admin): " + err;
    }
}

// ── Styled link-button helper (with a drawn GitHub/Discord glyph) ────────────
enum LinkIcon { LINK_NONE = 0, LINK_GITHUB = 1, LINK_DISCORD = 2 };

static void draw_github_glyph(ImDrawList* dl, ImVec2 c, float r, ImU32 col) {
    // Simplified Octocat: round head, two ears, two eyes, little tail.
    dl->AddCircleFilled(c, r, col, 24);
    dl->AddTriangleFilled(ImVec2(c.x - r * 0.75f, c.y - r * 0.55f),
                          ImVec2(c.x - r * 0.15f, c.y - r * 0.55f),
                          ImVec2(c.x - r * 0.45f, c.y - r * 1.15f), col);
    dl->AddTriangleFilled(ImVec2(c.x + r * 0.75f, c.y - r * 0.55f),
                          ImVec2(c.x + r * 0.15f, c.y - r * 0.55f),
                          ImVec2(c.x + r * 0.45f, c.y - r * 1.15f), col);
    ImU32 eye = IM_COL32(20, 22, 30, 255);
    dl->AddCircleFilled(ImVec2(c.x - r * 0.33f, c.y + r * 0.05f), r * 0.17f, eye, 10);
    dl->AddCircleFilled(ImVec2(c.x + r * 0.33f, c.y + r * 0.05f), r * 0.17f, eye, 10);
    dl->AddBezierQuadratic(ImVec2(c.x + r * 0.9f, c.y + r * 0.4f),
                           ImVec2(c.x + r * 1.25f, c.y + r * 0.9f),
                           ImVec2(c.x + r * 0.6f, c.y + r * 1.1f), col, 2.0f);
}

static void draw_discord_glyph(ImDrawList* dl, ImVec2 c, float r, ImU32 col) {
    // Rounded "Clyde" face: pill body + two white eyes.
    ImVec2 a(c.x - r * 1.05f, c.y - r * 0.7f), b(c.x + r * 1.05f, c.y + r * 0.75f);
    dl->AddRectFilled(a, b, col, r * 0.7f);
    dl->AddTriangleFilled(ImVec2(c.x - r * 0.5f, b.y - r * 0.1f),
                          ImVec2(c.x - r * 0.1f, b.y - r * 0.1f),
                          ImVec2(c.x - r * 0.5f, b.y + r * 0.5f), col);
    ImU32 eye = IM_COL32(255, 255, 255, 255);
    dl->AddCircleFilled(ImVec2(c.x - r * 0.42f, c.y + r * 0.02f), r * 0.22f, eye, 12);
    dl->AddCircleFilled(ImVec2(c.x + r * 0.42f, c.y + r * 0.02f), r * 0.22f, eye, 12);
}

static void DrawLinkButton(const char* id, const char* label, const std::string& url, int icon,
                           ImU32 bgCol, ImU32 bgHoverCol, ImU32 borderCol, float width, float height = 36.0f) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(width, height));
    bool hov = ImGui::IsItemHovered();
    bool has = !url.empty();
    if (ImGui::IsItemClicked() && has) {
        int n = MultiByteToWideChar(CP_UTF8, 0, url.c_str(), (int)url.size(), nullptr, 0);
        std::wstring w(n, 0);
        MultiByteToWideChar(CP_UTF8, 0, url.c_str(), (int)url.size(), w.data(), n);
        ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + height), hov ? bgHoverCol : bgCol, 6.0f);
    dl->AddRect(p, ImVec2(p.x + width, p.y + height), borderCol, 6.0f, 0, 1.4f);
    ImU32 fg = IM_COL32(255, 255, 255, (hov && has) ? 255 : 190);
    float gr = height * 0.28f;
    ImVec2 gc(p.x + 6 + gr, p.y + height * 0.5f);
    if (icon == LINK_GITHUB) draw_github_glyph(dl, gc, gr, fg);
    else if (icon == LINK_DISCORD) draw_discord_glyph(dl, gc, gr, fg);
    ImVec2 ts = ImGui::CalcTextSize(label);
    float textX = icon ? (gc.x + gr + 8) : (p.x + (width - ts.x) * 0.5f);
    dl->AddText(ImVec2(textX, p.y + (height - ts.y) * 0.5f), fg, label);
    if (hov && has) ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
}

static void StyleTrainer(hx::ThemeId theme) {
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 0.0f;
    s.FrameRounding = 5.0f;
    s.GrabRounding = 4.0f;
    s.ChildRounding = 6.0f;
    s.PopupRounding = 7.0f;
    s.FrameBorderSize = 1.0f;
    s.ChildBorderSize = 1.0f;
    s.WindowPadding = ImVec2(16.0f, 14.0f);
    s.FramePadding = ImVec2(10.0f, 5.0f);
    s.ItemSpacing = ImVec2(8.0f, 7.0f);
    s.CellPadding = ImVec2(8.0f, 5.0f);
    hx::apply_theme(theme);
}

static void draw(Runner& r) {
    auto debugger = r.target.debugger_status();
    const auto activities = hx::process_activity_recoveries();
    bool activityPending = std::any_of(activities.begin(), activities.end(), [&](const auto& activity) {
        return activity.pid == r.target.pid() && activity.pending() && !activity.processExited;
    });
    // Keep every frozen Toggle cheat locked; arm/revert AOB patches on change.
    if (r.attached && !debugger.pending() && !activityPending) {
        for (auto& c : r.doc.cheats) {
            // Lua cheats run through the injected runtime's sandbox in
            // runner_tick_lua; they own no external patch bytes.
            if (hx::is_lua_cheat(c)) continue;
            if (hx::is_code_cheat(c)) {
                if (c.rtRecoveryPending) { c.freeze = false; continue; }
                if (hx::cheat_requires_acknowledgement(c)) { c.freeze = false; continue; }
                if (c.freeze && !c.rtApplied) {
                    // A refused cheat un-ticks itself so it can't retry every
                    // frame or look armed when it didn't resolve. The busy list
                    // stops two cheats patching the same bytes.
                    std::vector<hx::ActiveScript> busy = hx::armed_code_patches(r.target, r.doc.cheats);
                    if (!hx::apply_patch_cheat(r.target, c, true, nullptr, &busy)) c.freeze = false;
                }
                else if (!c.freeze && hx::code_cheat_owns_memory(c)) {
                    hx::apply_patch_cheat(r.target, c, false, &c.rtError);
                }
            } else if (hx::is_value_cheat(c) && c.mode == 0 && c.freeze) {
                apply_freeze(r, c);
            } else if (c.kind == 3) {
                hx::resolve_value_address(r.target, c);
            }
        }
    }

    const ImGuiViewport* vp = ImGui::GetMainViewport();
    const ImVec2 winSize = (vp->WorkSize.x > 0 && vp->WorkSize.y > 0) ? vp->WorkSize : ImVec2(1000, 640);
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(winSize, ImGuiCond_Always);
    ImGui::Begin("##trainer", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus);

    // ── Top bar: logo icon + title + status ──────────────────────────────────
    const float logoSize = 42.0f;
    if (g_logoSRV) {
        ImGui::Image((ImTextureID)g_logoSRV, ImVec2(logoSize, logoSize));
        ImGui::SameLine();
        // vertically nudge text to align with icon center
        float offsetY = (logoSize - ImGui::GetTextLineHeight() * 2.0f - ImGui::GetStyle().ItemSpacing.y) * 0.5f;
        if (offsetY > 0) ImGui::SetCursorPosY(ImGui::GetCursorPosY() + offsetY);
    }
    ImGui::BeginGroup();
    {
        // Glitch title: broken-light letter replacement every ~3.7s
        const char* titleText = r.doc.title.empty() ? "Trainer" : r.doc.title.c_str();
        ImGui::SetWindowFontScale(1.5f);
        ImVec2 titlePos = ImGui::GetCursorScreenPos();
        ImVec2 titleSize = ImGui::CalcTextSize(titleText);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImFont* font = ImGui::GetFont();
        float fontSize = ImGui::GetFontSize();

        double now = (double)GetTickCount64() / 1000.0;
        double phase = fmod(now, 3.7);
        // Two quick flickers: 0-120ms and 160-210ms (broken light feel)
        bool glitching = (phase < 0.12) || (phase > 0.16 && phase < 0.21);

        if (glitching) {
            // Build a glitched copy: replace ~35% of letters with symbols
            static const char syms[] = "#@$!%&*_=+<>?/|~^";
            std::string g = titleText;
            unsigned seed = (unsigned)(now * 837.0);
            for (size_t i = 0; i < g.size(); ++i) {
                seed = seed * 1103515245u + 12345u;
                if (g[i] != ' ' && ((seed >> 16) % 100) < 35)
                    g[i] = syms[(seed >> 8) % (sizeof(syms) - 1)];
            }
            // Chromatic split during glitch
            float jitter = ((seed % 5) - 2) * 1.0f;
            dl->AddText(font, fontSize, ImVec2(titlePos.x + 2.5f + jitter, titlePos.y),
                        IM_COL32(255, 50, 80, 70), g.c_str());
            dl->AddText(font, fontSize, ImVec2(titlePos.x - 2.0f, titlePos.y + 1.0f),
                        IM_COL32(60, 200, 255, 60), g.c_str());
            dl->AddText(font, fontSize, titlePos, IM_COL32(125, 92, 255, 255), g.c_str());
        } else {
            // Clean title
            dl->AddText(font, fontSize, titlePos, IM_COL32(125, 92, 255, 255), titleText);
        }

        ImGui::Dummy(titleSize);
        ImGui::SetWindowFontScale(1.0f);
    }
    bool ok = r.attached && !debugger.pending() && !activityPending;
    const double bootElapsed = (double)GetTickCount64() / 1000.0 - r.startTime;
    if (bootElapsed < 0.55) {
        const char* stage = bootElapsed < 0.18 ? "loading fonts..."
                          : bootElapsed < 0.36 ? "loading theme..."
                                               : "validating health...";
        ImGui::TextColored(ImVec4(0.65f, 0.56f, 1.0f, 1.0f), "... %s", stage);
    } else {
        ImGui::TextColored(ok ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(1.0f, 0.71f, 0.33f, 1),
                           "%s%s", ok ? "> " : "... ", r.status.c_str());
    }
    ImGui::EndGroup();
    for (const auto& activity : activities) {
        ImGui::TextColored(ImVec4(1, 0.71f, 0.33f, 1), "Remote execution recovery %llu (pid %u)",
                           (unsigned long long)activity.recoveryID, activity.pid);
        ImGui::SameLine();
        char key[48];
        snprintf(key, sizeof(key), "activity-%llu", (unsigned long long)activity.recoveryID);
        ImGui::PushID(key);
        ImGui::BeginDisabled(activity.phase == hx::DebugPhase::Starting);
        if (ImGui::SmallButton("Retry remote cleanup")) {
            std::string error;
            r.status = hx::retry_process_activity(activity.recoveryID, &error) ?
                "remote ownership recovered; injection was not replayed" : "remote cleanup pending: " + error;
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    if (debugger.phase == hx::DebugPhase::RecoveryPending || debugger.phase == hx::DebugPhase::Stopped) {
        ImGui::TextColored(ImVec4(1, 0.71f, 0.33f, 1), "Debugger recovery %llu remains owned%s",
                           (unsigned long long)debugger.recoveryID,
                           debugger.byteRecoveryPending ? "; byte rollback pending" : "");
        ImGui::SameLine();
        if (ImGui::SmallButton("Retry debugger cleanup")) {
            std::string error;
            r.status = r.target.retry_debugger_cleanup(&error) ? "debugger ownership recovered" : "debugger retry pending: " + error;
        }
    }
    if (r.healthBuildChanged) {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.35f, 0.25f, 0.05f, 0.85f));
        ImGui::BeginChild("##versionbanner", ImVec2(0, 46), true);
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f),
                           "Game version changed: recorded build %u, live build %u - validate the cheats below.",
                           r.healthRecordedStamp, r.healthLiveStamp);
        ImGui::EndChild();
        ImGui::PopStyleColor();
    }
    ImGui::Separator();

    // ── Main content: left panel (game image + links) | right panel (cheats) ─
    float availW = ImGui::GetContentRegionAvail().x;
    float availH = ImGui::GetContentRegionAvail().y;
    float leftW = availW * 0.24f;
    float gap = ImGui::GetStyle().ItemSpacing.x;

    // ── Left panel ───────────────────────────────────────────────────────────
    ImGui::BeginChild("##left_panel", ImVec2(leftW, availH), ImGuiChildFlags_Borders);
    {
        float panelW = ImGui::GetContentRegionAvail().x;

        // Game cover. With an image it fills a good portion of the panel; with no
        // image a compact branded card is shown instead of a huge empty box (the
        // reported "massive placeholder" complaint).
        const bool haveImage = g_gameSRV && g_gameW > 0 && g_gameH > 0;
        float imgH = haveImage ? availH * 0.58f : 96.0f;
        ImGui::BeginChild("##game_img", ImVec2(panelW, imgH), ImGuiChildFlags_Borders);
        {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImVec2 p0 = ImGui::GetCursorScreenPos();
            ImVec2 sz = ImGui::GetContentRegionAvail();
            ImVec2 p1(p0.x + sz.x, p0.y + sz.y);
            dl->AddRectFilledMultiColor(p0, p1,
                IM_COL32(18, 20, 32, 255), IM_COL32(18, 20, 32, 255),
                IM_COL32(30, 35, 55, 255), IM_COL32(30, 35, 55, 255));
            if (haveImage) {
                float scale = (std::min)(sz.x / g_gameW, sz.y / g_gameH);
                float w = g_gameW * scale, h = g_gameH * scale;
                ImVec2 a(p0.x + (sz.x - w) * 0.5f, p0.y + (sz.y - h) * 0.5f);
                dl->AddImage((ImTextureID)g_gameSRV, a, ImVec2(a.x + w, a.y + h));
            } else {
                // Compact branded card: title initial + target name, centered.
                const char* glyph = r.doc.title.empty() ? "HF" : r.doc.title.c_str();
                char initial[2] = {glyph[0], 0};
                ImVec2 big = ImGui::CalcTextSize(initial);
                float bx = p0.x + sz.x * 0.5f;
                dl->AddCircleFilled(ImVec2(bx, p0.y + sz.y * 0.40f), 26.0f, IM_COL32(125, 92, 255, 200));
                dl->AddText(ImVec2(bx - big.x * 0.5f, p0.y + sz.y * 0.40f - big.y * 0.5f),
                            IM_COL32(255, 255, 255, 235), initial);
                const char* sub = r.doc.target.empty() ? "trainer" : r.doc.target.c_str();
                ImVec2 subT = ImGui::CalcTextSize(sub);
                dl->AddText(ImVec2(bx - subT.x * 0.5f, p0.y + sz.y * 0.72f),
                            IM_COL32(150, 155, 180, 220), sub);
            }
        }
        ImGui::EndChild();

        // Game metadata & shortcut legend in sidebar
        ImGui::Spacing();
        ImGui::TextDisabled("Process: %s", r.doc.target.empty() ? "(any)" : r.doc.target.c_str());
        if (r.attached && r.target.pid())
            ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1), "PID: %u (attached)", r.target.pid());
        else
            ImGui::TextDisabled("PID: waiting...");
        if (!r.doc.author.empty()) ImGui::TextDisabled("Credit: %s", r.doc.author.c_str());
        if (!r.doc.version.empty()) ImGui::TextDisabled("Version: %s", r.doc.version.c_str());
        ImGui::Separator();
        ImGui::TextDisabled("Insert: hide overlay");
        ImGui::TextDisabled("Ctrl+Insert: show/hide UI");
        const std::string updTargetUrl = !r.doc.updateUrl.empty()
            ? r.doc.updateUrl
            : (r.doc.github.rfind("https://", 0) == 0 ? r.doc.github : std::string());
        if (!updTargetUrl.empty()) {
            ImGui::Spacing();
            static std::mutex trUpdMu;
            static hx::UpdateCheckResult trUpdRes;
            static std::atomic<bool> trUpdBusy{false};
            const bool checking = trUpdBusy.load();
            if (checking) ImGui::BeginDisabled();
            if (ImGui::Button(checking ? "Checking..." : "Check for update", ImVec2(panelW, 26))) {
                trUpdBusy = true;
                std::string url = updTargetUrl;
                std::string cur = r.doc.version.empty() ? std::string(hx::kVersion) : r.doc.version;
                {
                    std::lock_guard<std::mutex> lk(trUpdMu);
                    trUpdRes = {};
                    trUpdRes.state = hx::UpdateState::Checking;
                    trUpdRes.message = "Checking...";
                }
                std::thread([url, cur]() {
                    auto res = hx::check_for_update_https(url, cur);
                    {
                        std::lock_guard<std::mutex> lk(trUpdMu);
                        trUpdRes = std::move(res);
                    }
                    trUpdBusy = false;
                }).detach();
            }
            if (checking) ImGui::EndDisabled();
            hx::UpdateCheckResult snap;
            {
                std::lock_guard<std::mutex> lk(trUpdMu);
                snap = trUpdRes;
            }
            if (snap.state != hx::UpdateState::Idle) {
                ImVec4 col = snap.state == hx::UpdateState::UpToDate ? ImVec4(0.24f, 0.86f, 0.52f, 1)
                           : snap.state == hx::UpdateState::UpdateAvailable ? ImVec4(1.0f, 0.78f, 0.25f, 1)
                           : snap.state == hx::UpdateState::Error ? ImVec4(1.0f, 0.45f, 0.35f, 1)
                           : ImVec4(0.65f, 0.70f, 0.78f, 1);
                ImGui::TextColored(col, "%s", snap.message.c_str());
                if (snap.state == hx::UpdateState::UpdateAvailable && !snap.releaseUrl.empty()) {
                    if (ImGui::SmallButton("Open Update Page")) hx::open_https_url(snap.releaseUrl);
                }
            }
        }

        float btnH = 34.0f;
        float btnSpacing = 6.0f;
        float totalBtnH = btnH * 2 + btnSpacing;
        float remainH = ImGui::GetContentRegionAvail().y;
        if (remainH > totalBtnH + 4)
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + remainH - totalBtnH - 4);

        // GitHub + Discord: use the author's links baked into the trainer. The
        // Discord button is hidden until a community URL exists, rather than
        // showing a dead button.
        const std::string githubUrl = r.doc.github.empty() ? std::string(hx::kRepoUrl) : r.doc.github;
        DrawLinkButton("##gh", "GitHub", githubUrl, LINK_GITHUB,
                       IM_COL32(22, 27, 38, 255), IM_COL32(35, 42, 58, 255),
                       IM_COL32(60, 65, 90, 255), panelW, btnH);
        if (!r.doc.discord.empty()) {
            ImGui::Spacing();
            DrawLinkButton("##dc", "Discord", r.doc.discord, LINK_DISCORD,
                           IM_COL32(40, 28, 80, 255), IM_COL32(58, 42, 110, 255),
                           IM_COL32(88, 70, 150, 255), panelW, btnH);
        } else {
            ImGui::Spacing();
            ImGui::TextDisabled("Community links on GitHub");
        }
    }
    ImGui::EndChild();

    ImGui::SameLine();

    // ── Right panel: trainer controls ────────────────────────────────────────
    ImGui::BeginChild("##right_panel", ImVec2(0, availH), ImGuiChildFlags_Borders);
    {
        // Pure Insert while trainer window is focused toggles the in-game DX11 overlay.
        if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Insert, false) &&
            !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift && !ImGui::GetIO().KeyAlt &&
            r.rt.connected()) {
            std::string oerr;
            r.rt.call("overlayToggle", "null", oerr);
        }

        auto push_live_param = [&](const hx::Cheat& ch) {
            if (!r.rt.connected() || ch.paramName[0] == '\0') return;
            char pjson[160];
            snprintf(pjson, sizeof(pjson), "{\"name\":\"%s\",\"value\":\"%s\"}", ch.paramName, ch.value);
            std::string perr;
            r.rt.call("setParam", pjson, perr);
        };

        // Clear, actionable notification banner for the user whenever a runtime
        // pipe conflict, missing target, or broken health condition occurs.
        if (!ok) {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.24f, 0.18f, 0.06f, 0.90f));
            ImGui::BeginChild("##notice_wait", ImVec2(0, 34), ImGuiChildFlags_Borders);
            ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.30f, 1.0f),
                               "Waiting for %s - launch the game to activate cheats.",
                               r.doc.target.empty() ? "target process" : r.doc.target.c_str());
            ImGui::EndChild();
            ImGui::PopStyleColor();
        } else if (!r.rt.connected() && runner_has_lua(r.doc)) {
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.28f, 0.14f, 0.08f, 0.92f));
            ImGui::BeginChild("##notice_pipe", ImVec2(0, 48), ImGuiChildFlags_Borders);
            ImGui::TextColored(ImVec4(1.0f, 0.65f, 0.30f, 1.0f),
                               "Runtime pipe busy: another client (e.g. HexForge Studio) is connected to pid %u.",
                               r.target.pid());
            ImGui::TextDisabled("Close HexForge Studio so this Trainer can control Lua cheats and the in-game overlay.");
            ImGui::EndChild();
            ImGui::PopStyleColor();
        }

        // Quick 1-Col / 2-Col view switcher so every trainer feels crisp at any option count.
        {
            const bool twoCol = r.doc.layout.columns >= 2;
            ImGui::TextDisabled("Layout:");
            ImGui::SameLine();
            if (ImGui::SmallButton(twoCol ? "Switch to 1-Column" : "Switch to 2-Column (Grid)")) {
                r.doc.layout.columns = twoCol ? 1 : 2;
            }
            ImGui::Separator();
        }

        auto draw_pill_switch_shared = [](const char* id, bool on, bool disabled) -> bool {
            const float w = 36.0f, h = 18.0f, rRad = h * 0.5f;
            ImVec2 p = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton(id, ImVec2(w, h));
            const bool clicked = !disabled && ImGui::IsItemClicked();
            const bool hovered = !disabled && ImGui::IsItemHovered();
            ImDrawList* dl = ImGui::GetWindowDrawList();
            ImU32 bg = disabled ? IM_COL32(36, 38, 48, 180)
                     : on       ? (hovered ? IM_COL32(46, 184, 108, 255) : IM_COL32(36, 156, 92, 255))
                                : (hovered ? IM_COL32(66, 70, 88, 255)  : IM_COL32(48, 52, 66, 255));
            dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), bg, rRad);
            const float knobX = on ? (p.x + w - rRad) : (p.x + rRad);
            dl->AddCircleFilled(ImVec2(knobX, p.y + rRad), rRad - 2.5f,
                                disabled ? IM_COL32(130, 134, 148, 200) : IM_COL32(242, 245, 255, 255));
            return clicked;
        };

        if (r.doc.cheats.empty()) {
            ImGui::TextWrapped("This trainer has no cheats embedded.");
        } else if (r.doc.layout.columns >= 2) {
            // ── 2-Column FLiNG-grade option grid (ADR-054) ───────────────────
            auto draw_pill_switch = [](const char* id, bool on, bool disabled) -> bool {
                const float w = 36.0f, h = 18.0f, rRad = h * 0.5f;
                ImVec2 p = ImGui::GetCursorScreenPos();
                ImGui::InvisibleButton(id, ImVec2(w, h));
                const bool clicked = !disabled && ImGui::IsItemClicked();
                const bool hovered = !disabled && ImGui::IsItemHovered();
                ImDrawList* dl = ImGui::GetWindowDrawList();
                ImU32 bg = disabled ? IM_COL32(36, 38, 48, 180)
                         : on       ? (hovered ? IM_COL32(46, 184, 108, 255) : IM_COL32(36, 156, 92, 255))
                                    : (hovered ? IM_COL32(66, 70, 88, 255)  : IM_COL32(48, 52, 66, 255));
                dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), bg, rRad);
                const float knobX = on ? (p.x + w - rRad) : (p.x + rRad);
                dl->AddCircleFilled(ImVec2(knobX, p.y + rRad), rRad - 2.5f,
                                    disabled ? IM_COL32(130, 134, 148, 200) : IM_COL32(242, 245, 255, 255));
                return clicked;
            };

            const auto display = hx::layout_display_order(r.doc.layout, r.doc.cheats.size());
            // Group into deterministic first-seen [Category] sections (ADR-060).
            std::vector<std::string> catOrder;
            std::vector<std::vector<size_t>> catItems;
            for (size_t idx : display) {
                std::string cat, disp;
                hx::split_cheat_category(r.doc.cheats[idx].label, cat, disp);
                size_t ci = 0;
                for (; ci < catOrder.size(); ++ci) if (catOrder[ci] == cat) break;
                if (ci == catOrder.size()) { catOrder.push_back(cat); catItems.emplace_back(); }
                catItems[ci].push_back(idx);
            }
            const bool showCatHeaders = (catOrder.size() > 1 || (catOrder.size() == 1 && catOrder[0] != "General"));
            ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(10.0f, 7.0f));
            if (ImGui::BeginTable("cheats_2col", 2,
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY |
                                      ImGuiTableFlags_SizingStretchSame | ImGuiTableFlags_PadOuterX)) {
                ImGui::TableSetupColumn("Hotkeys   |   Options", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Hotkeys   |   Options ", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableHeadersRow();
                for (size_t gi = 0; gi < catOrder.size(); ++gi) {
                    if (showCatHeaders) {
                        ImGui::TableNextRow();
                        ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(125, 92, 255, 36));
                        ImGui::TableSetColumnIndex(0);
                        ImGui::TextColored(ImVec4(0.70f, 0.58f, 1.0f, 1.0f), "| %s", catOrder[gi].c_str());
                    }
                    const auto& items = catItems[gi];
                    const size_t half = (items.size() + 1) / 2;
                    for (size_t row = 0; row < half; ++row) {
                        ImGui::TableNextRow();
                        for (int colIdx = 0; colIdx < 2; ++colIdx) {
                            ImGui::TableSetColumnIndex(colIdx);
                            const size_t di = (colIdx == 0) ? row : (row + half);
                            if (di >= items.size()) continue;
                            const size_t i = items[di];
                            hx::Cheat& c = r.doc.cheats[i];
                            std::string catTmp, cleanLabel;
                            hx::split_cheat_category(c.label, catTmp, cleanLabel);
                            ImGui::PushID((int)i);
                            const bool rowActive = hx::is_lua_cheat(c) ? c.rtLuaOn : (c.freeze && c.mode == 0);
                            const bool luaReady = hx::is_lua_cheat(c) && r.rt.connected();
                            const bool dis = !ok || (hx::is_lua_cheat(c) && !luaReady);

                            // Hotkey pill
                            ImGui::TextColored(ImVec4(0.76f, 0.78f, 0.90f, 1.0f), "%-9s",
                                               c.hotkey ? hx::hk_name(c.hotkey).c_str() : "-");
                            ImGui::SameLine(0, 8);

                            // Control: APPLY button or sliding pill toggle switch
                            if (c.uiControl == 1 || (c.mode == 1 && hx::is_value_cheat(c))) {
                                if (dis) ImGui::BeginDisabled();
                                ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.49f, 0.36f, 1.0f, 0.90f));
                                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.56f, 0.44f, 1.0f, 1.0f));
                                if (ImGui::SmallButton(" APPLY ")) {
                                    push_live_param(c);
                                    if (hx::is_value_cheat(c)) fire_set_once(r, (int)i);
                                    else if (hx::is_lua_cheat(c)) c.freeze = true;
                                }
                                ImGui::PopStyleColor(2);
                                if (dis) ImGui::EndDisabled();
                            } else {
                                if (draw_pill_switch("##sw", c.freeze, dis)) {
                                    push_live_param(c);
                                    c.freeze = !c.freeze;
                                }
                            }

                            // Feature name (category prefix stripped when grouped)
                            ImGui::SameLine(0, 10);
                            const char* showName = showCatHeaders ? cleanLabel.c_str() : c.label;
                            if (rowActive)
                                ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1), "%s", showName);
                            else
                                ImGui::TextUnformatted(showName);

                            // Optional Stepper (< val >) or inline value box
                            if (c.uiControl == 2) {
                                ImGui::SameLine(0, 10);
                                double curV = std::strtod(c.value, nullptr);
                                if (ImGui::SmallButton(" < ")) {
                                    curV -= c.paramStep;
                                    if (curV < c.paramMin) curV = c.paramMin;
                                    snprintf(c.value, sizeof(c.value), "%.4g", curV);
                                    push_live_param(c);
                                }
                                ImGui::SameLine(0, 4);
                                ImGui::SetNextItemWidth(52);
                                if (ImGui::InputText("##sv", c.value, sizeof(c.value))) push_live_param(c);
                                ImGui::SameLine(0, 4);
                                if (ImGui::SmallButton(" > ")) {
                                    curV += c.paramStep;
                                    if (curV > c.paramMax) curV = c.paramMax;
                                    snprintf(c.value, sizeof(c.value), "%.4g", curV);
                                    push_live_param(c);
                                }
                            } else if (c.uiControl == 1 || (hx::is_value_cheat(c) && c.mode == 1)) {
                                ImGui::SameLine(0, 10);
                                ImGui::SetNextItemWidth(76);
                                if (ImGui::InputText("##av", c.value, sizeof(c.value))) push_live_param(c);
                            }

                            if (c.note[0]) {
                                ImGui::SameLine(0, 6);
                                ImGui::TextColored(ImVec4(0.35f, 0.72f, 1.0f, 1), "(!)");
                                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", c.note);
                            }
                            ImGui::PopID();
                        }
                    }
                }
                ImGui::EndTable();
            }
            ImGui::PopStyleVar();
        } else {
            if (ImGui::BeginTable("cheats", 6,
                                  ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
                                      ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
                ImGui::TableSetupColumn("Health", ImGuiTableColumnFlags_WidthFixed, 58);
                ImGui::TableSetupColumn("Feature", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, 54);
                ImGui::TableSetupColumn("Now", ImGuiTableColumnFlags_WidthFixed, 96);
                ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, 84);
                ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 84);
                ImGui::TableHeadersRow();
                // Display order and visibility come from the saved layout, so a
                // drag-and-drop arrangement made in Studio is what the user sees.
                const auto display = hx::layout_display_order(r.doc.layout, r.doc.cheats.size());
                for (size_t di = 0; di < display.size(); ++di) {
                    const size_t i = display[di];
                    hx::Cheat& c = r.doc.cheats[i];
                    ImGui::TableNextRow();
                    const bool rowActive = hx::is_lua_cheat(c) ? c.rtLuaOn : (c.freeze && c.mode == 0);
                    ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg1,
                                           rowActive ? IM_COL32(24, 54, 36, 120)
                                                     : IM_COL32(0, 0, 0, 0));
                    ImGui::PushID((int)i);
                    ImGui::TableSetColumnIndex(0);
                    {
                        hx::CheatHealth h = i < r.health.size() ? r.health[i].health : hx::CheatHealth::Unknown;
                        ImVec4 col = h == hx::CheatHealth::Healthy ? ImVec4(0.24f, 0.86f, 0.52f, 1)
                                   : h == hx::CheatHealth::Changed ? ImVec4(1.0f, 0.71f, 0.33f, 1)
                                   : h == hx::CheatHealth::Broken ? ImVec4(1.0f, 0.4f, 0.4f, 1)
                                   : ImVec4(0.65f, 0.68f, 0.78f, 1);
                        ImGui::TextColored(col, "%s", runner_health_glyph(h));
                        if (ImGui::IsItemHovered() && i < r.health.size())
                            ImGui::SetTooltip("%s - %s", hx::cheat_health_name(h), r.health[i].detail.c_str());
                    }

                    ImGui::TableSetColumnIndex(1);
                    if (rowActive)
                        ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1), "* %s", c.label);
                    else
                        ImGui::TextUnformatted(c.label);
                    if (c.kind == 3 && ImGui::IsItemHovered())
                        ImGui::SetTooltip("Pointer: %s", hx::format_pointer_chain(c.pointer).c_str());
                    if (c.note[0]) {
                        ImGui::SameLine(0, 4);
                        ImGui::TextColored(ImVec4(0.3f, 0.66f, 1.0f, 1), "(i)");
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", c.note);
                    }

                    ImGui::TableSetColumnIndex(2);
                    ImGui::TextUnformatted(c.hotkey ? hx::hk_name(c.hotkey).c_str() : "-");

                    ImGui::TableSetColumnIndex(3);
                    hx::push_code_font();
                    if (hx::is_lua_cheat(c))
                        ImGui::TextColored(c.rtLuaPending ? ImVec4(1, 0.71f, 0.33f, 1) :
                                           c.rtLuaOn ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(0.6f, 0.6f, 0.65f, 1),
                                           c.rtLuaPending ? "running" : c.rtLuaOn ? "ON" : "off");
                    else if (hx::is_code_cheat(c))
                        ImGui::TextColored(c.rtRecoveryPending ? ImVec4(1, 0.71f, 0.33f, 1) :
                                           c.rtApplied ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(0.6f, 0.6f, 0.65f, 1),
                                           c.rtRecoveryPending ? "undo pending" : c.rtApplied ? "ON" : "off");
                    else
                        ImGui::TextUnformatted(ok ? hx::fmt_value_at(r.target, c.kind == 3 ? c.rtAddr : c.addr,
                                                                    hx::scan_type_of(c.type)).c_str() : "-");
                    if (ok && c.kind == 3 && !c.rtAddr) {
                        ImGui::SameLine();
                        ImGui::TextColored(ImVec4(1, 0.55f, 0.3f, 1), "paused");
                    }
                    if (!c.rtError.empty()) {
                        ImGui::SameLine(0, 4);
                        ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "(!)");
                        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", c.rtError.c_str());
                    }

                    // Editable amount: change ammo/money here without recreating anything.
                    ImGui::TableSetColumnIndex(4);
                    ImGui::SetNextItemWidth(-1);
                    if (c.kind == 2) ImGui::TextDisabled("script");
                    else if (c.kind == 5) ImGui::TextDisabled("lua");
                    else if (c.kind == 4) ImGui::TextDisabled("author code");
                    else ImGui::InputText("##v", c.value, sizeof(c.value));
                    hx::pop_code_font();

                    ImGui::TableSetColumnIndex(5);
                    const bool luaReady = hx::is_lua_cheat(c) && r.rt.connected();
                    if (!ok || (hx::is_lua_cheat(c) && !luaReady)) ImGui::BeginDisabled();
                    if (c.mode == 0 || hx::is_code_cheat(c) || hx::is_lua_cheat(c)) {
                        if (c.rtRecoveryPending && hx::is_code_cheat(c)) {
                            if (ImGui::SmallButton("Retry Undo")) hx::apply_patch_cheat(r.target, c, false, &c.rtError);
                        } else {
                            if (draw_pill_switch_shared("##sw1", c.freeze, !ok || (hx::is_lua_cheat(c) && !luaReady))) {
                                push_live_param(c);
                                c.freeze = !c.freeze;
                            }
                        }
                    } else {
                        if (ImGui::SmallButton("Activate")) fire_set_once(r, (int)i);
                    }
                    if (!ok || (hx::is_lua_cheat(c) && !luaReady)) ImGui::EndDisabled();
                    if (hx::is_lua_cheat(c) && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
                        if (!r.rt.connected())
                            ImGui::SetTooltip("Injecting the embedded runtime...");
                        else if (!c.rtError.empty())
                            ImGui::SetTooltip("%s", c.rtError.c_str());
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
        }

        // Info text at bottom of right panel
        ImGui::Separator();
        ImGui::TextDisabled("Edit the Value box to change the amount live (e.g. type a new ammo count) - no need to remake a cheat.");
        ImGui::TextDisabled("Toggle: freeze locks the value every frame (infinite). Set once: writes the value now. Hotkeys work in-game.");
        ImGui::TextDisabled("Published code caves stay retained until game exit; closing may wait for that exact target to exit.");
        if (r.rt.connected()) {
            ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1), "Embedded runtime connected (pid %u, Lua/overlay ready)", r.runtimePid);
            if (!hx::runtime_temp_path().empty()) {
                ImGui::TextDisabled("Temp runtime: %s (deleted after target exits, or scheduled for delete on reboot).",
                                    w2u(hx::runtime_temp_path()).c_str());
            }
        } else if (r.runtimeAttempted && runner_has_lua(r.doc)) {
            ImGui::TextColored(ImVec4(1, 0.71f, 0.33f, 1), "Embedded runtime not connected - Lua cheats wait for the target.");
        }
        if (ImGui::Button("About / licences")) r.showAbout = !r.showAbout;
        if (r.showAbout) {
            ImGui::TextDisabled("%s v%s - standalone trainer with embedded runtime.", hx::kBrandName, hx::kVersion);
            ImGui::TextDisabled("Runtime, fonts and OFL texts are embedded in this executable.");
            ImGui::TextDisabled("Bundled fonts: Inter and JetBrains Mono, SIL Open Font License 1.1.");
            if (ImGui::CollapsingHeader("Expandable OFL licence texts##runner-ofl")) {
                static bool oflLoaded = false;
                static std::string interOfl;
                static std::string monoOfl;
                if (!oflLoaded) {
                    hx::bundled_text_resource(hx::kResInterOfl, L"assets\\fonts\\Inter-OFL.txt", interOfl);
                    hx::bundled_text_resource(hx::kResMonoOfl, L"assets\\fonts\\JetBrainsMono-OFL.txt", monoOfl);
                    oflLoaded = true;
                }
                if (!interOfl.empty()) {
                    ImGui::TextUnformatted("Inter (Inter-OFL.txt)");
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.08f, 0.09f, 0.12f, 0.7f));
                    ImGui::BeginChild("##inter-ofl", ImVec2(0, 120), ImGuiChildFlags_Borders);
                    ImGui::TextWrapped("%s", interOfl.c_str());
                    ImGui::EndChild();
                    ImGui::PopStyleColor();
                }
                if (!monoOfl.empty()) {
                    ImGui::TextUnformatted("JetBrains Mono (JetBrainsMono-OFL.txt)");
                    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.08f, 0.09f, 0.12f, 0.7f));
                    ImGui::BeginChild("##mono-ofl", ImVec2(0, 120), ImGuiChildFlags_Borders);
                    ImGui::TextWrapped("%s", monoOfl.c_str());
                    ImGui::EndChild();
                    ImGui::PopStyleColor();
                }
            }
        }
        {
            std::string credit = std::string("Made with ") + hx::kBrandName;
            credit += "  -  by " + (r.doc.author.empty() ? std::string(hx::kAuthor) : r.doc.author);
            if (!r.doc.version.empty()) credit += "  v" + r.doc.version;
            ImGui::TextDisabled("%s", credit.c_str());
            ImGui::TextDisabled("Actively developed - issues and contributions welcome on GitHub.");
        }
    }
    ImGui::EndChild();

    ImGui::End();
}

static LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    switch (msg) {
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) { g_resizeW = LOWORD(lp); g_resizeH = HIWORD(lp); }
            return 0;
        case WM_HOTKEY: on_hotkey(wp); return 0;
        case WM_CLOSE:
            if (prepare_runner_close()) DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int APIENTRY wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    Runner run;
    g_run = &run;
    if (!hx::read_embedded_trainer(run.doc)) {
        run.doc.title = "Hexforge Trainer";
        run.status = "no trainer data embedded in this exe";
    }
    hx::enable_debug_privilege();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);   // for WIC image decoding

    std::wstring wtitle(run.doc.title.begin(), run.doc.title.end());

    HBRUSH bgBrush = CreateSolidBrush(RGB(24, 24, 34));
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(101));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = bgBrush;
    wc.lpszClassName = L"HexforgeTrainerWnd";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, wtitle.c_str(), WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, 1000, 640, nullptr, nullptr, hInst, nullptr);
    g_hwnd = hwnd;
    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        UnregisterClassW(wc.lpszClassName, hInst);
        DeleteObject(bgBrush);
        return 1;
    }
    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    // Relocate trainer imgui.ini to %LOCALAPPDATA%\HexForge\trainer-ui.ini so
    // running a standalone trainer from Desktop/Downloads never drops an .ini
    // file in the working directory.
    static std::string g_trainerIniPath;
    {
        PWSTR localApp = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &localApp)) && localApp) {
            std::wstring dir = std::wstring(localApp) + L"\\HexForge";
            CreateDirectoryW(dir.c_str(), nullptr);
            std::wstring iniW = dir + L"\\trainer-ui.ini";
            int n = WideCharToMultiByte(CP_UTF8, 0, iniW.c_str(), (int)iniW.size(), nullptr, 0, nullptr, nullptr);
            if (n > 0) {
                g_trainerIniPath.resize((size_t)n);
                WideCharToMultiByte(CP_UTF8, 0, iniW.c_str(), (int)iniW.size(), g_trainerIniPath.data(), n, nullptr, nullptr);
            }
            CoTaskMemFree(localApp);
        }
    }
    ImGui::GetIO().IniFilename = g_trainerIniPath.empty() ? nullptr : g_trainerIniPath.c_str();
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    StyleTrainer(run.doc.theme);
    hx::load_ui_fonts();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_ctx);

    g_logoSRV = LoadIconTexture(g_device, hInst, 101, &g_logoW, &g_logoH);
    if (!run.doc.image.empty())
        g_gameSRV = LoadTextureFromImageBytes(g_device, run.doc.image.data(),
                                              run.doc.image.size(), &g_gameW, &g_gameH);

    sync_hotkeys(run);
    RegisterHotKey(g_hwnd, HK_TRAINER_FRONT, MOD_CONTROL | MOD_NOREPEAT, VK_INSERT);

    bool running = true;
    while (running) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT && prepare_runner_close()) running = false;
        }
        if (!running) break;

        double now = (double)GetTickCount64() / 1000.0;
        poll_unregistered_hotkeys(run, now);
        maintain_attach(run, now);
        runner_tick_lua(run, now);

        if (g_resizeW && g_resizeH) {
            CleanupRTV();
            g_swap->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeW = g_resizeH = 0;
            CreateRTV();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        draw(run);
        ImGui::Render();

        const ImVec4 bg = hx::theme_of(run.doc.theme).bg;
        const float clear[4] = { bg.x, bg.y, bg.z, 1.0f };
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0);
    }

    for (int i = 0; i < 64; ++i) UnregisterHotKey(g_hwnd, HK_BASE + i);
    UnregisterHotKey(g_hwnd, HK_TRAINER_FRONT);
    if (g_logoSRV) { g_logoSRV->Release(); g_logoSRV = nullptr; }
    if (g_gameSRV) { g_gameSRV->Release(); g_gameSRV = nullptr; }
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, hInst);
    DeleteObject(bgBrush);
    std::string finalCleanup;
    if (!hx::cleanup_runtime(&finalCleanup) && !finalCleanup.empty()) {
        runner_log_cleanup_note(finalCleanup);
    }
    return 0;
}
