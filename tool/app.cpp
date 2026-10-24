// app.cpp — Hexforge native tool (Win32 + Dear ImGui + Direct3D 11).
//
// A real external memory tool: enumerate processes, attach for live memory,
// inject the runtime, browse modules/regions, view & edit memory, and run a
// Cheat-Engine-style first/next scanner. No simulation — every value is read
// from the live target with ReadProcessMemory.

#include "backend.hpp"
#include "ipc.hpp"
#include "trainer.hpp"
#include "autoasm.hpp"

#include <Zydis/Zydis.h>
#include <dbghelp.h>
#include <commdlg.h>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"
#include <d3d11.h>
#include <dxgi.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>
#include <algorithm>
#include <unordered_set>
#include <thread>
#include <atomic>
#include <ctime>

// ── D3D11 plumbing ───────────────────────────────────────────────────────────
static ID3D11Device*            g_device = nullptr;
static ID3D11DeviceContext*     g_ctx = nullptr;
static IDXGISwapChain*          g_swap = nullptr;
static ID3D11RenderTargetView*  g_rtv = nullptr;
static UINT                     g_resizeW = 0, g_resizeH = 0;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// ── logging + crash handling ─────────────────────────────────────────────────
static std::wstring exe_dir() {
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    std::wstring s(p);
    size_t slash = s.find_last_of(L"\\/");
    if (slash != std::wstring::npos) s.resize(slash + 1);
    return s;
}
static FILE* g_logf = nullptr;
static void log_line(const std::string& s) {
    if (!g_logf) return;
    time_t t = time(nullptr);
    struct tm lt;
    localtime_s(&lt, &t);
    fprintf(g_logf, "[%02d:%02d:%02d] %s\n", lt.tm_hour, lt.tm_min, lt.tm_sec, s.c_str());
    fflush(g_logf);
}
static LONG WINAPI crash_filter(EXCEPTION_POINTERS* ep) {
    std::wstring dmp = exe_dir() + L"hexforge-crash.dmp";
    HANDLE hf = CreateFileW(dmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf != INVALID_HANDLE_VALUE) {
        MINIDUMP_EXCEPTION_INFORMATION mei{};
        mei.ThreadId = GetCurrentThreadId();
        mei.ExceptionPointers = ep;
        mei.ClientPointers = FALSE;
        MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), hf, MiniDumpNormal, &mei, nullptr, nullptr);
        CloseHandle(hf);
    }
    if (g_logf) {
        fprintf(g_logf, "*** CRASH: exception 0x%08lX — minidump written to hexforge-crash.dmp\n",
                ep && ep->ExceptionRecord ? ep->ExceptionRecord->ExceptionCode : 0);
        fflush(g_logf);
    }
    MessageBoxW(nullptr, L"Hexforge hit an error and wrote hexforge-crash.dmp + hexforge.log next to the exe.",
                L"Hexforge", MB_OK | MB_ICONERROR);
    return EXCEPTION_EXECUTE_HANDLER;
}
static void install_logging() {
    std::wstring lp = exe_dir() + L"hexforge.log";
    _wfopen_s(&g_logf, lp.c_str(), L"w");
    log_line("Hexforge started");
    SetUnhandledExceptionFilter(crash_filter);
}

static void on_hotkey(WPARAM id);   // toggles a cheat's freeze; defined after app state

static void CreateRTV() {
    ID3D11Texture2D* back = nullptr;
    g_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
    if (back) {
        g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
        back->Release();
    }
}
static void CleanupRTV() {
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
}
static bool CreateDeviceD3D(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    UINT flags = 0;
    D3D_FEATURE_LEVEL fl;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0 };
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                               levels, 2, D3D11_SDK_VERSION, &sd, &g_swap,
                                               &g_device, &fl, &g_ctx);
    if (hr == DXGI_ERROR_UNSUPPORTED)
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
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

static LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    switch (msg) {
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) { g_resizeW = LOWORD(lp); g_resizeH = HIWORD(lp); }
            return 0;
        case WM_HOTKEY:
            on_hotkey(wp);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ── helpers ──────────────────────────────────────────────────────────────────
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
static std::wstring u2w(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}
// Common file dialog; defined further down but needed by several tabs above it.
static std::string pick_file(bool save, const wchar_t* filter, const wchar_t* defExt);

static std::string json_escape(const std::string& in) {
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

// ── application state ────────────────────────────────────────────────────────
using hx::Cheat;   // shared cheat model (see trainer.hpp)

// ── struct dissector model ───────────────────────────────────────────────────
// A dissected object is an explicit list of named, typed fields rather than a
// fixed grid. That is what lets you record what you learned ("+0x14 = ammo")
// and reuse it next session.
struct FieldTypeDef { const char* name; int size; };
static const FieldTypeDef kFieldTypes[] = {
    { "int32",   4 }, { "uint32", 4 }, { "float",  4 },
    { "int64",   8 }, { "double", 8 }, { "pointer", 8 },
    { "int16",   2 }, { "uint16", 2 },
    { "int8",    1 }, { "uint8",  1 }, { "bool",   1 },
    { "vec3",   12 }, { "string", 32 }, { "hex64",  8 },
};
static const int kFieldTypeCount = (int)(sizeof(kFieldTypes) / sizeof(kFieldTypes[0]));

static int field_type_by_name(const char* n) {
    for (int i = 0; i < kFieldTypeCount; ++i)
        if (_stricmp(kFieldTypes[i].name, n) == 0) return i;
    return 0;
}

struct StructField {
    int offset = 0;
    int type = 0;            // index into kFieldTypes
    char name[48] = "";
};

struct App {
    hx::Target target;
    std::vector<hx::ProcEntry> procs;
    char procFilter[128] = "";
    uint32_t selectedPid = 0;
    std::string selectedName;
    std::string attachedName;   // exe name of the currently attached target

    std::vector<hx::ModuleEntry> modules;
    std::vector<hx::RegionEntry> regions;

    int scanType = 2;        // int32
    int scanCompare = 0;     // exact
    int scanKind = 0;        // 0 value, 1 AOB pattern, 2 string
    char scanValue[64] = "";
    char setValue[64] = "";
    char aobText[256] = "";
    char strText[128] = "";
    bool strUtf16 = false;
    bool writableOnly = true;
    std::string scanStatus = "no scan yet";
    bool hasScanned = false;

    // live single-address write (poke) opened from a scanner result
    uintptr_t editAddr = 0;
    char editBuf[64] = "";
    bool wantEditPopup = false;

    // background scan worker
    std::thread scanThread;
    std::atomic<bool> scanning{false};
    std::atomic<bool> scanCancel{false};
    std::atomic<float> scanProgress{0.0f};
    size_t scanPage = 0;         // result paging (500 per page)

    char hexAddr[32] = "";
    uint8_t hexBuf[4096] = {};
    uint8_t hexPrev[4096] = {};
    bool hexRowOk[256] = {};     // readability per 16-byte row
    bool hexHasPrev = false;
    bool hexAuto = false;
    bool hexValid = false;
    int hexBytes = 512;          // bytes shown (multiple of 16)
    int hexSel = -1;             // selected byte offset for editing
    char hexEditByte[8] = "";
    uintptr_t hexBase = 0;       // base address currently shown

    // pointer scanner
    char ptrAddr[32] = "";
    int ptrLevels = 3;
    int64_t ptrMaxOff = 0x1000;
    std::vector<hx::PtrChain> ptrChains;
    std::string ptrStatus = "no pointer scan yet";
    // Background worker: a deep scan on a big game takes 30-60s, which used to
    // freeze the whole window.
    std::thread ptrThread;
    std::atomic<bool> ptrScanning{false};
    std::atomic<bool> ptrCancel{false};
    std::atomic<float> ptrProgress{0.0f};
    std::vector<hx::PtrChain> ptrPending;      // worker output, moved under ptrMtx
    std::mutex ptrMtx;
    std::atomic<bool> ptrDone{false};           // worker publication flag
    int ptrMaxResults = 5000;
    // Resolution is cached, not recomputed every frame: with thousands of chains
    // that would be thousands of ReadProcessMemory calls per frame.
    std::vector<uintptr_t> ptrResolved;
    bool ptrOnlyWorking = false;
    int ptrCheatType = 2;
    uintptr_t ptrScanTarget = 0;

    // disassembler
    char disasmAddr[32] = "";
    std::vector<std::string> disasmLines;
    std::vector<std::pair<uintptr_t, int>> disasmMeta;   // (addr, length) per line
    std::vector<uintptr_t> disasmTarget;                 // branch target per line (0 = none)
    std::vector<std::string> disasmHistory;              // back-navigation stack
    uintptr_t disasmLast = 0;                            // last address disassembled

    // code patches (for revert)
    struct Patch { uintptr_t addr; std::vector<uint8_t> orig; std::string desc; };
    std::vector<Patch> patches;

    // auto assembler (code caves)
    // auto assembler (code caves). 64 KB: a real multi-hook script with pushad
    // blocks and several caves outgrows a few KB quickly. Every use goes through
    // sizeof(), so this is the only place the limit is defined.
    char aaName[64] = "cheat 1";
    char aaCode[65536] =
        "// Auto Assembler - allocate a code cave and redirect game code into it.\n"
        "// Fastest way in: Find Writes -> Disasm -> right-click -> \"Create code cave here\".\n"
        "// That fills this box with a working script for the real instruction.\n"
        "//\n"
        "// Manual example (replace the module/offset and the original bytes):\n"
        "//\n"
        "// [ENABLE]\n"
        "// alloc(newmem, 256, \"game.exe\"+1A2B3C)\n"
        "// label(returnhere)\n"
        "//\n"
        "// newmem:\n"
        "//   mov [rcx+14], 999        // your logic (offsets hex, values decimal)\n"
        "//   db 29 41 40              // the original instruction\n"
        "//   jmp returnhere\n"
        "//\n"
        "// \"game.exe\"+1A2B3C:\n"
        "//   jmp newmem\n"
        "//   nop                      // pad to the original length\n"
        "//\n"
        "// returnhere:\n"
        "// [DISABLE]\n";
    std::vector<hx::ActiveScript> aaActive;
    std::string aaStatus = "no script run yet";
    std::vector<std::string> aaNotes;
    int aaErrLine = 0;
    bool aaErr = false;

    // struct dissector
    char structAddr[32] = "";
    int structRows = 16;             // rows produced by Analyze
    int structStep = 8;              // bytes per analyzed row (4 or 8)
    std::vector<StructField> structFields;
    std::vector<uintptr_t> structBack;   // follow-pointer history
    std::string structClass;             // RTTI class name, when detectable
    std::string structStatus;
    int structEdit = -1;                 // field index being value-edited
    char structEditBuf[64] = "";


    // modules: selected module + its exports
    uintptr_t modSel = 0;
    std::string modSelName;
    std::vector<hx::Target::ExportEntry> modExports;
    char modFilter[64] = "";

    // find-what-writes
    hx::DebugWatch watch;
    char watchAddr[32] = "";
    int watchSize = 4;
    bool watchWrite = true;

    // quick watch list (live, not exported)
    std::vector<Cheat> watches;

    // settings
    int accent = 0;              // 0 violet, 1 teal, 2 amber, 3 crimson
    bool settingsLoaded = false;

    // toast notifications
    struct Toast { std::string text; double expire; };
    std::vector<Toast> toasts;
    void toast(const std::string& s) { toasts.push_back({s, (double)GetTickCount64() / 1000.0 + 3.0}); }

    // runtime (injected engine over IPC)
    hx::RuntimeClient rt;
    char luaCode[4096] =
        "local p = umf.resolve(\"kernel32.dll\", \"GetProcAddress\")\n"
        "umf.log(\"GetProcAddress @ \" .. tostring(p))\n";
    std::string rtOutput;
    int luaSnippet = 0;
    std::unordered_set<uint32_t> runtimePids;

    std::vector<Cheat> cheats;
    char trainerFile[64] = "cheats.hexforge";
    char trainerTitle[64] = "My Trainer";
    char trainerGithub[160] = "";
    char trainerDiscord[160] = "";
    char trainerAuthor[64] = "";
    char trainerVersion[24] = "1.0";
    char trainerImage[300] = "";   // path to a cover image (png/jpg) to embed
    std::string exportStatus;
    bool hotkeysDirty = false;
    bool gotoTrainer = false;   // wizard asks the UI to open the Trainer tab
    const char* pendingTab = nullptr;   // request the tab bar to switch tabs

    // trainer wizard (guided scanner)
    int wizStep = 0;            // 0 pick, 1 first value, 2 narrow/finish
    int wizType = 2;
    char wizName[48] = "Value";
    char wizValue[64] = "";

    std::vector<std::string> log;
    char logFilter[96] = "";

    void addlog(const std::string& s) {
        time_t t = time(nullptr);
        struct tm lt;
        localtime_s(&lt, &t);
        char ts[16];
        snprintf(ts, sizeof(ts), "[%02d:%02d:%02d] ", lt.tm_hour, lt.tm_min, lt.tm_sec);
        log.push_back(std::string(ts) + s);
        log_line(s);
        if (log.size() > 500) log.erase(log.begin(), log.begin() + (log.size() - 500));
    }
    void refreshProcs() {
        procs = hx::list_processes();
        runtimePids.clear();
        for (uint32_t p : hx::runtime_pids()) runtimePids.insert(p);
        std::sort(procs.begin(), procs.end(), [](const hx::ProcEntry& a, const hx::ProcEntry& b) {
            return lower(w2u(a.name)) < lower(w2u(b.name));
        });
    }
};

static hx::ScanType scanTypeOf(int i) { return hx::scan_type_of(i); }
static std::string fmtValueAt(hx::Target& t, uintptr_t addr, hx::ScanType ty) {
    return hx::fmt_value_at(t, addr, ty);
}
static void writeTyped(App& app, uintptr_t addr, hx::ScanType ty, double v) {
    hx::write_typed(app.target, addr, ty, v);
}
// Apply a freeze honoring its freeze mode: locked / no-less-than / no-more-than.
static void apply_freeze(App& app, Cheat& c) {
    hx::apply_value_cheat(app.target, c, true);
}

static void set_cheat_value(App& app, Cheat& c) {
    if (!hx::apply_value_cheat(app.target, c)) {
        app.addlog(std::string("set refused: ") + c.label + " - " + c.rtError);
        app.toast("value write refused - see Log");
        return;
    }
    app.addlog(std::string("set: ") + c.label + " = " + c.value);
}

static App* g_app = nullptr;
static HWND g_hwnd = nullptr;
static const int HK_BASE = 0xB000;

static void sync_hotkeys(App& app) {
    if (!g_hwnd) return;
    for (int i = 0; i < 64; ++i) UnregisterHotKey(g_hwnd, HK_BASE + i);
    for (size_t i = 0; i < app.cheats.size() && i < 64; ++i)
        if (app.cheats[i].hotkey)
            RegisterHotKey(g_hwnd, HK_BASE + (int)i, 0, app.cheats[i].hotkey);
}

static void on_hotkey(WPARAM id) {
    int idx = (int)id - HK_BASE;
    if (!g_app || idx < 0 || idx >= (int)g_app->cheats.size()) return;
    Cheat& c = g_app->cheats[idx];
    if (c.mode == 1 && hx::is_value_cheat(c)) {
        set_cheat_value(*g_app, c);
    } else {             // Toggle: flip the freeze lock
        c.freeze = !c.freeze;
        g_app->addlog(std::string("hotkey toggled: ") + c.label + (c.freeze ? " ON" : " OFF"));
    }
}

static void start_first_scan(App& app, bool unknown) {
    if (app.scanning.load()) return;
    if (app.scanThread.joinable()) app.scanThread.join();
    app.scanCancel = false;
    app.scanProgress = 0.0f;
    app.scanPage = 0;
    app.scanning = true;
    int type = app.scanType;
    double v = strtod(app.scanValue, nullptr);
    bool wo = app.writableOnly;
    app.scanThread = std::thread([&app, unknown, type, v, wo] {
        size_t n = unknown
            ? app.target.first_scan_unknown(scanTypeOf(type), wo, &app.scanCancel, &app.scanProgress)
            : app.target.first_scan(scanTypeOf(type), v, wo, &app.scanCancel, &app.scanProgress);
        app.scanStatus = std::to_string(n) + (app.scanCancel.load() ? " matches (cancelled)" : " matches");
        app.hasScanned = true;
        app.scanning = false;
    });
}

static void start_next_scan(App& app) {
    if (app.scanning.load()) return;
    if (app.scanThread.joinable()) app.scanThread.join();
    app.scanCancel = false;
    app.scanProgress = 0.0f;
    app.scanPage = 0;
    app.scanning = true;
    int cmp = app.scanCompare;
    double v = strtod(app.scanValue, nullptr);
    app.scanThread = std::thread([&app, cmp, v] {
        size_t n = app.target.next_scan((hx::ScanCompare)cmp, v, &app.scanCancel, &app.scanProgress);
        app.scanStatus = std::to_string(n) + (app.scanCancel.load() ? " matches (cancelled)" : " matches");
        app.scanning = false;
    });
}

static void start_aob_scan(App& app) {
    if (app.scanning.load()) return;
    std::vector<uint8_t> pat;
    std::vector<bool> mask;
    if (!hx::parse_aob(app.aobText, pat, mask)) {
        app.scanStatus = "invalid AOB pattern (use hex bytes + ?? wildcards)";
        return;
    }
    if (app.scanThread.joinable()) app.scanThread.join();
    app.scanCancel = false;
    app.scanProgress = 0.0f;
    app.scanPage = 0;
    app.scanning = true;
    bool wo = app.writableOnly;
    app.scanThread = std::thread([&app, pat, mask, wo] {
        size_t n = app.target.aob_scan(pat, mask, wo, &app.scanCancel, &app.scanProgress);
        app.scanStatus = std::to_string(n) + (app.scanCancel.load() ? " matches (cancelled)" : " matches");
        app.hasScanned = true;
        app.scanning = false;
    });
}

static void start_string_scan(App& app) {
    if (app.scanning.load()) return;
    if (!app.strText[0]) { app.scanStatus = "enter text to search"; return; }
    if (app.scanThread.joinable()) app.scanThread.join();
    app.scanCancel = false;
    app.scanProgress = 0.0f;
    app.scanPage = 0;
    app.scanning = true;
    std::string needle = app.strText;
    bool utf16 = app.strUtf16;
    bool wo = app.writableOnly;
    app.scanThread = std::thread([&app, needle, utf16, wo] {
        size_t n = app.target.string_scan(needle, utf16, wo, &app.scanCancel, &app.scanProgress);
        app.scanStatus = std::to_string(n) + (app.scanCancel.load() ? " matches (cancelled)" : " matches");
        app.hasScanned = true;
        app.scanning = false;
    });
}

static void add_cheat_from(App& app, uintptr_t addr, int type) {
    Cheat c;
    c.addr = addr;
    c.type = type;
    std::string cur = app.target.attached() ? fmtValueAt(app.target, addr, scanTypeOf(type)) : "0";
    snprintf(c.value, sizeof(c.value), "%s", cur.c_str());
    snprintf(c.label, sizeof(c.label), "cheat %zu", app.cheats.size() + 1);
    app.cheats.push_back(c);
    app.addlog("added cheat @ " + std::string([&] { char b[20]; snprintf(b, 20, "%llX", (unsigned long long)addr); return std::string(b); }()));
}

static void add_pointer_cheat(App& app, const hx::PtrChain& chain) {
    Cheat c;
    c.kind = 3;
    c.pointer = chain;
    c.type = app.ptrCheatType;
    uintptr_t a = hx::resolve_value_address(app.target, c);
    std::string value = a ? fmtValueAt(app.target, a, scanTypeOf(c.type)) : "??";
    if (!a || value == "??") {
        app.addlog("pointer cheat refused: " + hx::format_pointer_chain(chain));
        app.toast("pointer no longer resolves - Revalidate first");
        return;
    }
    snprintf(c.value, sizeof(c.value), "%s", value.c_str());
    snprintf(c.label, sizeof(c.label), "pointer %zu", app.cheats.size() + 1);
    app.cheats.push_back(std::move(c));
    app.hotkeysDirty = true;
    app.pendingTab = "Trainer";
    app.addlog("added pointer cheat: " + hx::format_pointer_chain(chain));
    app.toast("pointer cheat added to Trainer");
}

// ── UI theme ─────────────────────────────────────────────────────────────────
static ImVec4 accent_color(int a) {
    switch (a) {
        case 1: return ImVec4(0.208f, 0.878f, 0.816f, 1.0f);  // teal
        case 2: return ImVec4(1.0f, 0.70f, 0.26f, 1.0f);      // amber
        case 3: return ImVec4(0.95f, 0.30f, 0.42f, 1.0f);     // crimson
        default: return ImVec4(0.486f, 0.361f, 1.0f, 1.0f);   // violet
    }
}

static void StyleHexforge(int accentIdx = 0) {
    ImGui::StyleColorsDark();
    ImGuiStyle& s = ImGui::GetStyle();
    s.WindowRounding = 8;
    s.FrameRounding = 6;
    s.GrabRounding = 6;
    s.TabRounding = 6;
    s.ChildRounding = 8;
    s.WindowPadding = ImVec2(12, 12);
    s.FramePadding = ImVec2(8, 5);
    s.ItemSpacing = ImVec2(8, 7);
    ImVec4* c = s.Colors;
    const ImVec4 accent = accent_color(accentIdx);
    const ImVec4 accent2(0.208f, 0.878f, 0.816f, 1.0f); // #35E0D0
    c[ImGuiCol_WindowBg] = ImVec4(0.039f, 0.047f, 0.071f, 1.0f);
    c[ImGuiCol_ChildBg] = ImVec4(0.055f, 0.067f, 0.098f, 1.0f);
    c[ImGuiCol_FrameBg] = ImVec4(0.09f, 0.11f, 0.16f, 1.0f);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.13f, 0.16f, 0.23f, 1.0f);
    c[ImGuiCol_TitleBg] = ImVec4(0.05f, 0.06f, 0.09f, 1.0f);
    c[ImGuiCol_TitleBgActive] = ImVec4(0.07f, 0.08f, 0.12f, 1.0f);
    c[ImGuiCol_Header] = ImVec4(accent.x, accent.y, accent.z, 0.28f);
    c[ImGuiCol_HeaderHovered] = ImVec4(accent.x, accent.y, accent.z, 0.45f);
    c[ImGuiCol_HeaderActive] = ImVec4(accent.x, accent.y, accent.z, 0.65f);
    c[ImGuiCol_Button] = ImVec4(0.13f, 0.16f, 0.23f, 1.0f);
    c[ImGuiCol_ButtonHovered] = ImVec4(accent.x, accent.y, accent.z, 0.55f);
    c[ImGuiCol_ButtonActive] = ImVec4(accent.x, accent.y, accent.z, 0.8f);
    c[ImGuiCol_Tab] = ImVec4(0.09f, 0.11f, 0.16f, 1.0f);
    c[ImGuiCol_TabHovered] = ImVec4(accent.x, accent.y, accent.z, 0.6f);
    c[ImGuiCol_TabActive] = ImVec4(accent.x, accent.y, accent.z, 0.75f);
    c[ImGuiCol_CheckMark] = accent2;
    c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_Separator] = ImVec4(1, 1, 1, 0.08f);
    c[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.08f);
}

// ── panels ───────────────────────────────────────────────────────────────────
static void drawTargets(App& app) {
    ImGui::BeginChild("targets", ImVec2(360, 0), true);
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "TARGETS");
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 60);
    if (ImGui::SmallButton("Rescan")) app.refreshProcs();
    ImGui::Separator();

    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "search name or PID", app.procFilter, sizeof(app.procFilter));

    std::string f = lower(app.procFilter);
    ImGui::BeginChild("proclist", ImVec2(0, -84), true);
    for (const auto& p : app.procs) {
        std::string name = w2u(p.name);
        std::string pids = std::to_string(p.pid);
        if (!f.empty() && lower(name).find(f) == std::string::npos && pids.find(f) == std::string::npos)
            continue;
        bool hasRuntime = app.runtimePids.count(p.pid) != 0;
        char label[192];
        snprintf(label, sizeof(label), "%-24s %-7u%s", name.c_str(), p.pid,
                 hasRuntime ? "  [runtime]" : "");
        if (hasRuntime)
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.24f, 0.86f, 0.52f, 1.0f));
        if (ImGui::Selectable(label, app.selectedPid == p.pid)) {
            app.selectedPid = p.pid;
            app.selectedName = name;
        }
        if (hasRuntime) ImGui::PopStyleColor();
    }
    ImGui::EndChild();

    ImGui::Separator();
    ImGui::Text("Selected: %s", app.selectedPid ? app.selectedName.c_str() : "(none)");
    bool has = app.selectedPid != 0;
    if (!has) ImGui::BeginDisabled();
    ImGui::BeginDisabled(app.scanning.load() || app.ptrScanning.load());
    if (ImGui::Button("Attach", ImVec2(110, 0))) {
        std::string err;
        bool ownedCode = !app.aaActive.empty() || !app.patches.empty();
        for (const auto& c : app.cheats) if (hx::is_code_cheat(c) && c.rtApplied) ownedCode = true;
        if (app.target.alive() && (app.target.pid() == app.selectedPid || ownedCode || app.watch.running())) {
            app.addlog(app.target.pid() == app.selectedPid ? "already attached to this process" :
                       "disable active code patches and stop Find Writes before switching processes");
        } else if (app.target.attach(app.selectedPid, err)) {
            app.addlog("attached to pid " + std::to_string(app.selectedPid) + " (" + app.selectedName + ")");
            app.attachedName = app.selectedName;
            app.modules = app.target.modules();
            app.regions = app.target.regions();
            // Any code patch from a previous process is gone with it: drop the
            // stale undo state so ticked cheats re-arm against this process.
            hx::reset_code_cheat_state(app.cheats);
            app.aaActive.clear();
            app.patches.clear();
        } else {
            app.addlog("attach failed: " + err);
        }
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Inject runtime", ImVec2(150, 0))) {
        std::string err;
        if (hx::inject_dll(app.selectedPid, hx::runtime_dll_path(), err))
            app.addlog("injected umf_runtime.dll into pid " + std::to_string(app.selectedPid));
        else
            app.addlog("inject failed: " + err);
    }
    if (!has) ImGui::EndDisabled();
    ImGui::EndChild();
}

static void drawScanner(App& app) {
    const char* types[] = { "int8", "int16", "int32", "int64", "float", "double" };
    const char* cmps[] = { "exact", "changed", "unchanged", "increased", "decreased" };
    bool attached = app.target.attached();
    bool scanning = app.scanning.load();

    ImGui::TextDisabled("1) type + number -> First Scan.  2) change it in-game -> pick increased/decreased -> Next Scan.  3) repeat. Right-click a result for options.");
    ImGui::Separator();

    const char* kinds[] = { "Value", "AOB pattern", "Text string" };
    ImGui::SetNextItemWidth(130);
    ImGui::Combo("search", &app.scanKind, kinds, 3);
    ImGui::SameLine();
    ImGui::Checkbox("writable only", &app.writableOnly);

    if (app.scanKind == 0) {
        // ── classic value scan ──
        ImGui::SetNextItemWidth(120);
        ImGui::Combo("type", &app.scanType, types, 6);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160);
        ImGui::InputText("value", app.scanValue, sizeof(app.scanValue));

        if (!attached || scanning) ImGui::BeginDisabled();
        if (ImGui::Button("First Scan", ImVec2(110, 0))) {
            start_first_scan(app, false);
            app.addlog("first scan started (" + std::string(types[app.scanType]) + " = " + app.scanValue + ")");
        }
        ImGui::SameLine();
        if (ImGui::Button("First Scan (unknown)", ImVec2(160, 0))) {
            start_first_scan(app, true);
            app.addlog("unknown-value first scan started");
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120);
        ImGui::Combo("##cmp", &app.scanCompare, cmps, 5);
        ImGui::SameLine();
        if (ImGui::Button("Next Scan", ImVec2(110, 0))) {
            start_next_scan(app);
            app.addlog("next scan (" + std::string(cmps[app.scanCompare]) + ")");
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset")) {
            app.target.clear_scan();
            app.scanStatus = "cleared";
            app.hasScanned = false;
        }
        if (!attached || scanning) ImGui::EndDisabled();
    } else if (app.scanKind == 1) {
        // ── AOB / byte-pattern scan ──
        ImGui::SetNextItemWidth(-120);
        ImGui::InputTextWithHint("pattern", "48 8B ?? C3 90  (hex bytes, ?? = wildcard)", app.aobText, sizeof(app.aobText));
        if (!attached || scanning) ImGui::BeginDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Scan AOB", ImVec2(100, 0))) start_aob_scan(app);
        ImGui::SameLine();
        if (ImGui::Button("Reset##aob")) { app.target.clear_scan(); app.scanStatus = "cleared"; }
        if (!attached || scanning) ImGui::EndDisabled();
        ImGui::TextDisabled("Finds a byte signature. Survives game restarts/updates better than a raw address; great for Lua AOB cheats.");
    } else {
        // ── text / string scan ──
        ImGui::SetNextItemWidth(-200);
        ImGui::InputTextWithHint("text", "text to find in memory", app.strText, sizeof(app.strText));
        ImGui::SameLine();
        ImGui::Checkbox("UTF-16", &app.strUtf16);
        if (!attached || scanning) ImGui::BeginDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Scan text", ImVec2(100, 0))) start_string_scan(app);
        ImGui::SameLine();
        if (ImGui::Button("Reset##str")) { app.target.clear_scan(); app.scanStatus = "cleared"; }
        if (!attached || scanning) ImGui::EndDisabled();
        ImGui::TextDisabled("ASCII by default; tick UTF-16 for wide strings (most Windows apps/games).");
    }

    ImGui::Separator();

    if (scanning) {
        ImGui::Text("Scanning... (window stays responsive)");
        ImGui::ProgressBar(app.scanProgress.load(), ImVec2(-1, 0));
        if (ImGui::Button("Cancel scan")) app.scanCancel = true;
        return;   // don't touch results while the worker owns them
    }

    ImGui::Text("Results: %s", app.scanStatus.c_str());

    ImGui::SetNextItemWidth(160);
    ImGui::InputText("new value", app.setValue, sizeof(app.setValue));
    ImGui::SameLine();
    size_t resultCount = app.target.result_count();
    bool noResults = resultCount == 0;
    if (!attached || noResults) ImGui::BeginDisabled();
    if (ImGui::Button("Apply to all results")) {
        double v = strtod(app.setValue, nullptr);
        auto all = app.target.results_snapshot(100000);
        for (uintptr_t a : all)
            writeTyped(app, a, scanTypeOf(app.scanType), v);
        app.addlog("wrote value to " + std::to_string(all.size()) + " addresses");
    }
    if (!attached || noResults) ImGui::EndDisabled();
    ImGui::TextDisabled("Writes go straight into the game (no trainer needed): a row's [Set] pokes the 'new value' into that one address; right-click -> Edit value to type a value; [Apply to all] writes every result.");

    ImGui::BeginChild("results", ImVec2(0, 0), true);
    // Paging: a scan can return millions of hits. Showing only the first 500
    // silently hid the rest, which looked like the scanner had lost results.
    const size_t kPageSize = 500;
    size_t total = app.target.result_count();
    size_t pages = total ? (total + kPageSize - 1) / kPageSize : 1;
    if (app.scanPage >= pages) app.scanPage = pages - 1;
    if (total > kPageSize) {
        if (ImGui::SmallButton("<< first")) app.scanPage = 0;
        ImGui::SameLine();
        if (ImGui::SmallButton("< prev") && app.scanPage > 0) app.scanPage--;
        ImGui::SameLine();
        ImGui::Text("page %zu / %zu", app.scanPage + 1, pages);
        ImGui::SameLine();
        if (ImGui::SmallButton("next >") && app.scanPage + 1 < pages) app.scanPage++;
        ImGui::SameLine();
        if (ImGui::SmallButton("last >>")) app.scanPage = pages - 1;
        ImGui::SameLine();
        ImGui::TextDisabled("(%zu results, %zu per page)", total, kPageSize);
        ImGui::Separator();
    }
    if (ImGui::BeginTable("res", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Address");
        ImGui::TableSetupColumn("Value (live)");
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 130);
        ImGui::TableHeadersRow();
        // Iterate a private copy: the worker thread may rewrite the live
        // result set at any time, so never hold a reference into it.
        std::vector<uintptr_t> res = app.target.results_page(app.scanPage * kPageSize, kPageSize);
        size_t shown = res.size();
        for (size_t i = 0; i < shown; ++i) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            char a[32];
            snprintf(a, sizeof(a), "%016llX", (unsigned long long)res[i]);
            if (ImGui::Selectable(a, false, ImGuiSelectableFlags_SpanAllColumns)) {
                snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)res[i]);
                snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)res[i]);
                snprintf(app.ptrAddr, sizeof(app.ptrAddr), "%llX", (unsigned long long)res[i]);
            }
            if (ImGui::BeginPopupContextItem()) {
                if (ImGui::MenuItem("Add to Trainer")) add_cheat_from(app, res[i], app.scanType);
                if (ImGui::MenuItem("Add to Watch")) {
                    Cheat w;
                    w.addr = res[i];
                    w.type = app.scanType;
                    snprintf(w.label, sizeof(w.label), "watch %zu", app.watches.size() + 1);
                    app.watches.push_back(w);
                }
                if (ImGui::MenuItem("Edit value (write live)")) {
                    app.editAddr = res[i];
                    snprintf(app.editBuf, sizeof(app.editBuf), "%s",
                             fmtValueAt(app.target, res[i], scanTypeOf(app.scanType)).c_str());
                    app.wantEditPopup = true;
                }
                if (ImGui::MenuItem("Browse in Hex")) { snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)res[i]); app.pendingTab = "Hex"; }
                if (ImGui::MenuItem("Disassemble")) { snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)res[i]); app.pendingTab = "Disasm"; }
                if (ImGui::MenuItem("Pointer scan")) { snprintf(app.ptrAddr, sizeof(app.ptrAddr), "%llX", (unsigned long long)res[i]); app.pendingTab = "Pointer Scan"; }
                if (ImGui::MenuItem("Copy address")) ImGui::SetClipboardText(a);
                ImGui::EndPopup();
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(fmtValueAt(app.target, res[i], scanTypeOf(app.scanType)).c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::PushID((int)(app.scanPage * kPageSize + i));
            if (ImGui::SmallButton("Set")) {
                writeTyped(app, res[i], scanTypeOf(app.scanType), strtod(app.setValue, nullptr));
                app.addlog("set " + std::string(a) + " = " + app.setValue);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("+cheat")) add_cheat_from(app, res[i], app.scanType);
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (resultCount > shown)
            ImGui::TextDisabled("... %zu more (showing first %zu). Narrow further with Next Scan.", resultCount - shown, shown);
    }
    ImGui::EndChild();

    // Live single-address poke (right-click a result -> Edit value). This writes
    // straight into the running game so you can test a value with no trainer.
    if (app.wantEditPopup) { ImGui::OpenPopup("poke_value"); app.wantEditPopup = false; }
    if (ImGui::BeginPopup("poke_value")) {
        ImGui::Text("Write live to %016llX", (unsigned long long)app.editAddr);
        ImGui::SetNextItemWidth(180);
        bool enter = ImGui::InputText("value", app.editBuf, sizeof(app.editBuf),
                                      ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::Button("Write") || enter) {
            writeTyped(app, app.editAddr, scanTypeOf(app.scanType), strtod(app.editBuf, nullptr));
            char ab[20];
            snprintf(ab, sizeof(ab), "%llX", (unsigned long long)app.editAddr);
            app.addlog("wrote live " + std::string(ab) + " = " + app.editBuf);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Close")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// Interpret the bytes at an address as every common type at once. This is the
// fastest way to tell a stable value (health/ammo) from one that updates every
// frame (position, timers, RNG): watch which row stops changing when you act.
static void drawDataInspector(uintptr_t base, const uint8_t* b) {
    if (ImGui::BeginTable("inspect", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
        ImGui::TableSetupColumn("int8");
        ImGui::TableSetupColumn("int16");
        ImGui::TableSetupColumn("int32");
        ImGui::TableSetupColumn("int64");
        ImGui::TableHeadersRow();
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); ImGui::Text("%d", *(int8_t*)b);
        ImGui::TableSetColumnIndex(1); ImGui::Text("%d", *(int16_t*)b);
        ImGui::TableSetColumnIndex(2); ImGui::Text("%d", *(int32_t*)b);
        ImGui::TableSetColumnIndex(3); ImGui::Text("%lld", (long long)*(int64_t*)b);
        ImGui::EndTable();
    }
    ImGui::Text("uint32 %u    float %.4f    double %.6f    ptr %016llX",
                *(uint32_t*)b, *(float*)b, *(double*)b, (unsigned long long)*(uintptr_t*)b);
    (void)base;
}

static void drawHex(App& app) {
    bool attached = app.target.attached();
    ImGui::SetNextItemWidth(200);
    ImGui::InputText("##addr", app.hexAddr, sizeof(app.hexAddr));
    ImGui::SameLine();
    uintptr_t base = (uintptr_t)strtoull(app.hexAddr, nullptr, 16);
    auto set_base = [&](uintptr_t b) { snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)b); app.hexHasPrev = false; };
    if (!attached) ImGui::BeginDisabled();
    if (ImGui::Button("Go")) app.hexHasPrev = false;
    ImGui::SameLine();
    ImGui::Checkbox("Live", &app.hexAuto);
    ImGui::SameLine();
    const char* sizes[] = { "256 B", "512 B", "1 KB", "2 KB", "4 KB" };
    int si = app.hexBytes <= 256 ? 0 : app.hexBytes <= 512 ? 1 : app.hexBytes <= 1024 ? 2 : app.hexBytes <= 2048 ? 3 : 4;
    ImGui::SetNextItemWidth(80);
    if (ImGui::Combo("##size", &si, sizes, 5)) {
        static const int szv[5] = { 256, 512, 1024, 2048, 4096 };
        app.hexBytes = szv[si];
    }
    ImGui::SameLine();
    if (ImGui::ArrowButton("##pgup", ImGuiDir_Up)) set_base(base >= (uintptr_t)app.hexBytes ? base - app.hexBytes : 0);
    ImGui::SameLine();
    if (ImGui::ArrowButton("##pgdn", ImGuiDir_Down)) set_base(base + app.hexBytes);
    if (!attached) ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("wheel/arrows page; Live flashes changed bytes red");

    int rows = app.hexBytes / 16;
    if (rows > 256) rows = 256;

    // Robust per-row read: a row that straddles an unmapped page just shows '??'
    // instead of failing the whole view (so paging past region ends is safe).
    app.hexValid = false;
    if (attached && base) {
        if (app.hexHasPrev) memcpy(app.hexPrev, app.hexBuf, sizeof(app.hexBuf));
        for (int r = 0; r < rows; ++r) {
            bool ok = app.target.read(base + r * 16, app.hexBuf + r * 16, 16);
            app.hexRowOk[r] = ok;
            if (!ok) memset(app.hexBuf + r * 16, 0, 16);
            if (ok) app.hexValid = true;
        }
        app.hexHasPrev = true;
    }

    ImGui::Separator();
    if (app.hexValid) {
        drawDataInspector(base, app.hexBuf);
        if (app.hexSel >= 0 && app.hexSel < app.hexBytes) {
            ImGui::SetNextItemWidth(60);
            ImGui::InputText("##edb", app.hexEditByte, sizeof(app.hexEditByte), ImGuiInputTextFlags_CharsHexadecimal);
            ImGui::SameLine();
            if (ImGui::Button("Write byte")) {
                uint8_t v = (uint8_t)strtoul(app.hexEditByte, nullptr, 16);
                if (app.target.write(base + app.hexSel, &v, 1)) { app.hexBuf[app.hexSel] = v; app.toast("byte written"); }
            }
            ImGui::SameLine();
            ImGui::TextDisabled("editing +%X (%016llX)", app.hexSel, (unsigned long long)(base + app.hexSel));
        } else {
            ImGui::TextDisabled("Click any byte below to edit it.");
        }
        ImGui::Separator();
    }

    ImGui::BeginChild("hexdump", ImVec2(0, 0), true);
    // Mouse wheel pages through memory when hovering the dump.
    if (attached && ImGui::IsWindowHovered()) {
        float w = ImGui::GetIO().MouseWheel;
        if (w != 0) {
            int delta = (int)(-w) * 16 * 3;   // 3 rows per notch
            uintptr_t nb = (delta < 0 && base < (uintptr_t)(-delta)) ? 0 : base + delta;
            set_base(nb);
        }
    }
    if (app.hexValid) {
        const ImVec4 white(0.85f, 0.86f, 0.9f, 1.0f);
        const ImVec4 red(1.0f, 0.33f, 0.33f, 1.0f);
        const ImVec4 dim(0.5f, 0.52f, 0.58f, 1.0f);
        for (int row = 0; row < rows; ++row) {
            int off = row * 16;
            ImGui::TextColored(dim, "%016llX ", (unsigned long long)(base + off));
            if (!app.hexRowOk[row]) {
                ImGui::SameLine(0, 6);
                ImGui::TextColored(dim, "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ??   (unmapped)");
                continue;
            }
            for (int i = 0; i < 16; ++i) {
                ImGui::SameLine(0, 6);
                int idx = off + i;
                uint8_t byte = app.hexBuf[idx];
                bool changed = app.hexHasPrev && byte != app.hexPrev[idx];
                char bb[4];
                snprintf(bb, sizeof(bb), "%02X", byte);
                ImGui::PushID(idx);
                ImGui::PushStyleColor(ImGuiCol_Text, changed ? red : white);
                if (ImGui::Selectable(bb, app.hexSel == idx, 0, ImVec2(19, 0))) {
                    app.hexSel = idx;
                    snprintf(app.hexEditByte, sizeof(app.hexEditByte), "%02X", byte);
                }
                ImGui::PopStyleColor();
                ImGui::PopID();
            }
            ImGui::SameLine(0, 12);
            char ascii[17];
            for (int i = 0; i < 16; ++i) {
                uint8_t ch = app.hexBuf[off + i];
                ascii[i] = (ch >= 32 && ch < 127) ? (char)ch : '.';
            }
            ascii[16] = 0;
            ImGui::TextColored(dim, "%s", ascii);
        }
    } else {
        ImGui::TextDisabled("Enter an address and press Go (attach a target first). Tip: click a Scanner result to fill this. Find bytes/strings on the Scanner tab (AOB / Text).");
    }
    ImGui::EndChild();
}

static void drawMemoryMap(App& app) {
    static bool writableOnly = false;
    if (ImGui::Button("Refresh")) app.regions = app.target.regions();
    ImGui::SameLine();
    ImGui::Checkbox("writable only", &writableOnly);
    ImGui::SameLine();
    ImGui::TextDisabled("%zu regions", app.regions.size());
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.3f, 0.66f, 1.0f, 1), "  exec");
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1), "write");
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.85f, 0.86f, 0.9f, 1), "read");
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(1.0f, 0.33f, 0.33f, 1), "guard/none");
    ImGui::BeginChild("regions", ImVec2(0, 0), true);
    if (ImGui::BeginTable("rgn", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Base");
        ImGui::TableSetupColumn("Size");
        ImGui::TableSetupColumn("Prot");
        ImGui::TableSetupColumn("Type");
        ImGui::TableHeadersRow();
        for (const auto& r : app.regions) {
            uint32_t b = r.protect & 0xFF;
            bool guard = (r.protect & PAGE_GUARD) || b == PAGE_NOACCESS;
            bool exec = b == PAGE_EXECUTE || b == PAGE_EXECUTE_READ ||
                        b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
            bool writ = b == PAGE_READWRITE || b == PAGE_WRITECOPY ||
                        b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
            if (writableOnly && !writ) continue;
            ImVec4 col = guard ? ImVec4(1.0f, 0.33f, 0.33f, 1)
                       : exec  ? ImVec4(0.3f, 0.66f, 1.0f, 1)
                       : writ  ? ImVec4(0.24f, 0.86f, 0.52f, 1)
                               : ImVec4(0.85f, 0.86f, 0.9f, 1);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            char a[32];
            snprintf(a, sizeof(a), "%016llX", (unsigned long long)r.base);
            if (ImGui::Selectable(a, false, ImGuiSelectableFlags_SpanAllColumns))
                { snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)r.base); app.pendingTab = "Hex"; }
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%llu KB", (unsigned long long)(r.size / 1024));
            ImGui::TableSetColumnIndex(2);
            ImGui::TextColored(col, "%s", hx::protect_name(r.protect));
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%s", r.type == MEM_IMAGE ? "image" : r.type == MEM_MAPPED ? "mapped" : "private");
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

static void drawModules(App& app) {
    if (ImGui::Button("Refresh")) app.modules = app.target.modules();
    ImGui::SameLine();
    ImGui::TextDisabled("%zu modules - click one to list its exported functions", app.modules.size());

    ImGui::BeginChild("mods", ImVec2(0, 220), true);
    if (ImGui::BeginTable("mod", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Module");
        ImGui::TableSetupColumn("Base");
        ImGui::TableSetupColumn("Size");
        ImGui::TableHeadersRow();
        for (const auto& m : app.modules) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushID((int)m.base);
            if (ImGui::Selectable(w2u(m.name).c_str(), app.modSel == m.base, ImGuiSelectableFlags_SpanAllColumns)) {
                app.modSel = m.base;
                app.modSelName = w2u(m.name);
                app.modExports = app.target.module_exports(m.base);
                app.addlog("module " + app.modSelName + ": " + std::to_string(app.modExports.size()) + " exports");
            }
            ImGui::PopID();
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%016llX", (unsigned long long)m.base);
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%llu KB", (unsigned long long)(m.size / 1024));
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();

    if (!app.modSel) { ImGui::TextDisabled("No module selected."); return; }
    ImGui::Text("Exports of %s (%zu)", app.modSelName.c_str(), app.modExports.size());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(200);
    ImGui::InputTextWithHint("##expf", "filter functions", app.modFilter, sizeof(app.modFilter));
    if (app.modExports.empty())
        ImGui::TextDisabled("No name exports (or headers unreadable).");
    ImGui::BeginChild("exports", ImVec2(0, 0), true);
    if (ImGui::BeginTable("exp", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Function");
        ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 130);
        ImGui::TableHeadersRow();
        std::string f = lower(app.modFilter);
        int shown = 0;
        for (size_t i = 0; i < app.modExports.size() && shown < 2000; ++i) {
            const auto& e = app.modExports[i];
            if (!f.empty() && lower(e.name).find(f) == std::string::npos) continue;
            ++shown;
            ImGui::TableNextRow();
            ImGui::PushID((int)i);
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(e.name.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%016llX", (unsigned long long)e.addr);
            ImGui::TableSetColumnIndex(2);
            if (ImGui::SmallButton("Disasm")) { snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)e.addr); app.pendingTab = "Disasm"; }
            ImGui::SameLine();
            if (ImGui::SmallButton("Hex")) { snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)e.addr); app.pendingTab = "Hex"; }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

// Re-resolve every chain once and cache the result. Called after a scan, after
// loading a .ptrmap, and from the Revalidate button. Doing this per frame would
// mean thousands of ReadProcessMemory calls per frame once a scan returns
// thousands of chains.
static void ptr_revalidate(App& app) {
    app.ptrResolved.assign(app.ptrChains.size(), 0);
    if (!app.target.attached()) return;
    size_t ok = 0;
    for (size_t i = 0; i < app.ptrChains.size(); ++i) {
        app.ptrResolved[i] = app.target.resolve_chain(app.ptrChains[i]);
        if (app.ptrResolved[i]) ok++;
    }
    app.ptrStatus = std::to_string(app.ptrChains.size()) + " chains, " +
                    std::to_string(ok) + " resolve now";
}

static void start_pointer_scan(App& app) {
    if (app.ptrScanning.load()) return;
    uintptr_t t = (uintptr_t)strtoull(app.ptrAddr, nullptr, 16);
    if (!t) { app.ptrStatus = "enter a target address first"; return; }
    if (app.ptrThread.joinable()) app.ptrThread.join();
    app.ptrCancel = false;
    app.ptrProgress = 0.0f;
    app.ptrScanning = true;
    app.ptrDone = false;
    app.ptrScanTarget = t;
    int levels = app.ptrLevels;
    int64_t maxoff = app.ptrMaxOff;
    int cap = app.ptrMaxResults;
    app.ptrThread = std::thread([&app, t, levels, maxoff, cap] {
        auto chains = app.target.pointer_scan(t, levels, maxoff, cap, &app.ptrCancel, &app.ptrProgress);
        {
            std::lock_guard<std::mutex> lk(app.ptrMtx);
            app.ptrPending = std::move(chains);
            app.ptrDone = true;
        }
        app.ptrScanning = false;
    });
}

// .ptrmap text format: one chain per line, module|moduleOffset|off,off,...
static bool save_ptrmap(const App& app, const std::string& path) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) return false;
    fprintf(f, "HEXPTR1\n#TARGET=%llX\n", (unsigned long long)app.ptrScanTarget);
    for (const auto& c : app.ptrChains) {
        fprintf(f, "%s|%llX|", w2u(c.module).c_str(), (unsigned long long)c.module_offset);
        for (size_t k = 0; k < c.offsets.size(); ++k)
            fprintf(f, "%s%llX", k ? "," : "", (unsigned long long)c.offsets[k]);
        fprintf(f, "\n");
    }
    fclose(f);
    return true;
}

static bool load_ptrmap(App& app, const std::string& path) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
    std::vector<hx::PtrChain> out;
    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (s.empty() || s == "HEXPTR1") continue;
        if (s[0] == '#') {
            if (s.rfind("#TARGET=", 0) == 0) {
                app.ptrScanTarget = (uintptr_t)strtoull(s.c_str() + 8, nullptr, 16);
                snprintf(app.ptrAddr, sizeof(app.ptrAddr), "%llX",
                         (unsigned long long)app.ptrScanTarget);
            }
            continue;
        }
        size_t p1 = s.find('|');
        if (p1 == std::string::npos) continue;
        size_t p2 = s.find('|', p1 + 1);
        if (p2 == std::string::npos) continue;
        hx::PtrChain c;
        c.module = u2w(s.substr(0, p1));
        c.module_offset = (size_t)strtoull(s.substr(p1 + 1, p2 - p1 - 1).c_str(), nullptr, 16);
        std::string offs = s.substr(p2 + 1);
        size_t start = 0;
        while (start <= offs.size()) {
            size_t comma = offs.find(',', start);
            std::string tok = offs.substr(start, comma == std::string::npos ? std::string::npos : comma - start);
            if (!tok.empty()) c.offsets.push_back((int64_t)strtoull(tok.c_str(), nullptr, 16));
            if (comma == std::string::npos) break;
            start = comma + 1;
        }
        if (!c.offsets.empty()) out.push_back(std::move(c));
    }
    fclose(f);
    app.ptrChains = std::move(out);
    ptr_revalidate(app);
    return true;
}

static void drawPointerScan(App& app) {
    bool attached = app.target.attached();
    bool scanning = app.ptrScanning.load();

    // collect the worker's output once it finishes
    if (app.ptrDone) {
        std::lock_guard<std::mutex> lk(app.ptrMtx);
        if (app.ptrDone) {
            app.ptrChains = std::move(app.ptrPending);
            app.ptrPending.clear();
            app.ptrDone = false;
            ptr_revalidate(app);
            if (app.ptrCancel.load()) app.ptrStatus += " (cancelled)";
            app.addlog("pointer scan from " + std::string(app.ptrAddr) + ": " + app.ptrStatus);
        }
    }

    ImGui::TextWrapped("Finds a stable module+offset path to an address so a cheat survives restarts. "
                       "Fill the target (click a Scanner result -> Pointer scan), pick a preset, Scan.");
    // Presets
    ImGui::TextUnformatted("Preset:");
    ImGui::SameLine();
    if (ImGui::SmallButton("Quick (d2, 0x400)")) { app.ptrLevels = 2; app.ptrMaxOff = 0x400; }
    ImGui::SameLine();
    if (ImGui::SmallButton("Normal (d4, 0x1000)")) { app.ptrLevels = 4; app.ptrMaxOff = 0x1000; }
    ImGui::SameLine();
    if (ImGui::SmallButton("Deep (d5, 0x2000)")) { app.ptrLevels = 5; app.ptrMaxOff = 0x2000; }
    ImGui::Separator();

    ImGui::SetNextItemWidth(180);
    ImGui::InputTextWithHint("##paddr", "target address (hex)", app.ptrAddr, sizeof(app.ptrAddr));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90);
    ImGui::SliderInt("depth", &app.ptrLevels, 1, 6);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(140);
    int maxoff = (int)app.ptrMaxOff;
    if (ImGui::SliderInt("max offset", &maxoff, 0, 0x4000)) app.ptrMaxOff = maxoff;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    ImGui::DragInt("max results", &app.ptrMaxResults, 10.0f, 50, 50000);

    if (!attached || scanning) ImGui::BeginDisabled();
    if (ImGui::Button("Scan", ImVec2(90, 0))) start_pointer_scan(app);
    if (!attached || scanning) ImGui::EndDisabled();
    ImGui::SameLine();
    if (!attached || scanning || app.ptrChains.empty()) ImGui::BeginDisabled();
    if (ImGui::Button("Revalidate")) {
        ptr_revalidate(app);
        app.addlog("pointer map revalidated: " + app.ptrStatus);
    }
    if (!attached || scanning || app.ptrChains.empty()) ImGui::EndDisabled();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Re-resolve every path now. Do this after a game restart:\n"
                          "paths that still go green are the stable ones worth keeping.");
    ImGui::SameLine();
    if (app.ptrChains.empty()) ImGui::BeginDisabled();
    if (ImGui::Button("Save map")) {
        std::string p = pick_file(true, L"Hexforge pointer map\0*.ptrmap\0All files\0*.*\0", L"ptrmap");
        if (!p.empty() && save_ptrmap(app, p)) app.addlog("saved pointer map: " + p);
    }
    if (app.ptrChains.empty()) ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Load map")) {
        std::string p = pick_file(false, L"Hexforge pointer map\0*.ptrmap\0All files\0*.*\0", L"ptrmap");
        if (!p.empty()) {
            if (load_ptrmap(app, p)) app.addlog("loaded pointer map: " + p + " - " + app.ptrStatus);
            else app.addlog("could not load pointer map: " + p);
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Pointer maps are the cross-session workflow:\n"
                          "scan -> Save map -> restart the game -> Load map -> Revalidate.\n"
                          "Whatever still resolves is a genuinely static path.");
    ImGui::SameLine();
    ImGui::Checkbox("only working", &app.ptrOnlyWorking);
    const char* valueTypes[] = { "int8", "int16", "int32", "int64", "float", "double" };
    ImGui::SetNextItemWidth(110);
    ImGui::Combo("cheat type", &app.ptrCheatType, valueTypes, 6);

    if (scanning) {
        ImGui::Separator();
        ImGui::Text("Scanning for pointer paths... (window stays responsive)");
        ImGui::ProgressBar(app.ptrProgress.load(), ImVec2(-1, 0));
        if (ImGui::Button("Cancel")) app.ptrCancel = true;
        return;
    }
    ImGui::TextDisabled("%s", app.ptrStatus.c_str());

    ImGui::Separator();
    ImGui::BeginChild("chains", ImVec2(0, 0), true);
    if (ImGui::BeginTable("chain", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Module");
        ImGui::TableSetupColumn("offset", ImGuiTableColumnFlags_WidthFixed, 90);
        ImGui::TableSetupColumn("chain -> target");
        ImGui::TableSetupColumn("resolves", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 100);
        ImGui::TableHeadersRow();

        // Build the visible index list first so the clipper can skip rows: a
        // 5000-chain map must not cost 5000 rows of work per frame.
        static std::vector<int> rows;
        rows.clear();
        rows.reserve(app.ptrChains.size());
        for (size_t i = 0; i < app.ptrChains.size(); ++i) {
            bool ok = (i < app.ptrResolved.size()) && app.ptrResolved[i] != 0;
            if (!app.ptrOnlyWorking || ok) rows.push_back((int)i);
        }

        ImGuiListClipper clip;
        clip.Begin((int)rows.size());
        while (clip.Step()) {
            for (int vi = clip.DisplayStart; vi < clip.DisplayEnd; ++vi) {
                int i = rows[vi];
                const auto& c = app.ptrChains[i];
                ImGui::TableNextRow();
                ImGui::PushID(7000 + i);
                ImGui::TableSetColumnIndex(0);
                ImGui::TextUnformatted(w2u(c.module).c_str());
                ImGui::TableSetColumnIndex(1);
                ImGui::Text("%llX", (unsigned long long)c.module_offset);
                ImGui::TableSetColumnIndex(2);
                std::string s = "base";
                for (auto off : c.offsets) {
                    char b[32];
                    snprintf(b, sizeof(b), " + 0x%llX", (unsigned long long)off);
                    s += b;
                }
                ImGui::TextUnformatted(s.c_str());
                ImGui::TableSetColumnIndex(3);
                uintptr_t resolved = (i < (int)app.ptrResolved.size()) ? app.ptrResolved[i] : 0;
                if (resolved) {
                    if (ImGui::SmallButton("Hex")) {
                        snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)resolved);
                        app.pendingTab = "Hex";
                    }
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1), "%llX", (unsigned long long)resolved);
                } else {
                    ImGui::TextColored(ImVec4(1, 0.4f, 0.4f, 1), "broken");
                }
                ImGui::TableSetColumnIndex(4);
                ImGui::BeginDisabled(!attached || !resolved);
                if (ImGui::SmallButton("Add to Trainer")) add_pointer_cheat(app, c);
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Save this path as a value cheat, not this session's address.\n"
                                      "The tool and exported trainer re-resolve it before every write.");
                ImGui::PopID();
            }
        }
        clip.End();
        ImGui::EndTable();
    }
    if (app.ptrChains.empty())
        ImGui::TextDisabled("No chains yet. Attach, scan for a value, click a result to fill the address, then Scan.");
    ImGui::EndChild();
}

// Write a patch, saving original bytes for one-click revert.
static void apply_patch(App& app, uintptr_t addr, const std::vector<uint8_t>& bytes, const std::string& desc) {
    std::vector<hx::ActiveScript> busy = hx::armed_code_patches(app.cheats);
    busy.insert(busy.end(), app.aaActive.begin(), app.aaActive.end());
    hx::ActiveScript dis;
    dis.name = "Disasm patch list";
    for (const auto& p : app.patches) dis.restore.push_back({p.addr, p.orig});
    busy.push_back(std::move(dis));
    std::string conflict = hx::patch_conflict(addr, bytes.size(), busy);
    if (!conflict.empty()) { app.addlog("patch refused: " + conflict); return; }
    std::vector<uint8_t> orig(bytes.size());
    if (!app.target.read(addr, orig.data(), orig.size())) { app.addlog("patch: read failed"); return; }
    app.patches.push_back({addr, orig, desc});
    if (!app.target.write(addr, bytes.data(), bytes.size())) {
        if (app.target.write(addr, orig.data(), orig.size())) app.patches.pop_back();
        app.addlog("patch: write failed; any incomplete rollback remains in the patch list");
        return;
    }
    app.toast(desc);
    app.addlog("patched " + desc);
}

static void revert_patch(App& app, size_t idx) {
    if (idx >= app.patches.size()) return;
    auto& p = app.patches[idx];
    if (!app.target.write(p.addr, p.orig.data(), p.orig.size())) {
        app.addlog("revert failed; patch retained for retry: " + p.desc);
        return;
    }
    app.addlog("reverted " + p.desc);
    app.patches.erase(app.patches.begin() + idx);
}

// Decode ~48 instructions at `a`, capturing per-line address, length, and the
// absolute target of any relative branch/call (for click-to-follow).
static void disassemble_at(App& app, uintptr_t a) {
    app.disasmLines.clear();
    app.disasmMeta.clear();
    app.disasmTarget.clear();
    app.disasmLast = a;
    snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)a);
    if (!a || !app.target.attached()) return;
    uint8_t code[256];
    size_t have = 0;
    for (size_t chunk = 256; chunk >= 16; chunk -= 16)
        if (app.target.read(a, code, chunk)) { have = chunk; break; }
    if (!have) { app.addlog("disasm: read failed @ " + std::string(app.disasmAddr)); return; }
    ZydisDecoder dec;
    ZydisFormatter fmt;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);
    size_t off = 0;
    for (int i = 0; i < 48 && off < have; ++i) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, code + off, have - off, &ins, ops))) break;
        char text[256];
        ZydisFormatterFormatInstruction(&fmt, &ins, ops, ins.operand_count_visible,
                                        text, sizeof(text), a + off, ZYAN_NULL);
        std::string bytes;
        for (int b = 0; b < ins.length; ++b) {
            char hb[8];
            snprintf(hb, sizeof(hb), "%02X ", code[off + b]);
            bytes += hb;
        }
        char line[400];
        snprintf(line, sizeof(line), "%016llX  %-22s %s", (unsigned long long)(a + off), bytes.c_str(), text);
        uintptr_t tgt = 0;
        for (int k = 0; k < ins.operand_count_visible; ++k) {
            if (ops[k].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ops[k].imm.is_relative) {
                ZyanU64 abs = 0;
                if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&ins, &ops[k], a + off, &abs))) tgt = (uintptr_t)abs;
                break;
            }
        }
        app.disasmLines.push_back(line);
        app.disasmMeta.push_back({a + off, ins.length});
        app.disasmTarget.push_back(tgt);
        off += ins.length;
    }
}

static std::string addr_to_module(App& app, uintptr_t a);   // defined below

// Re-express the instructions in [addr, addr+len) as lines that are safe to
// execute from a code cave.
//
// Copying raw bytes into a cave is only correct for position-independent
// instructions. A relative jmp/call/jcc stores its target as a delta from its
// OWN address, so the identical bytes executed from the cave land somewhere
// else entirely - a silent wrong-branch or a crash. Those are re-emitted as
// `<mnemonic> 0x<absolute target>`: the assembler recomputes rel32 for wherever
// the line ends up, which is correct by construction.
//
// RIP-relative memory operands cannot be fixed that way (the encoder has no
// RIP-relative form), so they are flagged loudly instead of silently breaking.
static std::string relocate_block(uintptr_t addr, const uint8_t* code, int len,
                                  int& relocated, int& unsafe,
                                  const std::vector<hx::ModuleEntry>* modules = nullptr) {
    relocated = 0;
    unsafe = 0;
    std::string out;
    ZydisDecoder dec;
    ZydisFormatter fmt;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    ZydisFormatterInit(&fmt, ZYDIS_FORMATTER_STYLE_INTEL);

    int off = 0;
    while (off < len) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, code + off, (size_t)(len - off), &ins, ops))) {
            out += "  relocation_requires_review // incomplete instruction\n";
            unsafe++;
            break;
        }
        uintptr_t ia = addr + (uintptr_t)off;

        char text[220];
        ZydisFormatterFormatInstruction(&fmt, &ins, ops, ins.operand_count_visible,
                                        text, sizeof(text), ia, ZYAN_NULL);

        // relative branch target (if any)
        uintptr_t tgt = 0;
        for (int k = 0; k < ins.operand_count_visible; ++k) {
            if (ops[k].type == ZYDIS_OPERAND_TYPE_IMMEDIATE && ops[k].imm.is_relative) {
                ZyanU64 abs = 0;
                if (ZYAN_SUCCESS(ZydisCalcAbsoluteAddress(&ins, &ops[k], ia, &abs)))
                    tgt = (uintptr_t)abs;
                break;
            }
        }
        // RIP-relative memory operand?
        bool riprel = false;
        for (int k = 0; k < ins.operand_count_visible; ++k) {
            if (ops[k].type == ZYDIS_OPERAND_TYPE_MEMORY &&
                ops[k].mem.base == ZYDIS_REGISTER_RIP) { riprel = true; break; }
        }

        char line[400];
        if (tgt) {
            if (tgt >= addr && tgt < addr + (uintptr_t)len) {
                snprintf(line, sizeof(line),
                         "  // CHECK: this branch targeted %llX, inside the patched region -\n"
                         "  //        from the cave it now jumps back into your detour.\n",
                         (unsigned long long)tgt);
                out += line;
                unsafe++;
                out += "  relocation_requires_review // branch into overwritten code\n";
                off += ins.length;
                continue;
            }
            char absolute[32];
            snprintf(absolute, sizeof(absolute), "0x%llX", (unsigned long long)tgt);
            std::string expression = absolute;
            if (modules) for (const auto& m : *modules) {
                if (tgt < m.base || tgt - m.base >= m.size) continue;
                char offset[32];
                snprintf(offset, sizeof(offset), "0x%llX", (unsigned long long)(tgt - m.base));
                expression = "\"" + w2u(m.name) + "\"+" + offset;
                break;
            }
            snprintf(line, sizeof(line), "  %s %s      // was %s (relocated)\n",
                     ZydisMnemonicGetString(ins.mnemonic), expression.c_str(), text);
            out += line;
            relocated++;
        } else {
            if (riprel) {
                snprintf(line, sizeof(line),
                         "  // UNSAFE TO MOVE: %s\n"
                         "  //   This reads/writes RIP-relative data, so the same bytes point\n"
                         "  //   somewhere else from the cave. Load the absolute address into a\n"
                         "  //   register first, or choose a different patch site.\n", text);
                out += line;
                unsafe++;
                out += "  relocation_requires_review // rewrite this RIP-relative instruction\n";
                off += ins.length;
                continue;
            }
            std::string bytes;
            for (int b = 0; b < ins.length; ++b) {
                char hb[8];
                snprintf(hb, sizeof(hb), "%02X ", code[off + b]);
                bytes += hb;
            }
            while (!bytes.empty() && bytes.back() == ' ') bytes.pop_back();
            snprintf(line, sizeof(line), "  db %-18s // %s\n", bytes.c_str(), text);
            out += line;
        }
        off += ins.length;
    }
    return out;
}

static void drawDisasm(App& app) {
    bool attached = app.target.attached();
    ImGui::SetNextItemWidth(200);
    ImGui::InputText("##daddr", app.disasmAddr, sizeof(app.disasmAddr));
    bool addrActive = ImGui::IsItemActive();
    ImGui::SameLine();
    if (!attached) ImGui::BeginDisabled();
    if (ImGui::Button("Disassemble")) disassemble_at(app, (uintptr_t)strtoull(app.disasmAddr, nullptr, 16));
    ImGui::SameLine();
    bool canBack = !app.disasmHistory.empty();
    if (!canBack) ImGui::BeginDisabled();
    if (ImGui::Button("< Back")) {
        std::string a = app.disasmHistory.back();
        app.disasmHistory.pop_back();
        disassemble_at(app, (uintptr_t)strtoull(a.c_str(), nullptr, 16));
    }
    if (!canBack) ImGui::EndDisabled();
    if (!attached) ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("click a jump/call target to follow; right-click to NOP / copy");

    // Auto-disassemble when the address was set elsewhere (navigation), but not
    // while the user is typing in the box.
    if (attached && !addrActive) {
        uintptr_t cur = (uintptr_t)strtoull(app.disasmAddr, nullptr, 16);
        if (cur && cur != app.disasmLast) disassemble_at(app, cur);
    }

    // Active patches with revert.
    if (!app.patches.empty()) {
        ImGui::Separator();
        ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.33f, 1), "Patches (%zu)", app.patches.size());
        ImGui::SameLine();
        if (ImGui::SmallButton("Revert all")) {
            for (size_t i = app.patches.size(); i-- > 0;) revert_patch(app, i);
        }
        int revert = -1;
        for (size_t i = 0; i < app.patches.size(); ++i) {
            ImGui::PushID((int)(1000 + i));
            if (ImGui::SmallButton("revert")) revert = (int)i;
            ImGui::SameLine();
            ImGui::Text("%016llX  %s", (unsigned long long)app.patches[i].addr, app.patches[i].desc.c_str());
            ImGui::PopID();
        }
        if (revert >= 0) revert_patch(app, (size_t)revert);
    }

    ImGui::Separator();
    ImGui::BeginChild("dis", ImVec2(0, 0), true);
    uintptr_t follow = 0;
    for (size_t i = 0; i < app.disasmLines.size(); ++i) {
        ImGui::PushID((int)i);
        uintptr_t ia = app.disasmMeta[i].first;
        int ilen = app.disasmMeta[i].second;
        uintptr_t tgt = app.disasmTarget[i];
        if (ImGui::Selectable(app.disasmLines[i].c_str(), false, ImGuiSelectableFlags_AllowDoubleClick))
            if (tgt && ImGui::IsMouseDoubleClicked(0)) follow = tgt;
        if (tgt) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.3f, 0.66f, 1.0f, 1), "-> %llX", (unsigned long long)tgt);
        }
        if (attached && ImGui::BeginPopupContextItem("insn")) {
            if (tgt && ImGui::MenuItem("Follow target")) follow = tgt;
            if (ImGui::MenuItem("NOP this instruction")) {
                std::vector<uint8_t> nops(ilen, 0x90);
                char d[64];
                snprintf(d, sizeof(d), "NOP %016llX (%d)", (unsigned long long)ia, ilen);
                apply_patch(app, ia, nops, d);
            }
            if (ImGui::MenuItem("Create code cave here (Auto Asm)")) {
                // The detour needs 5 bytes: grow the patch region over the
                // following instructions until it is at least that long.
                int total = ilen;
                for (size_t k = i + 1; total < 5 && k < app.disasmMeta.size(); ++k)
                    total += app.disasmMeta[k].second;
                std::vector<uint8_t> ob((size_t)total);
                if (total > 0 && app.target.read(ia, ob.data(), ob.size())) {
                    // prefer a "module.exe"+offset site so the script survives ASLR
                    std::string mexpr = addr_to_module(app, ia);
                    std::string site;
                    size_t plus = mexpr.find('+');
                    if (!mexpr.empty() && plus != std::string::npos)
                        site = "\"" + mexpr.substr(0, plus) + "\"+" + mexpr.substr(plus + 1);

                    // Relative branches must be rewritten before they can run
                    // from the cave; RIP-relative operands get flagged.
                    int reloc = 0, unsafe = 0;
                    std::string body = relocate_block(ia, ob.data(), total, reloc, unsafe, &app.modules);

                    std::string tpl = hx::asm_cave_template(ia, total, body, site);
                    snprintf(app.aaCode, sizeof(app.aaCode), "%s", tpl.c_str());
                    snprintf(app.aaName, sizeof(app.aaName), "cave %llX", (unsigned long long)ia);
                    app.pendingTab = "Auto Asm";
                    char msg[160];
                    if (unsafe)
                        snprintf(msg, sizeof(msg),
                                 "cave script generated - %d instruction(s) need your attention", unsafe);
                    else if (reloc)
                        snprintf(msg, sizeof(msg),
                                 "cave script generated (%d relative branch%s relocated)",
                                 reloc, reloc == 1 ? "" : "es");
                    else
                        snprintf(msg, sizeof(msg), "code-cave script generated");
                    app.toast(msg);
                    app.addlog(std::string("auto-asm template built for ") +
                               (mexpr.empty() ? std::string("0x") + [&] { char b[20]; snprintf(b, 20, "%llX", (unsigned long long)ia); return std::string(b); }() : mexpr) +
                               " (" + std::to_string(total) + " bytes, " + std::to_string(reloc) +
                               " relocated, " + std::to_string(unsafe) + " flagged)");
                } else {
                    app.addlog("code cave: could not read the instruction bytes");
                }
            }
            if (ImGui::MenuItem("Copy as AOB")) {
                uint8_t b[16] = {};
                if (ilen > 0 && ilen <= 16 && app.target.read(ia, b, ilen)) {
                    std::string aob;
                    for (int k = 0; k < ilen; ++k) { char hb[4]; snprintf(hb, sizeof(hb), "%02X ", b[k]); aob += hb; }
                    while (!aob.empty() && aob.back() == ' ') aob.pop_back();
                    ImGui::SetClipboardText(aob.c_str());
                    snprintf(app.aobText, sizeof(app.aobText), "%s", aob.c_str());
                    app.toast("instruction AOB copied + set in Scanner");
                }
            }
            if (ImGui::MenuItem("Copy address")) {
                char ab[20];
                snprintf(ab, sizeof(ab), "%llX", (unsigned long long)ia);
                ImGui::SetClipboardText(ab);
            }
            if (ImGui::MenuItem("Show in Hex")) { snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)ia); app.pendingTab = "Hex"; }
            if (ImGui::MenuItem("Watch who writes here")) {
                snprintf(app.watchAddr, sizeof(app.watchAddr), "%llX", (unsigned long long)ia);
                app.pendingTab = "Find Writes";
            }
            ImGui::EndPopup();
        }
        ImGui::PopID();
    }
    if (app.disasmLines.empty()) ImGui::TextDisabled("Enter an address and Disassemble (attached target).");
    ImGui::EndChild();

    if (follow) {
        char cur[20];
        snprintf(cur, sizeof(cur), "%llX", (unsigned long long)app.disasmLast);
        app.disasmHistory.push_back(cur);
        disassemble_at(app, follow);
    }
}

static std::string addr_to_module(App& app, uintptr_t a) {
    for (const auto& m : app.modules)
        if (a >= m.base && a < m.base + m.size) {
            char b[200];
            snprintf(b, sizeof(b), "%s+%llX", w2u(m.name).c_str(), (unsigned long long)(a - m.base));
            return b;
        }
    return "";
}

// ── Auto Assembler tab: code caves + script-driven code patches ─────────────
static void drawAutoAsm(App& app) {
    const bool attached = app.target.attached();
    const ImVec4 accent = accent_color(app.accent);

    ImGui::TextWrapped(
        "Allocate a code cave, redirect game code into it, run your own instructions, then jump "
        "back. This is how real trainers make \"all weapons\" / \"unlimited\" cheats: they change "
        "the code, not one value. Disable restores the original bytes and frees the cave.");
    if (!attached)
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.35f, 1), "Attach to a process first (left panel).");

    // The encoder emits x64. Writing that into a 32-bit process would corrupt it.
    const bool is32 = attached && app.target.is_32bit();
    if (is32)
        ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.42f, 1),
                           "This target is a 32-bit (x86) process. The assembler emits x64 code, "
                           "so Check/Enable are disabled to avoid corrupting it.");
    const bool canRun = attached && !is32;

    ImGui::Separator();

    ImGui::SetNextItemWidth(200);
    ImGui::InputTextWithHint("##aaname", "script name", app.aaName, sizeof(app.aaName));
    ImGui::SameLine();
    if (ImGui::Button("Load")) {
        std::string p = pick_file(false, L"Auto-assembler script\0*.asm;*.txt\0All files\0*.*\0", L"asm");
        if (!p.empty()) {
            FILE* f = nullptr;
            if (fopen_s(&f, p.c_str(), "rb") == 0 && f) {
                size_t n = fread(app.aaCode, 1, sizeof(app.aaCode) - 1, f);
                app.aaCode[n] = 0;
                fclose(f);
                app.aaStatus = "loaded " + p;
                app.aaErr = false;
                app.aaErrLine = 0;
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Save")) {
        std::string p = pick_file(true, L"Auto-assembler script\0*.asm\0All files\0*.*\0", L"asm");
        if (!p.empty()) {
            FILE* f = nullptr;
            if (fopen_s(&f, p.c_str(), "wb") == 0 && f) {
                fwrite(app.aaCode, 1, strlen(app.aaCode), f);
                fclose(f);
                app.aaStatus = "saved " + p;
                app.aaErr = false;
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) { app.aaCode[0] = 0; app.aaNotes.clear(); }

    ImGui::InputTextMultiline("##aacode", app.aaCode, sizeof(app.aaCode), ImVec2(-1, 270),
                              ImGuiInputTextFlags_AllowTabInput);

    auto run_script = [&](bool dry) {
        // Other things that already own game bytes must block an overlapping
        // patch too, not just other scripts: the Disasm NOP list and any armed
        // AOB patch cheat. Otherwise reverting out of order restores stale bytes.
        std::vector<hx::ActiveScript> busy = app.aaActive;
        {
            hx::ActiveScript dis;
            dis.name = "Disasm patch list";
            for (const auto& p : app.patches) dis.restore.push_back({p.addr, p.orig});
            if (!dis.restore.empty()) busy.push_back(std::move(dis));

            hx::ActiveScript ch;
            ch.name = "an armed AOB patch cheat";
            for (const auto& c : app.cheats)
                if (c.kind == 1 && c.rtApplied && c.rtAddr && c.rtOrigLen > 0)
                    ch.restore.push_back({c.rtAddr,
                                          std::vector<uint8_t>(c.rtOrig, c.rtOrig + c.rtOrigLen)});
            if (!ch.restore.empty()) busy.push_back(std::move(ch));
        }

        hx::ActiveScript act;
        hx::AsmResult res;
        bool ok = hx::asm_enable(app.target, app.aaCode, app.aaName, act, res, dry, &busy);
        app.aaNotes = res.notes;
        app.aaErr = !ok;
        app.aaErrLine = res.line;
        if (!ok) {
            if (!act.restore.empty() || !act.allocs.empty()) app.aaActive.push_back(std::move(act));
            app.aaStatus = "error: " + res.error;
            app.addlog("auto-asm failed: " + res.error);
            return;
        }
        if (dry) {
            app.aaStatus = "check passed - script assembles cleanly (nothing written)";
            app.addlog("auto-asm check passed");
        } else {
            app.aaStatus = "enabled: " + act.name;
            app.addlog("auto-asm enabled: " + act.name);
            app.toast("script enabled");
            app.aaActive.push_back(std::move(act));
        }
    };

    if (!canRun) ImGui::BeginDisabled();
    if (ImGui::Button("Enable (apply)")) run_script(false);
    ImGui::SameLine();
    if (ImGui::Button("Check (no writes)")) run_script(true);
    if (!canRun) ImGui::EndDisabled();
    ImGui::SameLine();
    // The pipeline's last step: a cave script becomes a real trainer cheat, so
    // it can be hotkeyed, saved to .hexforge, and shipped in an exported .exe.
    if (ImGui::Button("Add to Trainer")) {
        hx::Cheat c;
        c.kind = 2;
        c.script = app.aaCode;
        snprintf(c.label, sizeof(c.label), "%s", app.aaName);
        snprintf(c.value, sizeof(c.value), "script");
        c.mode = 0;
        c.freeze = false;
        app.cheats.push_back(std::move(c));
        app.gotoTrainer = true;
        app.hotkeysDirty = true;
        app.toast("script added to Trainer");
        app.addlog("auto-asm script added to the trainer table: " + std::string(app.aaName));
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Turns this script into a trainer cheat (hotkey + Export Trainer).\n"
                          "It re-applies itself every session, so it survives game restarts.");
    ImGui::SameLine();
    ImGui::TextDisabled("Check validates caves/labels/encodings without touching the game.");

    if (!app.aaStatus.empty()) {
        ImGui::TextColored(app.aaErr ? ImVec4(1.0f, 0.42f, 0.42f, 1) : ImVec4(0.35f, 0.9f, 0.55f, 1),
                           "%s", app.aaStatus.c_str());
        if (app.aaErr && app.aaErrLine > 0) {
            ImGui::SameLine();
            ImGui::TextDisabled("(line %d)", app.aaErrLine);
        }
    }

    if (!app.aaNotes.empty()) {
        ImGui::BeginChild("aanotes", ImVec2(0, 92), true);
        for (const auto& n : app.aaNotes) ImGui::TextUnformatted(n.c_str());
        ImGui::EndChild();
    }

    // ── active scripts ──
    ImGui::Separator();
    ImGui::TextColored(accent, "Active scripts (%zu)", app.aaActive.size());
    if (!app.aaActive.empty()) {
        ImGui::SameLine();
        if (!attached) ImGui::BeginDisabled();
        if (ImGui::SmallButton("Disable all")) {
            for (size_t i = app.aaActive.size(); i-- > 0;) {
                std::string error;
                if (hx::asm_disable(app.target, app.aaActive[i], &error)) {
                    app.addlog("auto-asm disabled: " + app.aaActive[i].name);
                    app.aaActive.erase(app.aaActive.begin() + i);
                } else {
                    app.addlog("auto-asm disable failed: " + error);
                    app.aaStatus = error;
                    app.aaErr = true;
                }
            }
            app.toast(app.aaActive.empty() ? "all scripts disabled" : "cleanup incomplete - caves retained");
        }
        if (!attached) ImGui::EndDisabled();
    }

    int disableIdx = -1;
    for (size_t i = 0; i < app.aaActive.size(); ++i) {
        ImGui::PushID((int)(3000 + i));
        if (!attached) ImGui::BeginDisabled();
        if (ImGui::SmallButton("Disable")) disableIdx = (int)i;
        if (!attached) ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Text("%s", app.aaActive[i].name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("(%zu patch%s, %zu cave%s)",
                            app.aaActive[i].restore.size(),
                            app.aaActive[i].restore.size() == 1 ? "" : "es",
                            app.aaActive[i].allocs.size(),
                            app.aaActive[i].allocs.size() == 1 ? "" : "s");
        if (ImGui::IsItemHovered() && !app.aaActive[i].notes.empty()) {
            ImGui::BeginTooltip();
            for (const auto& n : app.aaActive[i].notes) ImGui::TextUnformatted(n.c_str());
            ImGui::EndTooltip();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Edit")) {
            snprintf(app.aaCode, sizeof(app.aaCode), "%s", app.aaActive[i].source.c_str());
            snprintf(app.aaName, sizeof(app.aaName), "%s", app.aaActive[i].name.c_str());
        }
        ImGui::PopID();
    }
    if (app.aaActive.empty())
        ImGui::TextDisabled("Nothing applied yet. Enable a script and it appears here with a Disable button.");
    if (disableIdx >= 0) {
        std::string error;
        if (hx::asm_disable(app.target, app.aaActive[disableIdx], &error)) {
            app.addlog("auto-asm disabled: " + app.aaActive[disableIdx].name);
            app.aaActive.erase(app.aaActive.begin() + disableIdx);
            app.toast("script disabled");
        } else {
            app.aaStatus = error;
            app.aaErr = true;
            app.addlog("auto-asm disable failed: " + error);
            app.toast("restore failed - cave retained for retry");
        }
    }

    // ── reference ──
    ImGui::Separator();
    if (ImGui::CollapsingHeader("Syntax reference")) {
        ImGui::TextWrapped(
            "Directives:\n"
            "  alloc(name, size, nearAddress)   reserve a code cave (near = keep it in jmp range)\n"
            "  label(name)                      declare a label; 'name:' later sets its address\n"
            "  define(name, value)              a named constant (value may use + - * /)\n"
            "  registersymbol/dealloc            bookkeeping only (Disable is automatic)\n"
            "  assert/aobscanmodule/...          unsupported directives are refused\n"
            "\n"
            "Addresses / origins:\n"
            "  \"game.exe\"+1A2B3C:               write at a module offset (survives restarts)\n"
            "  0x7FF6A1B2C3D4:                  write at a raw address\n"
            "  newmem:                          continue writing inside that cave\n"
            "\n"
            "Numbers: instruction values are decimal (999), memory offsets are hex ([rcx+14]).\n"
            "Use 0x.. anywhere to be explicit. (float)100 / (double)100 give IEEE-754 bits.\n"
            "\n"
            "pushad / popad   save and restore everything a cave can clobber (rax, rcx, rdx,\n"
            "                 r8-r11, flags, xmm0-5). Wrap your cave logic in them whenever it\n"
            "                 does more than one simple store - otherwise you may corrupt a\n"
            "                 register the game still needs.\n"
            "\n"
            "Instructions: mov, lea, add, sub, and, or, xor, cmp, test, inc, dec, neg, not,\n"
            "shl/shr/sar/rol/ror (by imm or cl), imul (1/2/3 operand), mul, div, idiv, cmovcc,\n"
            "push, pop, jmp, call, j<cc>, jmpabs (14-byte absolute), movzx, movsx, movsxd,\n"
            "nop, ret, int3, leave, cdq, cqo, pushfq, popfq,\n"
            "movss/movsd/movaps/movups, addss/subss/mulss/divss (+sd), comiss/ucomiss,\n"
            "and raw data: db / dw / dd / dq (hex by default, e.g. db 29 41 40).");
        ImGui::TextDisabled("Unsupported forms are reported with the line number instead of writing wrong bytes.");
        ImGui::TextDisabled("Not supported: rep string ops, x87, AVX, and RIP-relative operands ([rip+X]) -");
        ImGui::TextDisabled("load the absolute address into a register instead.");
    }

    if (!app.aaActive.empty())
        ImGui::TextDisabled("Note: closing Hexforge leaves active patches in the game (like Cheat Engine). "
                            "Disable them first to restore the original code.");
}

// ── Watch list (quick, live, not exported) ───────────────────────────────────
static void drawWatch(App& app) {
    bool attached = app.target.attached();
    const char* types[] = { "int8", "int16", "int32", "int64", "float", "double" };
    static char waddr[32] = "";
    static int wtype = 2;
    ImGui::SetNextItemWidth(200);
    ImGui::InputTextWithHint("##wa", "address (hex)", waddr, sizeof(waddr));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    ImGui::Combo("##wt", &wtype, types, 6);
    ImGui::SameLine();
    if (ImGui::Button("Add watch") && waddr[0]) {
        Cheat w;
        w.addr = (uintptr_t)strtoull(waddr, nullptr, 16);
        w.type = wtype;
        snprintf(w.label, sizeof(w.label), "watch %zu", app.watches.size() + 1);
        app.watches.push_back(w);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Pin addresses to see them live. Freeze locks them. Right-click a Scanner result -> Add to Watch.");
    ImGui::Separator();

    if (app.watches.empty()) { ImGui::TextDisabled("No watches yet."); return; }
    int removeIdx = -1;
    if (ImGui::BeginTable("watch", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 80);
        ImGui::TableSetupColumn("Now", ImGuiTableColumnFlags_WidthFixed, 90);
        ImGui::TableSetupColumn("Freeze/Value", ImGuiTableColumnFlags_WidthFixed, 130);
        ImGui::TableSetupColumn("");
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < app.watches.size(); ++i) {
            Cheat& w = app.watches[i];
            ImGui::TableNextRow();
            ImGui::PushID((int)(5000 + i));
            ImGui::TableSetColumnIndex(0);
            ImGui::SetNextItemWidth(-1);
            ImGui::InputText("##n", w.label, sizeof(w.label));
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%016llX", (unsigned long long)w.addr);
            ImGui::TableSetColumnIndex(2);
            ImGui::SetNextItemWidth(-1);
            ImGui::Combo("##t", &w.type, types, 6);
            ImGui::TableSetColumnIndex(3);
            ImGui::TextUnformatted(attached ? fmtValueAt(app.target, w.addr, scanTypeOf(w.type)).c_str() : "-");
            ImGui::TableSetColumnIndex(4);
            ImGui::Checkbox("##f", &w.freeze);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1);
            ImGui::InputText("##v", w.value, sizeof(w.value));
            ImGui::TableSetColumnIndex(5);
            if (ImGui::SmallButton("Set"))
                writeTyped(app, w.addr, scanTypeOf(w.type), strtod(w.value, nullptr));
            ImGui::SameLine();
            if (ImGui::SmallButton("Hex")) snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)w.addr);
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) removeIdx = (int)i;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (removeIdx >= 0) app.watches.erase(app.watches.begin() + removeIdx);
}

// ── Find what writes/accesses an address (debugger + hardware breakpoint) ─────
// Reconstruct the AOB signature of the instruction that triggered a write. The
// trap RIP points just after the writing instruction, so we decode backward to
// find the instruction that ends at RIP, then emit its bytes (plus the next
// instruction for uniqueness). writerLen receives the writer's length for NOP.
static std::string make_aob_from_rip(App& app, uintptr_t rip, int* writerLen) {
    if (writerLen) *writerLen = 0;
    uint8_t code[48] = {};
    uintptr_t start = rip > 16 ? rip - 16 : rip;
    if (!app.target.read(start, code, sizeof(code))) return "";
    size_t target = (size_t)(rip - start);
    ZydisDecoder dec;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    for (size_t c = 0; c <= target; ++c) {
        size_t off = c;
        bool aligned = false;
        size_t writerStart = c;
        while (off < sizeof(code)) {
            ZydisDecodedInstruction ins;
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&dec, nullptr, code + off, sizeof(code) - off, &ins)))
                break;
            if (off + ins.length == target) { writerStart = off; aligned = true; break; }
            if (off + ins.length > target) break;   // misaligned start
            off += ins.length;
        }
        if (!aligned) continue;
        int wlen = (int)(target - writerStart);
        size_t end = target;
        ZydisDecodedInstruction nx;   // include the next instruction for uniqueness
        if (ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&dec, nullptr, code + target, sizeof(code) - target, &nx)))
            end = target + nx.length;
        std::string aob;
        for (size_t i = writerStart; i < end && i < sizeof(code); ++i) {
            char b[4];
            snprintf(b, sizeof(b), "%02X ", code[i]);
            aob += b;
        }
        while (!aob.empty() && aob.back() == ' ') aob.pop_back();
        if (writerLen) *writerLen = wlen > 0 ? wlen : 1;
        return aob;
    }
    return "";
}

static void drawFindWrites(App& app) {
    bool attached = app.target.attached();
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "Find what writes/reads an address");
    ImGui::TextWrapped("Arms a CPU hardware breakpoint and records the exact instructions that touch this address. "
                       "This is how you discover shared code (e.g. the ammo-decrement that hits every weapon). "
                       "The tool becomes the game's debugger while running; click Stop to detach cleanly.");
    ImGui::Separator();
    if (!attached) { ImGui::TextColored(ImVec4(1, 0.71f, 0.33f, 1), "Attach to a target first."); return; }

    const char* sizes[] = { "1 byte", "2 bytes", "4 bytes", "8 bytes" };
    int sizeIdx = app.watchSize == 1 ? 0 : app.watchSize == 2 ? 1 : app.watchSize == 8 ? 3 : 2;
    ImGui::SetNextItemWidth(200);
    ImGui::InputTextWithHint("##fwa", "address (hex)", app.watchAddr, sizeof(app.watchAddr));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(100);
    if (ImGui::Combo("##fws", &sizeIdx, sizes, 4))
        app.watchSize = sizeIdx == 0 ? 1 : sizeIdx == 1 ? 2 : sizeIdx == 3 ? 8 : 4;
    ImGui::SameLine();
    ImGui::Checkbox("writes only", &app.watchWrite);

    bool running = app.watch.running();
    if (!running) {
        if (ImGui::Button("Start watching", ImVec2(140, 0)) && app.watchAddr[0]) {
            uintptr_t a = (uintptr_t)strtoull(app.watchAddr, nullptr, 16);
            std::string err;
            if (!app.watch.start(app.target.pid(), a, app.watchSize, app.watchWrite, err))
                app.addlog("watch start failed: " + err);
            else app.addlog("watch started @ " + std::string(app.watchAddr));
        }
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.7f, 0.25f, 0.25f, 1));
        if (ImGui::Button("Stop", ImVec2(140, 0))) app.watch.stop();
        ImGui::PopStyleColor();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", app.watch.status().c_str());

    ImGui::Separator();
    auto hits = app.watch.hits();
    ImGui::Text("Instructions seen: %zu", hits.size());
    ImGui::BeginChild("hits", ImVec2(0, 0), true);
    if (ImGui::BeginTable("fw", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Instruction (RIP)", ImGuiTableColumnFlags_WidthFixed, 160);
        ImGui::TableSetupColumn("Module+Offset");
        ImGui::TableSetupColumn("Count", ImGuiTableColumnFlags_WidthFixed, 55);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 260);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < hits.size(); ++i) {
            ImGui::TableNextRow();
            ImGui::PushID((int)(6000 + i));
            ImGui::TableSetColumnIndex(0);
            ImGui::Text("%016llX", (unsigned long long)hits[i].rip);
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(addr_to_module(app, hits[i].rip).c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%llu", (unsigned long long)hits[i].count);
            ImGui::TableSetColumnIndex(3);
            if (ImGui::SmallButton("Disasm")) {
                // RIP is just after the write; back up a little so the writer shows.
                uintptr_t a = hits[i].rip > 24 ? hits[i].rip - 24 : hits[i].rip;
                snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)a);
                app.pendingTab = "Disasm";
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Make AOB")) {
                int wlen = 0;
                std::string aob = make_aob_from_rip(app, hits[i].rip, &wlen);
                if (!aob.empty()) {
                    snprintf(app.aobText, sizeof(app.aobText), "%s", aob.c_str());
                    app.scanKind = 1;
                    ImGui::SetClipboardText(aob.c_str());
                    // Pre-fill a ready-to-run Lua patch using the real signature.
                    snprintf(app.luaCode, sizeof(app.luaCode),
                             "-- auto-generated from Find Writes\n"
                             "local hit = umf.aob(\"%s\")\n"
                             "if hit then umf.nop(hit, %d); umf.log(string.format('patched @ %%X', hit))\n"
                             "else umf.log('pattern not found') end\n",
                             aob.c_str(), wlen);
                    app.addlog("AOB from writer @ " + addr_to_module(app, hits[i].rip) + " = " + aob);
                    app.toast("AOB copied -> Scanner + Lua patch ready");
                } else {
                    app.toast("could not rebuild the instruction");
                }
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("+NOP cheat")) {
                int wlen = 0;
                std::string aob = make_aob_from_rip(app, hits[i].rip, &wlen);
                if (!aob.empty()) {
                    Cheat c;
                    c.kind = 1;
                    c.mode = 0;
                    c.freeze = false;
                    snprintf(c.label, sizeof(c.label), "NOP %s", addr_to_module(app, hits[i].rip).c_str());
                    snprintf(c.aob, sizeof(c.aob), "%s", aob.c_str());
                    snprintf(c.value, sizeof(c.value), "%d", wlen);
                    app.cheats.push_back(c);
                    app.hotkeysDirty = true;
                    app.gotoTrainer = true;
                    app.toast("restart-proof NOP cheat added to Trainer");
                } else {
                    app.toast("could not rebuild the instruction");
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}

// ── Struct dissector ──────────────────────────────────────────────────────────

// Read an MSVC RTTI class name for a polymorphic object at `base`.
//   [base]      -> vtable
//   [vtable-8]  -> CompleteObjectLocator (COL)
//   [COL+12]    -> image-relative pointer to a TypeDescriptor
//   [TD+16]     -> mangled name, e.g. ".?AVPlayer@@"
// The image base is the module that contains the COL. Returns "" when the
// object isn't polymorphic or anything looks wrong - this is best-effort.
static std::string rtti_class_name(App& app, uintptr_t base) {
    if (!base) return "";
    uintptr_t vt = 0;
    if (!app.target.read(base, &vt, 8) || vt < 0x10000) return "";
    uintptr_t col = 0;
    if (!app.target.read(vt - 8, &col, 8) || col < 0x10000) return "";

    uintptr_t modBase = 0;
    for (const auto& m : app.modules)
        if (col >= m.base && col < m.base + m.size) { modBase = m.base; break; }
    if (!modBase) return "";

    uint32_t tdRel = 0;
    if (!app.target.read(col + 12, &tdRel, 4) || !tdRel) return "";
    char raw[160] = {};
    if (!app.target.read(modBase + tdRel + 16, raw, sizeof(raw) - 1)) return "";
    raw[sizeof(raw) - 1] = 0;

    std::string s = raw;
    if (s.rfind(".?AV", 0) == 0 || s.rfind(".?AU", 0) == 0) s = s.substr(4);
    else if (!s.empty() && s[0] == '.') s = s.substr(1);
    size_t at = s.find("@@");
    if (at != std::string::npos) s = s.substr(0, at);
    if (s.empty() || s.size() > 100) return "";

    // MSVC stores nested names inner-first: "Inner@Outer" is Outer::Inner.
    std::vector<std::string> parts;
    size_t st = 0;
    while (st <= s.size()) {
        size_t a = s.find('@', st);
        parts.push_back(s.substr(st, a == std::string::npos ? std::string::npos : a - st));
        if (a == std::string::npos) break;
        st = a + 1;
    }
    std::string out;
    for (size_t i = parts.size(); i-- > 0;) {
        if (parts[i].empty()) continue;
        if (!out.empty()) out += "::";
        out += parts[i];
    }
    for (char c : out)
        if (!(isalnum((unsigned char)c) || c == '_' || c == ':')) return "";
    return out;
}

// Guess a field layout by looking at the memory. Pointers and plausible floats
// are recognised; everything else falls back to integers. It is a starting
// point you then rename - exactly how ReClass is used in practice.
static void struct_analyze(App& app, uintptr_t base) {
    app.structFields.clear();
    app.structClass.clear();
    if (!base || !app.target.attached()) return;

    app.structClass = rtti_class_name(app, base);

    auto sane_float = [](float v) {
        if (v != v) return false;                      // NaN
        float a = fabsf(v);
        return a > 1e-4f && a < 1e9f;
    };

    int produced = 0;
    for (int r = 0; r < app.structRows && produced < 512; ++r) {
        int off = r * 8;
        uint8_t b[8] = {};
        if (!app.target.read(base + off, b, 8)) break;

        uintptr_t q = 0;
        memcpy(&q, b, 8);
        bool looks_ptr = false;
        if (q >= 0x10000 && q < 0x00007FFFFFFFFFFFULL) {
            uint8_t probe = 0;
            looks_ptr = app.target.read(q, &probe, 1);   // actually mapped?
        }

        StructField f;
        f.offset = off;
        if (looks_ptr) {
            f.type = field_type_by_name("pointer");
            // a vtable pointer at +0 is worth labelling
            if (off == 0 && !app.structClass.empty())
                snprintf(f.name, sizeof(f.name), "vtable");
            app.structFields.push_back(f);
            produced++;
            continue;
        }
        // split the qword into two 4-byte fields; float when it looks like one
        for (int half = 0; half < 2; ++half) {
            float fv = 0.0f;
            int32_t iv = 0;
            memcpy(&fv, b + half * 4, 4);
            memcpy(&iv, b + half * 4, 4);
            StructField h;
            h.offset = off + half * 4;
            h.type = field_type_by_name(sane_float(fv) && (iv > 0x100000 || iv < -0x100000)
                                            ? "float" : "int32");
            app.structFields.push_back(h);
            produced++;
        }
    }
    char st[160];
    snprintf(st, sizeof(st), "%zu fields%s", app.structFields.size(),
             app.structClass.empty() ? "" : ("  class: " + app.structClass).c_str());
    app.structStatus = st;
}

static std::string struct_field_text(App& app, uintptr_t addr, int type) {
    const int sz = kFieldTypes[type].size;
    uint8_t b[40] = {};
    if (!app.target.read(addr, b, (size_t)sz)) return "??";
    char out[128];
    const char* tn = kFieldTypes[type].name;
    if (!strcmp(tn, "int32"))   snprintf(out, sizeof(out), "%d", *(int32_t*)b);
    else if (!strcmp(tn, "uint32")) snprintf(out, sizeof(out), "%u", *(uint32_t*)b);
    else if (!strcmp(tn, "float"))  snprintf(out, sizeof(out), "%.4f", *(float*)b);
    else if (!strcmp(tn, "int64"))  snprintf(out, sizeof(out), "%lld", (long long)*(int64_t*)b);
    else if (!strcmp(tn, "double")) snprintf(out, sizeof(out), "%.6f", *(double*)b);
    else if (!strcmp(tn, "int16"))  snprintf(out, sizeof(out), "%d", *(int16_t*)b);
    else if (!strcmp(tn, "uint16")) snprintf(out, sizeof(out), "%u", *(uint16_t*)b);
    else if (!strcmp(tn, "int8"))   snprintf(out, sizeof(out), "%d", *(int8_t*)b);
    else if (!strcmp(tn, "uint8"))  snprintf(out, sizeof(out), "%u", (unsigned)b[0]);
    else if (!strcmp(tn, "bool"))   snprintf(out, sizeof(out), "%s", b[0] ? "true" : "false");
    else if (!strcmp(tn, "vec3"))   snprintf(out, sizeof(out), "%.3f, %.3f, %.3f",
                                             *(float*)b, *(float*)(b + 4), *(float*)(b + 8));
    else if (!strcmp(tn, "string")) {
        b[sizeof(b) - 1] = 0;
        bool printable = true;
        for (int i = 0; i < 16 && b[i]; ++i)
            if (b[i] < 0x20 || b[i] > 0x7E) { printable = false; break; }
        snprintf(out, sizeof(out), "%s", printable ? (const char*)b : "(not text)");
    } else if (!strcmp(tn, "pointer")) {
        uintptr_t p = 0;
        memcpy(&p, b, 8);
        std::string mod = addr_to_module(app, p);
        if (!mod.empty()) snprintf(out, sizeof(out), "%016llX -> %s", (unsigned long long)p, mod.c_str());
        else snprintf(out, sizeof(out), "%016llX", (unsigned long long)p);
    } else {   // hex64
        uintptr_t p = 0;
        memcpy(&p, b, 8);
        snprintf(out, sizeof(out), "%016llX", (unsigned long long)p);
    }
    return out;
}

static void struct_write_field(App& app, uintptr_t addr, int type, const char* text) {
    const char* tn = kFieldTypes[type].name;
    uint8_t b[16] = {};
    int sz = kFieldTypes[type].size;
    if (!strcmp(tn, "float"))       *(float*)b = (float)strtod(text, nullptr);
    else if (!strcmp(tn, "double")) *(double*)b = strtod(text, nullptr);
    else if (!strcmp(tn, "int64") || !strcmp(tn, "pointer") || !strcmp(tn, "hex64"))
        *(int64_t*)b = (int64_t)strtoll(text, nullptr, 0);
    else if (!strcmp(tn, "int16") || !strcmp(tn, "uint16"))
        *(int16_t*)b = (int16_t)strtol(text, nullptr, 0);
    else if (!strcmp(tn, "int8") || !strcmp(tn, "uint8") || !strcmp(tn, "bool"))
        b[0] = (uint8_t)strtol(text, nullptr, 0);
    else if (!strcmp(tn, "vec3")) {
        float v[3] = { 0, 0, 0 };
        sscanf_s(text, "%f , %f , %f", &v[0], &v[1], &v[2]);
        memcpy(b, v, 12);
    } else *(int32_t*)b = (int32_t)strtol(text, nullptr, 0);
    if (sz > (int)sizeof(b)) sz = (int)sizeof(b);
    app.target.write(addr, b, (size_t)sz);
}

// .hxs layout file: type names (not indices) so the file survives reordering.
static bool save_struct_layout(const App& app, const std::string& path) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "wb") != 0 || !f) return false;
    fprintf(f, "HEXSTRUCT1\n");
    if (!app.structClass.empty()) fprintf(f, "#CLASS=%s\n", app.structClass.c_str());
    for (const auto& fl : app.structFields)
        fprintf(f, "%X|%s|%s\n", fl.offset, kFieldTypes[fl.type].name, fl.name);
    fclose(f);
    return true;
}

static bool load_struct_layout(App& app, const std::string& path) {
    FILE* f = nullptr;
    if (fopen_s(&f, path.c_str(), "rb") != 0 || !f) return false;
    std::vector<StructField> out;
    std::string cls;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (s.empty() || s == "HEXSTRUCT1") continue;
        if (s[0] == '#') {
            if (s.rfind("#CLASS=", 0) == 0) cls = s.substr(7);
            continue;
        }
        size_t p1 = s.find('|');
        if (p1 == std::string::npos) continue;
        size_t p2 = s.find('|', p1 + 1);
        StructField fl;
        fl.offset = (int)strtol(s.substr(0, p1).c_str(), nullptr, 16);
        std::string tn = s.substr(p1 + 1, p2 == std::string::npos ? std::string::npos : p2 - p1 - 1);
        fl.type = field_type_by_name(tn.c_str());
        if (p2 != std::string::npos)
            snprintf(fl.name, sizeof(fl.name), "%s", s.substr(p2 + 1).c_str());
        out.push_back(fl);
    }
    fclose(f);
    app.structFields = std::move(out);
    app.structClass = cls;
    app.structStatus = std::to_string(app.structFields.size()) + " fields loaded";
    return true;
}

static void drawStruct(App& app) {
    bool attached = app.target.attached();

    ImGui::SetNextItemWidth(200);
    ImGui::InputTextWithHint("##sa", "base address (hex)", app.structAddr, sizeof(app.structAddr));
    ImGui::SameLine();
    uintptr_t base = (uintptr_t)strtoull(app.structAddr, nullptr, 16);
    if (!attached || !base) ImGui::BeginDisabled();
    if (ImGui::Button("Analyze")) {
        struct_analyze(app, base);
        app.addlog("struct analyzed at " + std::string(app.structAddr) + ": " + app.structStatus);
    }
    if (!attached || !base) ImGui::EndDisabled();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Guess a field layout from memory (pointers, floats, ints)\n"
                          "and read the RTTI class name if the object has a vtable.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(120);
    ImGui::SliderInt("rows", &app.structRows, 4, 128);
    ImGui::SameLine();
    if (!app.structBack.empty()) {
        if (ImGui::Button("< Back")) {
            uintptr_t prev = app.structBack.back();
            app.structBack.pop_back();
            snprintf(app.structAddr, sizeof(app.structAddr), "%llX", (unsigned long long)prev);
            struct_analyze(app, prev);
        }
        ImGui::SameLine();
    }
    if (ImGui::Button("Save layout")) {
        std::string p = pick_file(true, L"Hexforge struct layout\0*.hxs\0All files\0*.*\0", L"hxs");
        if (!p.empty() && save_struct_layout(app, p)) app.addlog("saved struct layout: " + p);
    }
    ImGui::SameLine();
    if (ImGui::Button("Load layout")) {
        std::string p = pick_file(false, L"Hexforge struct layout\0*.hxs\0All files\0*.*\0", L"hxs");
        if (!p.empty() && load_struct_layout(app, p)) app.addlog("loaded struct layout: " + p);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Layouts are per-class, not per-address: name the fields once,\n"
                          "then load them onto any object of that type next session.");
    ImGui::SameLine();
    if (ImGui::Button("+ field")) {
        StructField f;
        f.offset = app.structFields.empty()
                       ? 0
                       : app.structFields.back().offset + kFieldTypes[app.structFields.back().type].size;
        app.structFields.push_back(f);
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) { app.structFields.clear(); app.structClass.clear(); app.structStatus.clear(); }

    if (!app.structClass.empty()) {
        ImGui::TextColored(accent_color(app.accent), "class %s", app.structClass.c_str());
        ImGui::SameLine();
    }
    ImGui::TextDisabled("%s", app.structStatus.empty()
                                  ? "Name the fields you identify, then save the layout and reuse it."
                                  : app.structStatus.c_str());
    ImGui::Separator();
    if (!attached) { ImGui::TextColored(ImVec4(1, 0.71f, 0.33f, 1), "Attach to a target first."); return; }
    if (!base) { ImGui::TextDisabled("Enter a base address (e.g. a Pointer Scan result or a Hex address)."); return; }
    if (app.structFields.empty()) {
        ImGui::TextDisabled("Click Analyze to lay this object out, or '+ field' to build it by hand.");
        return;
    }

    ImGui::BeginChild("struct", ImVec2(0, 0), true);
    if (ImGui::BeginTable("st", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Offset", ImGuiTableColumnFlags_WidthFixed, 64);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 96);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed, 170);
        ImGui::TableSetupColumn("Value (live)");
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 120);
        ImGui::TableHeadersRow();

        int removeIdx = -1, followIdx = -1;
        for (size_t i = 0; i < app.structFields.size(); ++i) {
            auto& fl = app.structFields[i];
            uintptr_t addr = base + (uintptr_t)fl.offset;
            ImGui::TableNextRow();
            ImGui::PushID((int)(9000 + i));

            ImGui::TableSetColumnIndex(0);
            ImGui::Text("+%X", fl.offset);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%016llX", (unsigned long long)addr);

            ImGui::TableSetColumnIndex(1);
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##ty", kFieldTypes[fl.type].name)) {
                for (int t = 0; t < kFieldTypeCount; ++t)
                    if (ImGui::Selectable(kFieldTypes[t].name, t == fl.type)) fl.type = t;
                ImGui::EndCombo();
            }

            ImGui::TableSetColumnIndex(2);
            ImGui::SetNextItemWidth(-1);
            ImGui::InputTextWithHint("##nm", "name it", fl.name, sizeof(fl.name));

            ImGui::TableSetColumnIndex(3);
            if (app.structEdit == (int)i) {
                ImGui::SetNextItemWidth(160);
                if (ImGui::InputText("##ev", app.structEditBuf, sizeof(app.structEditBuf),
                                     ImGuiInputTextFlags_EnterReturnsTrue)) {
                    struct_write_field(app, addr, fl.type, app.structEditBuf);
                    app.addlog("struct write " + std::string(fl.name[0] ? fl.name : "field") + " = " +
                               app.structEditBuf);
                    app.structEdit = -1;
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) app.structEdit = -1;
            } else {
                std::string v = struct_field_text(app, addr, fl.type);
                ImGui::TextUnformatted(v.c_str());
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) {
                    app.structEdit = (int)i;
                    snprintf(app.structEditBuf, sizeof(app.structEditBuf), "%s", v.c_str());
                }
            }

            ImGui::TableSetColumnIndex(4);
            if (!strcmp(kFieldTypes[fl.type].name, "pointer")) {
                if (ImGui::SmallButton("Follow")) followIdx = (int)i;
                ImGui::SameLine();
            }
            if (ImGui::SmallButton("Hex")) {
                snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)addr);
                app.pendingTab = "Hex";
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) removeIdx = (int)i;

            if (ImGui::BeginPopupContextItem("fctx")) {
                if (ImGui::MenuItem("Edit value")) {
                    app.structEdit = (int)i;
                    snprintf(app.structEditBuf, sizeof(app.structEditBuf), "%s",
                             struct_field_text(app, addr, fl.type).c_str());
                }
                if (ImGui::MenuItem("Add to Trainer")) {
                    const char* tn = kFieldTypes[fl.type].name;
                    int st = !strcmp(tn, "float") ? 4 : !strcmp(tn, "double") ? 5
                             : !strcmp(tn, "int64") ? 3 : !strcmp(tn, "int16") ? 1
                             : !strcmp(tn, "int8") ? 0 : 2;
                    add_cheat_from(app, addr, st);
                    if (fl.name[0])
                        snprintf(app.cheats.back().label, sizeof(app.cheats.back().label), "%s", fl.name);
                }
                if (ImGui::MenuItem("Watch who writes this")) {
                    snprintf(app.watchAddr, sizeof(app.watchAddr), "%llX", (unsigned long long)addr);
                    app.pendingTab = "Find Writes";
                }
                if (ImGui::MenuItem("Copy offset")) {
                    char b[32];
                    snprintf(b, sizeof(b), "0x%X", fl.offset);
                    ImGui::SetClipboardText(b);
                }
                ImGui::EndPopup();
            }
            ImGui::PopID();
        }
        ImGui::EndTable();

        if (followIdx >= 0) {
            uintptr_t p = 0;
            if (app.target.read(base + app.structFields[followIdx].offset, &p, 8) && p) {
                app.structBack.push_back(base);
                snprintf(app.structAddr, sizeof(app.structAddr), "%llX", (unsigned long long)p);
                struct_analyze(app, p);
                app.structEdit = -1;
            }
        }
        if (removeIdx >= 0) app.structFields.erase(app.structFields.begin() + removeIdx);
    }
    ImGui::EndChild();
}


static void drawRuntime(App& app) {
    if (ImGui::Button("Refresh runtimes")) app.refreshProcs();
    ImGui::SameLine();
    ImGui::TextDisabled("%zu runtime%s detected", app.runtimePids.size(),
                        app.runtimePids.size() == 1 ? "" : "s");

    ImGui::Separator();
    bool connected = app.rt.connected();
    ImGui::Text("Selected: %s (%u)", app.selectedPid ? app.selectedName.c_str() : "(none)", app.selectedPid);
    ImGui::SameLine();
    if (!connected) {
        if (!app.selectedPid || !app.runtimePids.count(app.selectedPid)) {
            if (ImGui::Button("Connect to runtime (inject first)")) app.addlog("selected pid has no runtime pipe");
        } else {
            if (ImGui::Button("Connect to runtime")) {
                std::string err;
                if (app.rt.connect(app.selectedPid, err)) app.addlog("runtime connected (pid " + std::to_string(app.selectedPid) + ")");
                else app.addlog("runtime connect failed: " + err);
            }
        }
    } else {
        if (ImGui::Button("Disconnect")) { app.rt.disconnect(); app.addlog("runtime disconnected"); }
        ImGui::SameLine();
        std::string err;
        if (ImGui::Button("Mitigations")) app.rtOutput = app.rt.call("getMitigations", "null", err);
        ImGui::SameLine();
        if (ImGui::Button("Hooks")) app.rtOutput = app.rt.call("listHooks", "null", err);
        ImGui::SameLine();
        if (ImGui::Button("Mods")) app.rtOutput = app.rt.call("listMods", "null", err);
        ImGui::SameLine();
        if (ImGui::Button("Process info")) app.rtOutput = app.rt.call("getProcessInfo", "null", err);
    }

    ImGui::Separator();
    // No-code "force return" hook: god mode / all-weapon by making a function
    // return a constant. Builds a tiny Lua call under the hood.
    {
        static char hkAddr[32] = "";
        static int hkRet = 0;
        ImGui::TextUnformatted("Quick hook (force a function to return a value):");
        ImGui::SetNextItemWidth(170);
        ImGui::InputTextWithHint("##hka", "function address (hex)", hkAddr, sizeof(hkAddr));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(90);
        ImGui::InputInt("returns", &hkRet);
        ImGui::SameLine();
        if (!connected) ImGui::BeginDisabled();
        if (ImGui::Button("Install hook") && hkAddr[0]) {
            char code[256];
            snprintf(code, sizeof(code),
                     "umf.hook(0x%s, function() return %d end); umf.log('hook installed')",
                     hkAddr, hkRet);
            std::string params = "{\"code\":\"" + json_escape(code) + "\"}";
            std::string err;
            std::string res = app.rt.call("evalLua", params, err);
            app.rtOutput = res.empty() ? ("error: " + err) : res;
            app.toast("hook installed");
        }
        if (!connected) ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::TextDisabled("e.g. make TakeDamage/IsDead return 0 = god mode. Use 'Hooks' above to list.");
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Lua (sandboxed, via evalLua):");

    // Snippet library demonstrating the API.
    struct Snip { const char* name; const char* code; };
    static const Snip snips[] = {
        { "Resolve export",
          "local p = umf.resolve(\"kernel32.dll\", \"GetProcAddress\")\n"
          "umf.log(\"GetProcAddress @ \" .. tostring(p))\n" },
        { "Module base + read",
          "local base = umf.module_base(\"re3.exe\")\n"
          "umf.log(string.format(\"base = %X\", base))\n"
          "umf.log(\"int32 @ base+0x100 = \" .. tostring(umf.read_i32(base + 0x100)))\n" },
        { "Write a value",
          "local addr = 0x1D9C90A12AC   -- paste an address from the scanner\n"
          "umf.write_i32(addr, 999)\n"
          "umf.log(\"wrote 999, now = \" .. tostring(umf.read_i32(addr)))\n" },
        { "AOB scan -> patch (all-weapon ammo)",
          "-- Get a REAL pattern first: Find Writes -> fire in game -> 'Make AOB'\n"
          "-- (that fills this in automatically). The pattern below is only a demo.\n"
          "local hit = umf.aob(\"29 41 ?? 48 8B\")   -- replace with your signature\n"
          "if hit then umf.nop(hit, 3); umf.log(string.format('patched @ %X', hit))\n"
          "else umf.log('pattern not found') end\n" },
        { "Hook: force return (god mode)",
          "-- Make a function always return 0 (e.g. TakeDamage / IsDead).\n"
          "local fn = umf.aob(\"48 89 5C 24 08 57 48 83 EC 20\")\n"
          "if fn then\n"
          "  umf.hook(fn, function(a,b,c,d)\n"
          "    return 0   -- skip original, return 0\n"
          "  end)\n"
          "  umf.log(\"hooked\")\n"
          "end\n" },
        { "Hook: wrap + call original",
          "local fn = umf.resolve(\"user32.dll\", \"MessageBoxA\")\n"
          "umf.hook(fn, function(hwnd, text, cap, typ)\n"
          "  umf.log(\"MessageBoxA intercepted\")\n"
          "  return umf.call_original(hwnd, text, cap, typ)\n"
          "end)\n" },
        { "Code cave (alloc + assemble + detour)",
          "-- The scripted twin of the Auto Asm tab: change the CODE, not a value.\n"
          "-- Get a REAL pattern from Find Writes -> 'Make AOB' first.\n"
          "local site = umf.aob(\"29 41 ?? 48 8B\")   -- the writing instruction\n"
          "if not site then umf.log(\"pattern not found\"); return end\n"
          "\n"
          "-- len MUST cover WHOLE instructions and be >= 5 (the jmp needs 5 bytes).\n"
          "-- Read the real length off the Disasm tab. Too small and you split an\n"
          "-- instruction - the game will crash. (The Auto Asm tab does this for you.)\n"
          "local len = 8\n"
          "\n"
          "local orig = umf.read_bytes(site, len)   -- the REAL bytes, no retyping\n"
          "if not orig then umf.log(\"cannot read the site\"); return end\n"
          "\n"
          "local cave = umf.alloc(256, site)        -- cave within jmp range\n"
          "if not cave then umf.log(\"alloc failed\"); return end\n"
          "if cave - (site + 5) > 0x7FFFFFFF or (site + 5) - cave > 0x7FFFFFFF then\n"
          "  umf.log(\"cave too far for a 5-byte jmp\"); umf.free(cave); return\n"
          "end\n"
          "\n"
          "-- cave = [your logic][original instructions][jmp back to site+len]\n"
          "local body, err = umf.assemble(\"mov dword ptr [rcx+14], 999\", cave)\n"
          "if not body then umf.log(\"asm error: \" .. err); return end\n"
          "local tail = cave + #body + #orig\n"
          "local back = umf.assemble(string.format(\"jmp 0x%X\", site + len), tail)\n"
          "umf.write_bytes(cave, body .. orig)\n"
          "umf.write_bytes(tail, back)\n"
          "\n"
          "umf.detour(site, cave)                   -- 5-byte jmp into the cave\n"
          "if len > 5 then umf.nop(site + 5, len - 5) end   -- pad the rest\n"
          "\n"
          "umf.log(string.format(\"cave %X at %X (%d bytes)\", cave, site, len))\n"
          "-- undo:  umf.write_bytes(site, orig); umf.free(cave)\n" },
    };
    ImGui::SetNextItemWidth(300);
    if (ImGui::BeginCombo("snippet", snips[app.luaSnippet].name)) {
        for (int i = 0; i < (int)(sizeof(snips) / sizeof(snips[0])); ++i)
            if (ImGui::Selectable(snips[i].name, app.luaSnippet == i)) app.luaSnippet = i;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Load snippet"))
        snprintf(app.luaCode, sizeof(app.luaCode), "%s", snips[app.luaSnippet].code);

    ImGui::InputTextMultiline("##lua", app.luaCode, sizeof(app.luaCode), ImVec2(-1, 200));
    if (!connected) ImGui::BeginDisabled();
    if (ImGui::Button("Run Lua")) {
        std::string params = "{\"code\":\"" + json_escape(app.luaCode) + "\"}";
        std::string err;
        std::string res = app.rt.call("evalLua", params, err);
        app.rtOutput = res.empty() ? ("error: " + err) : res;
    }
    if (!connected) ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Clear output")) app.rtOutput.clear();
    ImGui::SameLine();
    ImGui::TextDisabled("API: read/write_*, read/write_bytes, aob, nop, module_base, resolve, hook,\n"
                        "call_original, log, and alloc/free/assemble/detour/protect (code caves).");

    ImGui::TextUnformatted("Response:");
    ImGui::BeginChild("rtresp", ImVec2(0, 110), true);
    ImGui::TextWrapped("%s", app.rtOutput.empty() ? "(no response yet)" : app.rtOutput.c_str());
    ImGui::EndChild();

    ImGui::TextUnformatted("Runtime log stream:");
    ImGui::BeginChild("rtlog", ImVec2(0, 0), true);
    const auto& lg = app.rt.logs();
    size_t shown = std::min<size_t>(lg.size(), 400);
    for (size_t i = lg.size() - shown; i < lg.size(); ++i) ImGui::TextUnformatted(lg[i].c_str());
    if (lg.empty()) ImGui::TextDisabled("(no log notifications)");
    ImGui::EndChild();
}

static int hk_index(int vk) { return hx::hk_index(vk); }
static int hk_vk(int index) { return hx::hk_vk(index); }

static std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), w.data(), n);
    return w;
}

// Native open/save file dialog. Returns a UTF-8 path, or "" if cancelled.
static std::string pick_file(bool save, const wchar_t* filter, const wchar_t* defExt) {
    wchar_t buf[MAX_PATH] = L"";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = defExt;
    ofn.Flags = OFN_NOCHANGEDIR | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST);
    BOOL ok = save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
    if (!ok) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, buf, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, 0);
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, buf, -1, s.data(), n, nullptr, nullptr);
    return s;
}

// Build a shareable trainer document from the current table.
static hx::TrainerDoc trainer_doc(App& app) {
    hx::TrainerDoc d;
    d.title = app.trainerTitle[0] ? app.trainerTitle : "Hexforge Trainer";
    d.target = !app.attachedName.empty() ? app.attachedName : app.selectedName;
    d.github = app.trainerGithub;
    d.discord = app.trainerDiscord;
    d.author = app.trainerAuthor;
    d.version = app.trainerVersion;
    d.cheats = app.cheats;
    return d;
}

static std::string read_whole_file(const std::wstring& path) {
    FILE* f = nullptr;
    _wfopen_s(&f, path.c_str(), L"rb");
    if (!f) return {};
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    std::string s(sz > 0 ? (size_t)sz : 0, 0);
    if (sz > 0) { size_t got = fread(s.data(), 1, (size_t)sz, f); s.resize(got); }
    fclose(f);
    return s;
}

static void save_trainer(App& app) {
    std::wstring path = exe_dir() + widen(app.trainerFile);
    std::string text = hx::serialize_trainer(trainer_doc(app));
    FILE* f = nullptr;
    _wfopen_s(&f, path.c_str(), L"wb");
    if (!f) { app.addlog("save failed"); return; }
    fwrite(text.data(), 1, text.size(), f);
    fclose(f);
    app.addlog(std::string("saved ") + app.trainerFile + " (" + std::to_string(app.cheats.size()) + " cheats)");
}

static void load_trainer(App& app) {
    std::wstring path = exe_dir() + widen(app.trainerFile);
    std::string text = read_whole_file(path);
    if (text.empty()) { app.addlog("load failed: file not found next to exe"); return; }
    hx::TrainerDoc d;
    if (!hx::parse_trainer(text, d)) { app.addlog("load failed: not a hexforge trainer file"); return; }
    for (const auto& c : app.cheats) if (hx::is_code_cheat(c) && c.rtApplied) {
        app.addlog("load refused: disable active code cheats before replacing the table");
        return;
    }
    app.cheats = d.cheats;
    if (!d.title.empty()) snprintf(app.trainerTitle, sizeof(app.trainerTitle), "%s", d.title.c_str());
    if (!d.github.empty()) snprintf(app.trainerGithub, sizeof(app.trainerGithub), "%s", d.github.c_str());
    if (!d.discord.empty()) snprintf(app.trainerDiscord, sizeof(app.trainerDiscord), "%s", d.discord.c_str());
    if (!d.author.empty()) snprintf(app.trainerAuthor, sizeof(app.trainerAuthor), "%s", d.author.c_str());
    if (!d.version.empty()) snprintf(app.trainerVersion, sizeof(app.trainerVersion), "%s", d.version.c_str());
    if (!d.target.empty() && app.attachedName.empty()) app.attachedName = d.target;
    app.hotkeysDirty = true;
    app.addlog(std::string("loaded ") + app.trainerFile + " (" + std::to_string(app.cheats.size()) + " cheats)");
}

// Export a standalone single-file trainer: copy the prebuilt runner and append
// the current cheat table as an overlay the runner reads at launch.
static void export_trainer(App& app) {
    if (app.cheats.empty()) { app.exportStatus = "add at least one cheat first"; return; }
    hx::TrainerDoc d = trainer_doc(app);
    if (d.target.empty()) {
        app.exportStatus = "attach to the game first so the trainer knows which process to find";
        app.addlog(app.exportStatus);
        return;
    }
    std::wstring base = exe_dir() + L"hexforge_trainer.exe";
    if (GetFileAttributesW(base.c_str()) == INVALID_FILE_ATTRIBUTES) {
        app.exportStatus = "hexforge_trainer.exe not found next to the tool (rebuild to generate it)";
        app.addlog(app.exportStatus);
        return;
    }
    // Output filename from the title, stripped to filesystem-safe characters.
    std::string safe;
    for (char c : d.title)
        safe += (isalnum((unsigned char)c) || c == ' ' || c == '-' || c == '_') ? c : '_';
    if (safe.empty()) safe = "Hexforge Trainer";
    std::wstring outPath = exe_dir() + widen(safe) + L".exe";

    // Embed an optional cover image (read the raw PNG/JPG bytes).
    if (app.trainerImage[0]) {
        std::wstring imgPath = widen(app.trainerImage);
        std::string bytes = read_whole_file(imgPath);
        if (bytes.empty()) {
            app.exportStatus = "image not found: " + std::string(app.trainerImage);
            app.addlog(app.exportStatus);
            return;
        }
        d.image.assign(bytes.begin(), bytes.end());
        std::string p = app.trainerImage;
        size_t slash = p.find_last_of("\\/");
        d.imageName = (slash == std::string::npos) ? p : p.substr(slash + 1);
    }

    if (!CopyFileW(base.c_str(), outPath.c_str(), FALSE)) {
        app.exportStatus = "could not write the trainer exe (error " + std::to_string(GetLastError()) + ")";
        app.addlog(app.exportStatus);
        return;
    }
    if (!hx::append_trainer_overlay(outPath, d)) {
        app.exportStatus = "copied runner but failed to embed the cheat table";
        app.addlog(app.exportStatus);
        return;
    }
    app.exportStatus = "exported " + safe + ".exe  (targets " + d.target + ", " +
                       std::to_string(d.cheats.size()) + " cheats" +
                       (d.image.empty() ? "" : ", +image") + ") next to the tool";
    app.addlog(app.exportStatus);
}

// ── Trainer Wizard: a guided front-end over the scanner ──────────────────────
static void drawWizard(App& app) {
    bool attached = app.target.attached();
    bool scanning = app.scanning.load();
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "Trainer Wizard");
    ImGui::TextDisabled("A guided way to find a value and turn it into a cheat - no need to understand the Scanner tab.");
    ImGui::Separator();
    if (!attached) {
        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1), "Attach to a game first using the left panel (pick it, click Attach).");
        return;
    }

    const char* types[] = { "int8", "int16", "int32", "int64", "float", "double" };

    // Step 1 — choose what to modify.
    ImGui::Text("Step 1  -  What do you want to change?");
    struct Kind { const char* btn; const char* label; int type; };
    static const Kind kinds[] = {
        { "Health", "Health", 4 }, { "Money", "Money", 2 }, { "Ammo", "Ammo", 2 },
        { "Speed", "Speed", 4 },   { "Other", "Value", 2 },
    };
    for (int i = 0; i < 5; ++i) {
        if (i) ImGui::SameLine();
        if (ImGui::Button(kinds[i].btn, ImVec2(84, 0))) {
            snprintf(app.wizName, sizeof(app.wizName), "%s", kinds[i].label);
            app.wizType = kinds[i].type;
            app.wizStep = 1;
            app.target.clear_scan();
            app.scanStatus = "cleared";
            app.hasScanned = false;
            app.wizValue[0] = 0;
        }
    }
    ImGui::SetNextItemWidth(160);
    ImGui::InputText("name", app.wizName, sizeof(app.wizName));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    ImGui::Combo("type", &app.wizType, types, 6);
    ImGui::TextDisabled("Tip: Health/Speed are usually float; Ammo/Money usually int32.");

    // Step 2 — find the starting value.
    if (app.wizStep >= 1) {
        ImGui::Separator();
        ImGui::Text("Step 2  -  Find the starting value");
        ImGui::TextWrapped("Look at your %s in the game. Type that number below and click 'Find it'. "
                           "If it has no visible number, click \"I don't know\".", app.wizName);
        ImGui::SetNextItemWidth(160);
        ImGui::InputText("current value", app.wizValue, sizeof(app.wizValue));
        if (scanning) ImGui::BeginDisabled();
        if (ImGui::Button("Find it", ImVec2(110, 0))) {
            app.scanType = app.wizType;
            snprintf(app.scanValue, sizeof(app.scanValue), "%s", app.wizValue);
            start_first_scan(app, false);
            app.wizStep = 2;
            app.addlog(std::string("wizard: find ") + app.wizName + " = " + app.wizValue);
        }
        ImGui::SameLine();
        if (ImGui::Button("I don't know", ImVec2(120, 0))) {
            app.scanType = app.wizType;
            start_first_scan(app, true);
            app.wizStep = 2;
            app.addlog(std::string("wizard: find ") + app.wizName + " (unknown start)");
        }
        if (scanning) ImGui::EndDisabled();
    }

    // Step 3 — narrow down.
    if (app.wizStep >= 2) {
        ImGui::Separator();
        ImGui::Text("Step 3  -  Narrow it down");
        ImGui::TextWrapped("Change your %s in the game (take damage, spend money, fire a shot), then tell me what happened. "
                           "Repeat until only a few addresses remain.", app.wizName);
        if (scanning) ImGui::BeginDisabled();
        if (ImGui::Button("It went DOWN")) { app.scanCompare = 4; start_next_scan(app); }
        ImGui::SameLine();
        if (ImGui::Button("It went UP")) { app.scanCompare = 3; start_next_scan(app); }
        ImGui::SameLine();
        if (ImGui::Button("It CHANGED")) { app.scanCompare = 1; start_next_scan(app); }
        ImGui::SameLine();
        if (ImGui::Button("Still the SAME")) { app.scanCompare = 2; start_next_scan(app); }
        ImGui::SetNextItemWidth(140);
        ImGui::InputText("exact now", app.wizValue, sizeof(app.wizValue));
        ImGui::SameLine();
        if (ImGui::Button("It's this now")) {
            app.scanCompare = 0;
            snprintf(app.scanValue, sizeof(app.scanValue), "%s", app.wizValue);
            start_next_scan(app);
        }
        if (scanning) ImGui::EndDisabled();
    }

    // Progress / status.
    ImGui::Separator();
    if (scanning) {
        ImGui::Text("Scanning...");
        ImGui::ProgressBar(app.scanProgress.load(), ImVec2(-1, 0));
        if (ImGui::Button("Cancel")) app.scanCancel = true;
        return;
    }
    size_t count = app.target.result_count();
    ImGui::Text("Matches: %s", app.scanStatus.c_str());

    // Step 4 — pick the address and make the cheat.
    if (app.wizStep >= 2) {
        if (count == 0) {
            ImGui::TextDisabled("No matches. Start over above (pick a type, maybe float vs int32).");
        } else if (count > 40) {
            ImGui::TextDisabled("%zu matches - change the value in-game again and press a button above to narrow.", count);
        } else {
            ImGui::Separator();
            ImGui::Text("Step 4  -  Pick the right address and make the cheat");
            ImGui::BeginChild("wizres", ImVec2(0, 0), true);
            if (ImGui::BeginTable("wr", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
                ImGui::TableSetupColumn("Address");
                ImGui::TableSetupColumn("Value");
                ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 110);
                ImGui::TableHeadersRow();
                auto res = app.target.results_snapshot(60);
                for (size_t i = 0; i < res.size(); ++i) {
                    ImGui::TableNextRow();
                    ImGui::PushID((int)i);
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("%016llX", (unsigned long long)res[i]);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(fmtValueAt(app.target, res[i], scanTypeOf(app.wizType)).c_str());
                    ImGui::TableSetColumnIndex(2);
                    if (ImGui::SmallButton("Make cheat")) {
                        add_cheat_from(app, res[i], app.wizType);
                        snprintf(app.cheats.back().label, sizeof(app.cheats.back().label), "%s", app.wizName);
                        app.gotoTrainer = true;
                        app.exportStatus = std::string("added '") + app.wizName + "' - set Freeze or a hotkey in the Trainer tab";
                        app.addlog(std::string("wizard: added cheat '") + app.wizName + "'");
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            ImGui::EndChild();
        }
    }
}

static void drawTrainer(App& app) {
    bool attached = app.target.attached();
    ImGui::SetNextItemWidth(170);
    ImGui::InputText("title", app.trainerTitle, sizeof(app.trainerTitle));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(170);
    ImGui::InputText("file", app.trainerFile, sizeof(app.trainerFile));
    ImGui::SameLine(); if (ImGui::Button("Save")) save_trainer(app);
    ImGui::SameLine(); if (ImGui::Button("Load")) load_trainer(app);

    if (ImGui::Button("Add blank")) { app.cheats.push_back(Cheat{}); app.hotkeysDirty = true; }
    ImGui::SameLine(); if (ImGui::Button("All OFF")) { for (auto& c : app.cheats) c.freeze = false; }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.55f, 0.33f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.27f, 0.70f, 0.42f, 1.0f));
    if (ImGui::Button("Export Trainer (.exe)")) export_trainer(app);
    ImGui::PopStyleColor(2);
    ImGui::SameLine();
    const char* tgt = !app.attachedName.empty() ? app.attachedName.c_str()
                      : (app.selectedName.empty() ? "(attach a game)" : app.selectedName.c_str());
    ImGui::TextDisabled("target: %s", tgt);

    // Branding that gets baked into the exported trainer.
    ImGui::SetNextItemWidth(150); ImGui::InputTextWithHint("##gh", "GitHub URL", app.trainerGithub, sizeof(app.trainerGithub));
    ImGui::SameLine(); ImGui::SetNextItemWidth(150); ImGui::InputTextWithHint("##dc", "Discord URL", app.trainerDiscord, sizeof(app.trainerDiscord));
    ImGui::SameLine(); ImGui::SetNextItemWidth(120); ImGui::InputTextWithHint("##au", "author", app.trainerAuthor, sizeof(app.trainerAuthor));
    ImGui::SameLine(); ImGui::SetNextItemWidth(70); ImGui::InputTextWithHint("##ver", "ver", app.trainerVersion, sizeof(app.trainerVersion));
    ImGui::SameLine(); ImGui::SetNextItemWidth(230); ImGui::InputTextWithHint("##img", "cover image path (.png/.jpg)", app.trainerImage, sizeof(app.trainerImage));
    ImGui::SameLine();
    if (ImGui::Button("Browse")) {
        std::string p = pick_file(false, L"Images\0*.png;*.jpg;*.jpeg;*.bmp\0All\0*.*\0", L"png");
        if (!p.empty()) snprintf(app.trainerImage, sizeof(app.trainerImage), "%s", p.c_str());
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear img")) app.trainerImage[0] = 0;
    ImGui::SameLine();
    if (app.trainerImage[0]) {
        bool ok = GetFileAttributesW(widen(app.trainerImage).c_str()) != INVALID_FILE_ATTRIBUTES;
        ImGui::TextColored(ok ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(1, 0.4f, 0.4f, 1),
                           ok ? "image ok" : "image not found");
    } else {
        ImGui::TextDisabled("image: none");
    }

    if (!app.exportStatus.empty())
        ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1), "%s", app.exportStatus.c_str());
    ImGui::TextDisabled("To change an amount (e.g. ammo), just edit its Value box and click Set - keep the same cheat, no need to add a new one. "
                        "Mode Toggle = Freeze/hotkey locks the value on/off (god mode, infinite ammo). Mode Set once = hotkey writes it one time. "
                        "Per-row [i] adds a note (e.g. in-game caps). GitHub/Discord/image are baked into the exported .exe.");
    ImGui::Separator();

    if (app.cheats.empty()) {
        ImGui::TextDisabled("No cheats yet. Right-click a Scanner result -> Add to Trainer, or click Add blank.");
        return;
    }

    const char* types[] = { "int8", "int16", "int32", "int64", "float", "double" };
    const char* hks[] = { "none", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12" };
    const char* modes[] = { "Toggle", "Set once" };
    int removeIdx = -1;
    ImGui::BeginChild("trainerc", ImVec2(0, 0), true);
    if (ImGui::BeginTable("tr", 9, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed, 130);
        ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 110);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableSetupColumn("Current", ImGuiTableColumnFlags_WidthFixed, 75);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, 75);
        ImGui::TableSetupColumn("Mode", ImGuiTableColumnFlags_WidthFixed, 80);
        ImGui::TableSetupColumn("Freeze", ImGuiTableColumnFlags_WidthFixed, 55);
        ImGui::TableSetupColumn("Key", ImGuiTableColumnFlags_WidthFixed, 65);
        ImGui::TableSetupColumn("");
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < app.cheats.size(); ++i) {
            Cheat& c = app.cheats[i];
            ImGui::TableNextRow();
            ImGui::PushID((int)i);
            ImGui::TableSetColumnIndex(0);
            ImGui::SetNextItemWidth(-1);
            ImGui::InputText("##n", c.label, sizeof(c.label));
            ImGui::TableSetColumnIndex(1);
            char ab[20];
            uintptr_t valueAddr = c.kind == 3 ? (attached ? c.rtAddr : 0) : c.addr;
            snprintf(ab, sizeof(ab), "%llX", (unsigned long long)(c.kind == 1 ? c.rtAddr : valueAddr));
            if (c.kind == 1) {
                ImGui::TextUnformatted(c.rtApplied ? ab : "AOB");
            } else if (c.kind == 2) {
                ImGui::TextDisabled("script");
            } else if (c.kind == 3 && !valueAddr) {
                ImGui::TextColored(ImVec4(1, 0.55f, 0.3f, 1), "unresolved");
            } else if (ImGui::Selectable(ab)) {
                snprintf(app.hexAddr, sizeof(app.hexAddr), "%s", ab);
                snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%s", ab);
                app.pendingTab = "Hex";
            }
            if (c.kind == 3 && ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", hx::format_pointer_chain(c.pointer).c_str());
            ImGui::TableSetColumnIndex(2);
            if (c.kind == 2) {
                ImGui::TextColored(ImVec4(0.72f, 0.55f, 1.0f, 1), "script");
            } else if (c.kind == 1) {
                ImGui::TextColored(ImVec4(0.3f, 0.66f, 1.0f, 1), "patch");
            } else {
                ImGui::SetNextItemWidth(-1);
                ImGui::Combo("##t", &c.type, types, 6);
            }
            ImGui::TableSetColumnIndex(3);
            if (hx::is_code_cheat(c))
                ImGui::TextColored(c.rtApplied ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(0.6f, 0.6f, 0.65f, 1),
                                   c.rtApplied ? "ON" : "off");
            else
                ImGui::TextUnformatted(attached && valueAddr ? fmtValueAt(app.target, valueAddr, scanTypeOf(c.type)).c_str() : "??");
            if (!c.rtError.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", c.rtError.c_str());
            ImGui::TableSetColumnIndex(4);
            ImGui::SetNextItemWidth(-1);
            if (c.kind == 2) ImGui::TextDisabled("script");
            else ImGui::InputText(c.kind == 1 ? "##noplen" : "##v", c.value, sizeof(c.value));
            ImGui::TableSetColumnIndex(5);
            if (hx::is_code_cheat(c)) {
                ImGui::TextDisabled("toggle");
            } else {
                ImGui::SetNextItemWidth(-1);
                ImGui::Combo("##m", &c.mode, modes, 2);
            }
            ImGui::TableSetColumnIndex(6);
            if (c.mode == 1 && hx::is_value_cheat(c)) ImGui::BeginDisabled();
            ImGui::Checkbox("##f", &c.freeze);
            if (c.mode == 1 && hx::is_value_cheat(c)) ImGui::EndDisabled();
            ImGui::TableSetColumnIndex(7);
            int hi = hk_index(c.hotkey);
            ImGui::SetNextItemWidth(-1);
            if (ImGui::Combo("##h", &hi, hks, 13)) { c.hotkey = hk_vk(hi); app.hotkeysDirty = true; }
            ImGui::TableSetColumnIndex(8);
            if (hx::is_value_cheat(c)) {
                if (ImGui::SmallButton("Set")) set_cheat_value(app, c);
                ImGui::SameLine();
            }
            // Note editor: "i" (filled if a note exists) opens a small popup.
            if (ImGui::SmallButton(c.note[0] ? "i*" : "i")) ImGui::OpenPopup("note");
            if (ImGui::IsItemHovered() && c.note[0]) ImGui::SetTooltip("%s", c.note);
            if (ImGui::BeginPopup("note")) {
                ImGui::TextDisabled("Tip shown in the trainer (e.g. game caps this at 60):");
                ImGui::SetNextItemWidth(340);
                ImGui::InputText("##note", c.note, sizeof(c.note));
                if (c.kind == 2) {
                    ImGui::TextDisabled("Auto-assembler script cheat (%zu chars).", c.script.size());
                    ImGui::TextDisabled("Re-applied from source each session, so it survives restarts.");
                    if (ImGui::Button("Open in Auto Asm")) {
                        snprintf(app.aaCode, sizeof(app.aaCode), "%s", c.script.c_str());
                        snprintf(app.aaName, sizeof(app.aaName), "%s", c.label);
                        app.pendingTab = "Auto Asm";
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Replace from Auto Asm")) {
                        c.script = app.aaCode;
                        app.toast("script updated from the Auto Asm tab");
                    }
                } else if (c.kind == 1) {
                    ImGui::TextDisabled("Code SIGNATURE - hex bytes + ?? wildcards, not an address.");
                    ImGui::SetNextItemWidth(340);
                    ImGui::InputText("##aob", c.aob, sizeof(c.aob));
                    ImGui::TextDisabled("NOPs %s byte(s) at the match. Get this from Find Writes -> 'Make AOB'.", c.value);
                    ImGui::TextDisabled("Restart-proof: the pattern is re-found each session, then NOP'd.");
                    ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1),
                                       "Must match exactly once in executable memory, or it is refused.");
                } else {
                    if (c.kind == 3) {
                        ImGui::TextWrapped("Pointer path: %s", hx::format_pointer_chain(c.pointer).c_str());
                        ImGui::TextDisabled("Each arrow dereferences first, then adds its signed offset.");
                        ImGui::TextDisabled("A broken path pauses writes; no old address is reused.");
                        if (ImGui::SmallButton("Copy path"))
                            ImGui::SetClipboardText(hx::format_pointer_chain(c.pointer).c_str());
                        if (!c.rtError.empty()) ImGui::TextWrapped("%s", c.rtError.c_str());
                    }
                    const char* fz[] = { "Locked (exact)", "No less than (floor)", "No more than (cap)" };
                    ImGui::SetNextItemWidth(340);
                    ImGui::Combo("freeze mode", &c.freezeMode, fz, 3);
                    ImGui::TextDisabled("Floor keeps HP/ammo from dropping below Value but lets it rise.");
                }
                ImGui::EndPopup();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) removeIdx = (int)i;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
    if (removeIdx >= 0) {
        auto& c = app.cheats[removeIdx];
        std::string error;
        if (hx::is_code_cheat(c) && c.rtApplied && !hx::apply_patch_cheat(app.target, c, false, &error))
            app.addlog("remove refused: " + error);
        else { app.cheats.erase(app.cheats.begin() + removeIdx); app.hotkeysDirty = true; }
    }
}

static void drawHelp(App& app) {
    (void)app;
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "What each tab does");
    ImGui::Separator();
    auto item = [](const char* name, const char* desc) {
        ImGui::Bullet();
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.21f, 0.88f, 0.82f, 1.0f), "%s", name);
        ImGui::SameLine();
        ImGui::TextWrapped("- %s", desc);
    };
    ImGui::BeginChild("helpc", ImVec2(0, 0), true);
    item("TARGETS (left)", "Pick a process (search by name or PID). Attach = read/write its memory. Inject runtime = load the engine for hooks/overlay (not needed for scanning). Green [runtime] = already injected.");
    item("Wizard", "Start here. A guided 4-step flow: choose Health/Money/Ammo/Speed/Other, enter the in-game number, change it and say up/down/same, then click 'Make cheat' to drop it straight into the Trainer. No scanner knowledge needed.");
    item("Scanner", "Find a value. Set type (int32 first; HP is often float; money often double), type the number, First Scan. Change it in-game, pick increased/decreased, Next Scan. Repeat to a few results. int32 and float scans use an AVX2 fast path when your CPU has it. Results are paged (500 per page) - use the page buttons to see them all. Right-click a result -> Add to Trainer / Watch / Hex / Disasm. 'First Scan (unknown)' when you don't know the number. Switch 'search' to AOB pattern (byte signature, survives updates) or Text string.");
    item("Trainer", "Saved value, AOB NOP, cave-script and pointer-chain cheats. Pointer cheats re-resolve the path before each write; if the path is broken, writes pause rather than reuse an old address. Toggle mode flips Freeze; Set once writes on the hotkey. Locked/floor/cap freezes and F1-F12 hotkeys work in-game. Save/Load preserves paths in .hexforge, and Export Trainer embeds them in a shareable executable that waits for the game.");
    item("Pointer Scan", "Search for module+offset paths to an address using the background scan, progress and Cancel. Save map, restart the game, Load map, then Revalidate. Green means the path currently reaches readable memory, not proof it is the right object; compare it to the value you found again. Choose a cheat type and click Add to Trainer to save a resolving path as a restart-tolerant value cheat.");
    item("Find Writes", "Becomes the game's debugger and arms a CPU hardware breakpoint to catch the exact instructions that write/read an address. This is how you find shared code (e.g. the ammo-decrement that hits every weapon) to NOP in Disasm. Click Stop to detach cleanly.");
    item("Disasm", "CPU instructions at an address (Zydis). Auto-updates when you jump here from elsewhere. Double-click (or right-click Follow) a jump/call to navigate, '< Back' returns. Right-click to NOP/patch (with Revert), Copy as AOB, Show in Hex, Watch who writes, or 'Create code cave here' to build an Auto Asm script for that instruction.");
    item("Auto Asm", "The pro feature: a Cheat-Engine-style auto assembler. It allocates a code cave in the game (near the patch site so a 5-byte jmp reaches it), assembles your instructions into it, and redirects the game's code there - so one patch covers EVERY weapon/entity instead of freezing one value. 'Check' validates the whole script (caves, labels, encodings) without writing anything; 'Enable' applies it; 'Disable' puts the original bytes back and frees the cave. Easiest start: Find Writes -> Disasm -> right-click -> Create code cave here.");
    item("Hex", "Raw bytes at an address. Pick a view size (256 B..4 KB), page with the arrows or mouse wheel. Tick 'Live' to re-read every frame - changed bytes flash red; the Data Inspector shows int/float/double. Click a byte to edit it. Unmapped rows show ??.");
    item("Struct", "A ReClass-style object dissector. Enter a base address (from a Pointer Scan result or Hex) and click Analyze: it guesses the field layout (pointers, floats, ints) and reads the RTTI class name if the object has a vtable. Then NAME the fields you work out, change a field's Type, double-click a value to edit it live, and click Follow on a pointer to walk into the next object ('< Back' returns). Save layout / Load layout store the naming per class, so next session you load it onto any object of that type. Right-click a field for Add to Trainer / Watch who writes / Copy offset.");
    item("Watch", "Pin addresses to see their values live and freeze them, without building a trainer. Right-click a Scanner result -> Add to Watch.");
    item("Memory Map", "All memory regions of the target with protection (RW-, R-X...). Click a region to jump to it in Hex.");
    item("Modules", "Loaded DLLs with base + size. Click a module to list its exported functions (filterable); each export has Disasm/Hex buttons - the fastest way to find a function to hook or patch.");
    item("Runtime", "Only after Inject runtime: talk to the engine over its pipe - mitigations, hook/mod lists, and sandboxed Lua, with a live log. Lua has read/write/aob/nop/hook plus alloc/assemble/detour, so you can script reload-safe, all-weapon and code-cave cheats (see snippets).");
    item("Log", "What the tool did. A full copy is also written to hexforge.log next to the exe. Crashes write hexforge-crash.dmp.");
    ImGui::Separator();
    ImGui::TextWrapped("Quick infinite-ammo recipe: Attach -> Scanner int32 = ammo -> shoot -> Next Scan decreased -> repeat to 1-3 results -> right-click -> Add to Trainer -> set Value + tick Freeze (or assign F1).");
    ImGui::TextWrapped("Values changing too fast? That is normal - lots of memory (positions, timers, animation, RNG) updates every frame. Lock onto the steady one: use 'changed/unchanged' between actions, or open the address in Hex with Live on and watch which bytes stop moving when you act. Health is usually float; ammo/money usually int; big money sometimes double.");
    ImGui::EndChild();
}

static void drawLog(App& app) {
    static bool autoscroll = true;
    if (ImGui::Button("Clear")) app.log.clear();
    ImGui::SameLine();
    if (ImGui::Button("Copy all")) {
        std::string all;
        for (const auto& l : app.log) { all += l; all += '\n'; }
        ImGui::SetClipboardText(all.c_str());
    }
    ImGui::SameLine();
    if (ImGui::Button("Save to file")) {
        std::wstring path = exe_dir() + L"hexforge-log.txt";
        FILE* f = nullptr;
        _wfopen_s(&f, path.c_str(), L"w");
        if (f) {
            for (const auto& l : app.log) fprintf(f, "%s\n", l.c_str());
            fclose(f);
            app.addlog("log saved to hexforge-log.txt");
        }
    }
    ImGui::SameLine();
    ImGui::Checkbox("autoscroll", &autoscroll);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##logf", "filter text", app.logFilter, sizeof(app.logFilter));
    ImGui::TextDisabled("Full timestamped log is also written to hexforge.log next to the exe. Red = error, yellow = warning.");

    ImGui::BeginChild("logc", ImVec2(0, 0), true);
    std::string f = lower(app.logFilter);
    const ImVec4 white(0.85f, 0.86f, 0.9f, 1.0f);
    const ImVec4 red(1.0f, 0.4f, 0.4f, 1.0f);
    const ImVec4 yellow(1.0f, 0.82f, 0.33f, 1.0f);
    for (const auto& l : app.log) {
        std::string low = lower(l);
        if (!f.empty() && low.find(f) == std::string::npos) continue;
        ImVec4 col = white;
        if (low.find("fail") != std::string::npos || low.find("error") != std::string::npos ||
            low.find("crash") != std::string::npos)
            col = red;
        else if (low.find("warn") != std::string::npos)
            col = yellow;
        ImGui::TextColored(col, "%s", l.c_str());
    }
    if (autoscroll) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
}

static void save_settings(App& app) {
    std::wstring path = exe_dir() + L"hexforge.ini";
    FILE* f = nullptr;
    _wfopen_s(&f, path.c_str(), L"w");
    if (!f) return;
    fprintf(f, "accent=%d\n", app.accent);
    fprintf(f, "writableOnly=%d\n", app.writableOnly ? 1 : 0);
    fclose(f);
}

static void load_settings(App& app) {
    std::string t = read_whole_file(exe_dir() + L"hexforge.ini");
    if (t.empty()) return;
    size_t pos = 0;
    while (pos < t.size()) {
        size_t nl = t.find('\n', pos);
        std::string line = t.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = (nl == std::string::npos) ? t.size() : nl + 1;
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "accent") app.accent = atoi(v.c_str());
        else if (k == "writableOnly") app.writableOnly = atoi(v.c_str()) != 0;
    }
}

static void drawSettings(App& app) {
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "Settings");
    ImGui::TextDisabled("Saved to hexforge.ini next to the exe.");
    ImGui::Separator();

    ImGui::TextUnformatted("Accent color");
    const char* accents[] = { "Violet", "Teal", "Amber", "Crimson" };
    for (int i = 0; i < 4; ++i) {
        ImVec4 col = accent_color(i);
        ImGui::PushStyleColor(ImGuiCol_Button, col);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, col);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, col);
        if (ImGui::Button(accents[i], ImVec2(90, 0))) {
            app.accent = i;
            StyleHexforge(app.accent);
            save_settings(app);
            app.toast(std::string("accent: ") + accents[i]);
        }
        ImGui::PopStyleColor(3);
        if (i < 3) ImGui::SameLine();
    }

    ImGui::Separator();
    if (ImGui::Checkbox("Default scans to writable memory only", &app.writableOnly)) save_settings(app);
    ImGui::TextDisabled("Writable-only is faster and finds game values; untick to also scan read-only/code.");

    ImGui::Separator();
    ImGui::TextUnformatted("Rights");
    ImGui::TextColored(hx::is_elevated() ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(1, 0.71f, 0.33f, 1),
                       hx::is_elevated() ? "Running elevated (full access)" : "Not elevated - some games need admin");

    ImGui::Separator();
    ImGui::TextUnformatted("About");
    ImGui::TextDisabled("Hexforge - native memory + injection toolkit. Scanner, trainer export, pointer/AOB,");
    ImGui::TextDisabled("disasm+patch, find-what-writes, struct dissector, and an injectable Lua engine.");
}

static void drawToasts(App& app) {
    double now = (double)GetTickCount64() / 1000.0;
    app.toasts.erase(std::remove_if(app.toasts.begin(), app.toasts.end(),
                                    [&](const App::Toast& t) { return t.expire < now; }),
                     app.toasts.end());
    if (app.toasts.empty()) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    float w = 320, h = 34;
    float x = vp->WorkPos.x + vp->WorkSize.x - w - 20;
    float y = vp->WorkPos.y + vp->WorkSize.y - 20;
    ImVec4 ac = accent_color(app.accent);
    ImU32 border = IM_COL32((int)(ac.x * 255), (int)(ac.y * 255), (int)(ac.z * 255), 220);
    for (size_t i = app.toasts.size(); i-- > 0;) {
        y -= (h + 8);
        ImVec2 p0(x, y), p1(x + w, y + h);
        dl->AddRectFilled(p0, p1, IM_COL32(16, 19, 28, 245), 6.0f);
        dl->AddRect(p0, p1, border, 6.0f, 0, 1.5f);
        dl->AddText(ImVec2(x + 12, y + 9), IM_COL32(230, 232, 240, 255), app.toasts[i].text.c_str());
    }
}

static void drawUI(App& app) {
    if (app.rt.connected()) app.rt.pump();

    // Tab-switch requests are consumed at the START of a frame, not the end.
    // A request raised by a tab that sits *after* its target in the tab bar
    // (e.g. Modules -> Disasm/Hex, Memory Map -> Hex) is set only after that
    // target's BeginTabItem has already run, so it has to survive to the next
    // frame. Clearing it at frame end destroyed exactly those requests.
    const char* pendingThisFrame = app.pendingTab;
    app.pendingTab = nullptr;

    if (app.target.attached()) {
        for (auto& c : app.cheats) {
            if (hx::is_code_cheat(c)) {
                if (c.freeze && !c.rtApplied) {
                    // Don't let a new code cheat patch bytes another armed cheat
                    // (or the Disasm NOP list, or an Auto Asm script) already owns.
                    std::vector<hx::ActiveScript> busy = hx::armed_code_patches(app.cheats);
                    for (const auto& a : app.aaActive) busy.push_back(a);
                    if (!app.patches.empty()) {
                        hx::ActiveScript dis;
                        dis.name = "Disasm patch list";
                        for (const auto& p : app.patches) dis.restore.push_back({p.addr, p.orig});
                        busy.push_back(std::move(dis));
                    }
                    std::string perr;
                    if (!hx::apply_patch_cheat(app.target, c, true, &perr, &busy)) {
                        // Un-tick so this doesn't retry (and re-log) every frame,
                        // and so the UI can't look "armed" when it isn't.
                        c.freeze = false;
                        app.addlog("code cheat '" + std::string(c.label) + "' refused: " + perr);
                        app.toast("code cheat refused - see Log");
                    }
                } else if (!c.freeze && c.rtApplied) {
                    if (!hx::apply_patch_cheat(app.target, c, false, &c.rtError)) c.freeze = true;
                }
            } else if (hx::is_value_cheat(c) && c.mode == 0 && c.freeze) {
                apply_freeze(app, c);
            } else if (c.kind == 3) {
                hx::resolve_value_address(app.target, c);
            }
        }
        for (auto& w : app.watches)
            if (w.freeze) apply_freeze(app, w);
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("Hexforge##main", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus);

    // header
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.49f, 0.36f, 1.0f, 1.0f));
    ImGui::SetWindowFontScale(1.4f);
    ImGui::TextUnformatted("HEXFORGE");
    ImGui::SetWindowFontScale(1.0f);
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::TextDisabled("native memory + injection tool");
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 240);
    ImGui::TextColored(hx::is_elevated() ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(1, 0.71f, 0.33f, 1),
                       hx::is_elevated() ? "ADMIN" : "not elevated");
    ImGui::SameLine();
    if (app.target.attached())
        ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1), "attached pid %u", app.target.pid());
    else
        ImGui::TextDisabled("not attached");
    ImGui::SameLine();
    if (app.scanning.load())
        ImGui::TextColored(ImVec4(0.3f, 0.66f, 1.0f, 1), "| scanning %.0f%%", app.scanProgress.load() * 100.0f);
    else if (!app.cheats.empty())
        ImGui::TextDisabled("| %zu cheats", app.cheats.size());
    ImGui::Separator();

    drawTargets(app);
    ImGui::SameLine();

    ImGui::BeginChild("right", ImVec2(0, 0), false, ImGuiWindowFlags_HorizontalScrollbar);
    if (ImGui::BeginTabBar("tabs")) {
        auto tabFlags = [&](const char* name) -> ImGuiTabItemFlags {
            return (pendingThisFrame && strcmp(pendingThisFrame, name) == 0) ? ImGuiTabItemFlags_SetSelected : 0;
        };
        if (ImGui::BeginTabItem("Wizard")) { drawWizard(app); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Scanner")) { drawScanner(app); ImGui::EndTabItem(); }
        ImGuiTabItemFlags trFlags = app.gotoTrainer ? ImGuiTabItemFlags_SetSelected : tabFlags("Trainer");
        if (ImGui::BeginTabItem("Trainer", nullptr, trFlags)) { drawTrainer(app); ImGui::EndTabItem(); }
        app.gotoTrainer = false;
        if (ImGui::BeginTabItem("Watch")) { drawWatch(app); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Pointer Scan", nullptr, tabFlags("Pointer Scan"))) { drawPointerScan(app); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Find Writes", nullptr, tabFlags("Find Writes"))) { drawFindWrites(app); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Disasm", nullptr, tabFlags("Disasm"))) { drawDisasm(app); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Auto Asm", nullptr, tabFlags("Auto Asm"))) { drawAutoAsm(app); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Hex", nullptr, tabFlags("Hex"))) { drawHex(app); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Struct")) { drawStruct(app); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Memory Map")) { drawMemoryMap(app); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Modules")) { drawModules(app); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Runtime")) { drawRuntime(app); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Settings")) { drawSettings(app); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Help")) { drawHelp(app); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Log")) { drawLog(app); ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();

    drawToasts(app);
    ImGui::End();
}

// ── headless self-test (hexforge_tool.exe --selftest) ────────────────────────
// Exercises the auto-assembler end to end against this very process: allocate a
// scratch "code site", detour it into a cave, verify the emitted bytes, then
// Disable and verify the original bytes came back and the cave was freed.
// Results go to hexforge-selftest.txt next to the exe; exit code = failures.
static int run_selftest() {
    std::string rep;
    int fails = 0;
    auto check = [&](bool ok, const std::string& what) {
        rep += (ok ? "[ ok ] " : "[FAIL] ") + what + "\n";
        if (!ok) fails++;
    };

    hx::Target t;
    std::string err;
    if (!t.attach(GetCurrentProcessId(), err)) {
        rep += "[FAIL] attach to self: " + err + "\n";
        fails++;
    } else {
        check(true, "attached to self");

        // A scratch page stands in for game code, so nothing real is patched.
        uintptr_t site = t.alloc_exec(0, 0x1000);
        check(site != 0, "alloc_exec scratch site");
        const uint8_t orig[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
        if (site) {
            check(t.write(site, orig, sizeof(orig)), "seed original bytes at the site");

            char script[1024];
            snprintf(script, sizeof(script),
                     "[ENABLE]\n"
                     "alloc(newmem, 256, 0x%llX)\n"
                     "label(returnhere)\n"
                     "\n"
                     "newmem:\n"
                     "  mov [rcx+14], 999\n"
                     "  db 11 22 33 44 55 66\n"
                     "  jmp returnhere\n"
                     "\n"
                     "0x%llX:\n"
                     "  jmp newmem\n"
                     "  nop\n"
                     "\n"
                     "returnhere:\n"
                     "[DISABLE]\n",
                     (unsigned long long)site, (unsigned long long)site);

            hx::ActiveScript act;
            hx::AsmResult res;
            bool ok = hx::asm_enable(t, script, "selftest", act, res);
            check(ok, std::string("asm_enable: ") + (ok ? "applied" : res.error +
                  " (line " + std::to_string(res.line) + ")"));

            if (ok) {
                // Re-applying the same script must be refused: otherwise the
                // second copy would capture the first detour as its "original".
                std::vector<hx::ActiveScript> activeList;
                activeList.push_back(act);
                hx::ActiveScript dup;
                hx::AsmResult dupRes;
                bool dupOk = hx::asm_enable(t, script, "dup", dup, dupRes, false, &activeList);
                check(!dupOk && dupRes.error.find("already patched") != std::string::npos,
                      "double-patching the same address is refused");
                if (dupOk) hx::asm_disable(t, dup);
            }

            if (ok) {
                // the site must now start with a 5-byte E9 jmp, then a nop
                uint8_t patched[6] = {};
                check(t.read(site, patched, sizeof(patched)), "read patched site");
                check(patched[0] == 0xE9, "site starts with E9 (jmp rel32)");
                check(patched[5] == 0x90, "6th byte is the nop filler");

                int32_t rel = 0;
                memcpy(&rel, patched + 1, 4);
                uintptr_t cave = (uintptr_t)((int64_t)site + 5 + rel);
                bool caveKnown = !act.allocs.empty() && cave == act.allocs[0];
                check(caveKnown, "detour rel32 points at the allocated cave");

                // the cave must hold: mov [rcx+0x14],999 | original 6 bytes | jmp back
                uint8_t cb[32] = {};
                if (t.read(cave, cb, sizeof(cb))) {
                    // mov dword ptr [rcx+14], 999 => C7 41 14 E7 03 00 00
                    bool movOk = cb[0] == 0xC7 && cb[1] == 0x41 && cb[2] == 0x14 &&
                                 cb[3] == 0xE7 && cb[4] == 0x03 && cb[5] == 0x00 && cb[6] == 0x00;
                    check(movOk, "cave holds the assembled mov [rcx+14], 999");
                    bool dbOk = memcmp(cb + 7, orig, 6) == 0;
                    check(dbOk, "cave holds the original instruction bytes (db)");
                    check(cb[13] == 0xE9, "cave ends with a jmp back");
                    int32_t rel2 = 0;
                    memcpy(&rel2, cb + 14, 4);
                    uintptr_t back = (uintptr_t)((int64_t)cave + 13 + 5 + rel2);
                    check(back == site + 6, "jmp back targets returnhere (site+6)");
                } else {
                    check(false, "read cave bytes");
                }

                hx::asm_disable(t, act);
                uint8_t after[6] = {};
                check(t.read(site, after, sizeof(after)), "read site after Disable");
                check(memcmp(after, orig, 6) == 0, "Disable restored the original bytes exactly");

                MEMORY_BASIC_INFORMATION mbi{};
                SIZE_T q = VirtualQuery((LPCVOID)cave, &mbi, sizeof(mbi));
                check(q != 0 && mbi.State == MEM_FREE, "Disable freed the code cave");
            }
            t.free_exec(site);
        }

        // a bad script must fail cleanly with a message, not crash
        {
            hx::ActiveScript act2;
            hx::AsmResult res2;
            bool bad = hx::asm_enable(t, "[ENABLE]\nnewmem:\n  frobnicate rax\n", "bad", act2, res2);
            check(!bad && !res2.error.empty(), "a bad instruction reports an error instead of crashing");
        }
        {
            hx::ActiveScript act3;
            hx::AsmResult res3;
            bool bad = hx::asm_enable(t, "[ENABLE]\n  mov rax, 1\n", "noorigin", act3, res3);
            check(!bad && !res3.error.empty(), "missing origin line is rejected");
        }
        {
            hx::ActiveScript act;
            hx::AsmResult res;
            check(!hx::asm_enable(t, "[ENABLE]\nassert(0x10000, 90)\n", "assert", act, res) &&
                  res.error.find("unsupported directive: assert") != std::string::npos,
                  "unsupported assertion directives are refused, never silently ignored");
        }

        // ── kind=2 script cheat: the exported-trainer path ──
        // A cave script must survive the .hexforge round trip and then arm and
        // disarm as a trainer cheat, because that is how it ships to a user.
        {
            uintptr_t site = t.alloc_exec(0, 0x1000);
            if (site) {
                const uint8_t seed[8] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
                t.write(site, seed, sizeof(seed));
                char script[1024];
                snprintf(script, sizeof(script),
                         "[ENABLE]\n"
                         "alloc(newmem, 256, 0x%llX)\n"
                         "label(returnhere)\n"
                         "newmem:\n"
                         "  pushad\n"
                         "  mov [rcx+14], 999\n"
                         "  popad\n"
                         "  db 11 22 33 44 55 66 77 88\n"
                         "  jmp returnhere\n"
                         "0x%llX:\n"
                         "  jmp newmem\n"
                         "  nop\n"
                         "  nop\n"
                         "  nop\n"
                         "returnhere:\n"
                         "[DISABLE]\n",
                         (unsigned long long)site, (unsigned long long)site);

                hx::TrainerDoc doc;
                doc.title = "selftest";
                doc.target = "none.exe";
                hx::Cheat sc;
                sc.kind = 2;
                sc.script = script;
                snprintf(sc.label, sizeof(sc.label), "cave cheat");
                doc.cheats.push_back(sc);

                std::string text = hx::serialize_trainer(doc);
                hx::TrainerDoc back;
                bool parsed = hx::parse_trainer(text, back) && back.cheats.size() == 1;
                check(parsed, "kind=2 cheat survives serialize/parse");
                check(parsed && back.cheats[0].kind == 2 &&
                          back.cheats[0].script == std::string(script),
                      "kind=2 script round-trips byte-for-byte (newlines escaped)");

                if (parsed) {
                    std::string perr;
                    bool armed = hx::apply_patch_cheat(t, back.cheats[0], true, &perr);
                    check(armed, std::string("kind=2 cheat arms") + (armed ? "" : ": " + perr));
                    if (armed) {
                        uint8_t head = 0;
                        t.read(site, &head, 1);
                        check(head == 0xE9, "kind=2 cheat installed the detour");

                        // arming a second cheat on the same site must be refused
                        hx::Cheat dup = back.cheats[0];
                        dup.rtApplied = false;
                        dup.rtScript = hx::ActiveScript{};
                        std::vector<hx::ActiveScript> busy = hx::armed_code_patches(back.cheats);
                        std::string derr;
                        bool dok = hx::apply_patch_cheat(t, dup, true, &derr, &busy);
                        check(!dok && derr.find("already patched") != std::string::npos,
                              "a second cheat on the same site is refused");
                        if (dok) hx::apply_patch_cheat(t, dup, false);

                        hx::apply_patch_cheat(t, back.cheats[0], false);
                        uint8_t after[8] = {};
                        t.read(site, after, sizeof(after));
                        check(memcmp(after, seed, sizeof(seed)) == 0,
                              "kind=2 cheat disarm restored the original bytes");
                        check(!back.cheats[0].rtApplied, "kind=2 cheat clears its applied state");
                    }
                }
                t.free_exec(site);
            }
        }
    }

    // Pointer cheats use the same shared path in both binaries. Simulate an
    // object's relocation and missing roots without touching a game process.
    {
        struct Values { int64_t large; int32_t ammo; float health; } first{0, 12, 1.5f}, second{0, 30, 2.5f};
        struct Node { uintptr_t padding; Values* values; } a{0, &first}, b{0, &second};
        static Node* root = nullptr;
        root = &a;
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring module = exe;
        module = module.substr(module.find_last_of(L"\\/") + 1);
        hx::Cheat c;
        c.kind = 3;
        c.type = 2;
        c.freeze = true;
        c.pointer.module = module;
        c.pointer.module_offset = (uintptr_t)&root - (uintptr_t)GetModuleHandleW(nullptr);
        c.pointer.offsets = { (int64_t)offsetof(Node, values), (int64_t)offsetof(Values, ammo) };
        c.addr = (uintptr_t)&first.ammo; // deliberately poison the obsolete-address fallback
        snprintf(c.value, sizeof(c.value), "777");
        check(hx::resolve_value_address(t, c) == (uintptr_t)&first.ammo,
              "pointer cheat resolves a module-relative, two-hop path");
        check(hx::apply_value_cheat(t, c, true) && first.ammo == 777,
              "pointer cheat freezes the resolved value");
        root = &b;
        snprintf(c.value, sizeof(c.value), "888");
        check(hx::apply_value_cheat(t, c, true) && second.ammo == 888 && first.ammo == 777,
              "pointer cheat follows a relocated object without writing the old address");
        root = nullptr;
        check(!hx::apply_value_cheat(t, c, true) && !c.rtAddr && !c.rtError.empty() && second.ammo == 888,
              "null pointer root pauses writes and clears the cached endpoint");
        root = &b;
        b.values = nullptr;
        check(!hx::apply_value_cheat(t, c) && first.ammo == 777 && second.ammo == 888,
              "null intermediate pointer never falls back to the old address");
        b.values = &second;
        snprintf(c.value, sizeof(c.value), "999");
        check(hx::apply_value_cheat(t, c, true) && second.ammo == 999,
              "pointer freeze resumes automatically when the path returns");
        c.freezeMode = 1;
        second.ammo = 150;
        snprintf(c.value, sizeof(c.value), "100");
        check(hx::apply_value_cheat(t, c, true) && second.ammo == 150,
              "pointer floor freeze permits increases above the floor");
        second.ammo = 20;
        check(hx::apply_value_cheat(t, c, true) && second.ammo == 100,
              "pointer floor freeze restores values below the floor");
        c.freezeMode = 2;
        second.ammo = 20;
        check(hx::apply_value_cheat(t, c, true) && second.ammo == 20,
              "pointer cap freeze permits values below the cap");
        second.ammo = 150;
        check(hx::apply_value_cheat(t, c, true) && second.ammo == 100,
              "pointer cap freeze limits values above the cap");
        c.mode = 1;
        snprintf(c.value, sizeof(c.value), "200");
        check(hx::apply_value_cheat(t, c) && second.ammo == 200,
              "pointer Set-once writes independently of freeze mode");
        root = (Node*)((uintptr_t)&b.values + 8);
        c.pointer.offsets[0] = -8;
        check(hx::resolve_value_address(t, c) == (uintptr_t)&second.ammo,
              "pointer resolver supports signed negative offsets");
        root = &b;
        c.pointer.offsets[0] = (int64_t)offsetof(Node, values);
        hx::PtrChain bad = c.pointer;
        bad.offsets[0] = INT64_MAX;
        check(t.resolve_chain(bad) == 0, "pointer resolver rejects unreachable positive offsets");
        bad.offsets[0] = INT64_MIN;
        check(t.resolve_chain(bad) == 0, "pointer resolver rejects subtraction underflow");
        bad = c.pointer;
        bad.module_offset = SIZE_MAX;
        check(t.resolve_chain(bad) == 0, "pointer root must be inside the loaded module");
        bad = c.pointer;
        bad.module = L"hexforge-no-such-module.dll";
        check(t.resolve_chain(bad) == 0, "missing pointer module is unresolved");
        bad = c.pointer;
        for (auto& ch : bad.module) ch = (wchar_t)towupper(ch);
        check(t.resolve_chain(bad) == (uintptr_t)&second.ammo, "pointer module names are case-insensitive");
        c.type = 3;
        c.pointer.offsets.back() = (int64_t)offsetof(Values, large);
        snprintf(c.value, sizeof(c.value), "9223372036854775806");
        check(hx::apply_value_cheat(t, c) && second.large == INT64_MAX - 1,
              "pointer int64 Set preserves all bits without a double round-trip");
        snprintf(c.value, sizeof(c.value), "9223372036854775808");
        check(!hx::apply_value_cheat(t, c) && second.large == INT64_MAX - 1,
              "out-of-range pointer value is refused without writing");
        c.type = 4;
        c.pointer.offsets.back() = (int64_t)offsetof(Values, health);
        snprintf(c.value, sizeof(c.value), "7.5");
        check(hx::apply_value_cheat(t, c) && second.health == 7.5f, "pointer float Set uses the selected type");
        snprintf(c.value, sizeof(c.value), "not-a-number");
        check(!hx::apply_value_cheat(t, c) && second.health == 7.5f,
              "malformed pointer value is refused without writing");
        c.type = 2;
        c.pointer.offsets = { -8, (int64_t)offsetof(Values, ammo) };
        c.mode = 0;
        c.hotkey = VK_F3;
        c.freezeMode = 1;
        snprintf(c.label, sizeof(c.label), "pointer ammo");
        snprintf(c.value, sizeof(c.value), "100");
        hx::TrainerDoc doc;
        doc.cheats.push_back(c);
        std::string serialized = hx::serialize_trainer(doc);
        hx::TrainerDoc loaded;
        bool parsed = hx::parse_trainer(serialized, loaded) && loaded.cheats.size() == 1;
        check(parsed && loaded.cheats[0].kind == 3 && loaded.cheats[0].pointer.module == c.pointer.module &&
              loaded.cheats[0].pointer.module_offset == c.pointer.module_offset && loaded.cheats[0].pointer.offsets == c.pointer.offsets,
              "pointer cheat round-trips root, module and signed hops through .hexforge");
        check(parsed && !loaded.cheats[0].addr && !loaded.cheats[0].rtAddr && loaded.cheats[0].freeze &&
              loaded.cheats[0].hotkey == VK_F3 && loaded.cheats[0].freezeMode == 1,
              "pointer serialization preserves settings but never cached addresses");
        std::wstring exported = exe_dir() + L"hexforge-selftest-pointer.exe";
        bool embedded = CopyFileW((exe_dir() + L"hexforge_trainer.exe").c_str(), exported.c_str(), FALSE) &&
                        hx::append_trainer_overlay(exported, doc);
        hx::TrainerDoc embeddedDoc;
        bool extracted = embedded && hx::read_embedded_trainer(embeddedDoc, exported);
        check(extracted && embeddedDoc.cheats.size() == 1 && embeddedDoc.cheats[0].kind == 3,
              "exported trainer overlay includes pointer cheats");
        check(extracted && embeddedDoc.cheats[0].pointer.offsets == c.pointer.offsets &&
              embeddedDoc.cheats[0].pointer.module_offset == c.pointer.module_offset,
              "exported pointer path survives binary overlay extraction");
        DeleteFileW(exported.c_str());
        std::vector<hx::Cheat> reset = { c };
        hx::reset_code_cheat_state(reset);
        check(!reset[0].rtAddr && reset[0].freeze && reset[0].rtError.empty(),
              "process-state reset keeps pointer freeze enabled and discards stale status");
        const char* invalidPaths[] = {
            "module.dll|GG|0", "module.dll|0|", "module.dll|0|8,,4", "module.dll|0|8,trailing",
            "module.dll|0|FFFFFFFFFFFFFFFFF", "module.dll|0|0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0"
        };
        for (const char* fields : invalidPaths) {
            hx::TrainerDoc rejected;
            check(!hx::parse_trainer(std::string("HEXFORGE1\nbad|DEAD|2|9|1|0|0||0|3|||") + fields + "\n", rejected)
                  && rejected.cheats.empty(), "malformed pointer fields reject the document, not a fallback value cheat");
        }
        hx::TrainerDoc legacy;
        check(hx::parse_trainer("HEXFORGE1\nlegacy|10000|2|7|0|0|0||0|0|\n", legacy) &&
              legacy.cheats.size() == 1 && legacy.cheats[0].kind == 0 && legacy.cheats[0].pointer.offsets.empty(),
              "legacy eleven-field trainer documents remain readable");
        root = nullptr;
    }

    // asm_block assembles plain lines
    {
        std::vector<uint8_t> bytes;
        hx::AsmResult r;
        bool ok = hx::asm_block("nop\nret\n", 0x140001000ULL, bytes, r);
        check(ok && bytes.size() == 2 && bytes[0] == 0x90 && bytes[1] == 0xC3, "asm_block: nop+ret");
        check(!hx::asm_block("mov eax, [0x100000000]", 0x140001000ULL, bytes, r),
              "asm_block propagates a rejected memory encoding");
        check(!hx::asm_block("jmp 0x240001005", 0x140001000ULL, bytes, r),
              "asm_block propagates an out-of-range branch");
    }
    {
        hx::ActiveScript owner;
        owner.name = "cave owner";
        owner.restore.push_back({0x10000, std::vector<uint8_t>(8, 0x90)});
        std::vector<hx::ActiveScript> busy = { owner };
        check(!hx::patch_conflict(0x10004, 1, busy).empty(), "NOP overlap guard refuses bytes owned by a cave");
        check(hx::patch_conflict(0x10008, 1, busy).empty(), "adjacent code patches do not falsely overlap");
        for (const char* value : { "0", "-1", "17", "999", "garbage", "5trailing" }) {
            hx::Cheat nop;
            nop.kind = 1;
            snprintf(nop.value, sizeof(nop.value), "%s", value);
            std::string error;
            check(!hx::apply_patch_cheat(t, nop, true, &error) && !nop.rtApplied &&
                  error.find("NOP length") != std::string::npos,
                  "invalid NOP length is refused before scanning or writing");
        }
        volatile uint8_t site = 0xCC;
        hx::Cheat applied;
        applied.kind = 1;
        applied.rtAddr = (uintptr_t)&site;
        applied.rtOrigLen = 1;
        applied.rtOrig[0] = 0x90;
        applied.rtApplied = true;
        snprintf(applied.value, sizeof(applied.value), "999");
        check(hx::apply_patch_cheat(t, applied, false) && site == 0x90 && !applied.rtApplied,
              "NOP Disable uses captured length even if the edited count is invalid");
    }

    // ── cave relocation safety ──
    // A relative branch copied byte-for-byte into a cave would jump to the
    // wrong place. It must be re-emitted with an absolute target.
    {
        const uint8_t code[] = { 0xE8, 0x00, 0x10, 0x00, 0x00,   // call rel32 +0x1000
                                 0x48, 0x89, 0xC8 };             // mov rax, rcx
        const uintptr_t at = 0x140001000ULL;
        int reloc = 0, unsafe = 0;
        std::string body = relocate_block(at, code, (int)sizeof(code), reloc, unsafe);
        check(reloc == 1 && unsafe == 0, "relocate_block: relative branch rewritten, nothing flagged");
        check(body.find("call 0x140002005") != std::string::npos,
              "relocate_block: branch re-emitted with its absolute target");
        check(body.find("db 48 89 C8") != std::string::npos,
              "relocate_block: position-independent bytes kept as db");
        std::vector<hx::ModuleEntry> modules = { { L"game.exe", 0x140000000ULL, 0x10000 } };
        std::string portable = relocate_block(at, code, (int)sizeof(code), reloc, unsafe, &modules);
        check(portable.find("call \"game.exe\"+0x2005") != std::string::npos,
              "generated branch targets stay module-relative for exported trainers");

        // the rewritten line must still reach the SAME target from a new address
        std::vector<uint8_t> enc;
        hx::AsmResult r;
        if (hx::asm_block("call 0x140002005", 0x140100000ULL, enc, r) && enc.size() == 5) {
            int32_t rel = 0;
            memcpy(&rel, enc.data() + 1, 4);
            uintptr_t landed = (uintptr_t)(0x140100000ULL + 5 + (int64_t)rel);
            check(enc[0] == 0xE8 && landed == 0x140002005ULL,
                  "relocated branch still reaches the original target from the cave");
        } else {
            check(false, "relocated branch re-assembles");
        }
    }
    // RIP-relative operands cannot be moved by re-encoding: they must be flagged.
    {
        const uint8_t code[] = { 0x48, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00 };  // mov rax,[rip+0]
        int reloc = 0, unsafe = 0;
        std::string body = relocate_block(0x140001000ULL, code, (int)sizeof(code), reloc, unsafe);
        check(unsafe == 1, "relocate_block: RIP-relative operand flagged as unsafe to move");
        check(body.find("UNSAFE TO MOVE") != std::string::npos,
              "relocate_block: RIP-relative warning is written into the script");
        std::vector<uint8_t> bytes;
        hx::AsmResult res;
        check(!hx::asm_block(body, 0x140100000ULL, bytes, res),
              "RIP-relative template is blocked until explicitly rewritten");
    }
    // A branch that targets inside the patched region is called out. (A branch to
    // exactly addr+len is the normal "jump past the patch" and stays silent.)
    {
        const uint8_t code[] = { 0xEB, 0x02, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };  // jmp +2
        int reloc = 0, unsafe = 0;
        std::string body = relocate_block(0x140001000ULL, code, (int)sizeof(code), reloc, unsafe);
        check(unsafe == 1 && body.find("inside the patched region") != std::string::npos,
              "relocate_block: branch into the patched region is called out");
        std::vector<uint8_t> bytes;
        hx::AsmResult res;
        check(!hx::asm_block(body, 0x140100000ULL, bytes, res),
              "branch into overwritten code cannot silently enable");
    }
    {
        const uint8_t code[] = { 0xEB, 0x06, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };  // jmp to addr+8
        int reloc = 0, unsafe = 0;
        relocate_block(0x140001000ULL, code, (int)sizeof(code), reloc, unsafe);
        check(unsafe == 0, "relocate_block: a branch to the return point is not flagged");
    }

    // Failed restoration must retain the undo records and every cave. Use a
    // decommitted trailing page so restoration fails without relying on timing.
    {
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        size_t page = si.dwPageSize;
        uintptr_t site = t.alloc_exec(0, page * 2);
        uintptr_t cave = t.alloc_exec(site, page);
        check(site && cave, "restore-failure test allocates its scratch pages");
        if (site && cave) {
            hx::ActiveScript act;
            act.pid = t.pid();
            act.allocs = { cave };
            act.restore.push_back({ site, std::vector<uint8_t>(page + 5, 0x90) });
            const uint8_t detour[] = { 0xE9, 0, 0, 0, 0 };
            t.write(site, detour, sizeof(detour));
            check(VirtualFree((void*)(site + page), page, MEM_DECOMMIT) != FALSE,
                  "restore-failure test decommits a trailing page");
            std::string error;
            check(!hx::asm_disable(t, act, &error) && !error.empty() && !act.restore.empty(),
                  "failed Disable retains restoration state and reports the failure");
            MEMORY_BASIC_INFORMATION mbi{};
            VirtualQuery((void*)cave, &mbi, sizeof(mbi));
            check(act.allocs.size() == 1 && mbi.State == MEM_COMMIT,
                  "failed Disable never frees a potentially reachable cave");
            bool recommitted = VirtualAlloc((void*)(site + page), page, MEM_COMMIT, PAGE_EXECUTE_READWRITE) != nullptr;
            check(recommitted && hx::asm_disable(t, act, &error) && act.restore.empty() && act.allocs.empty(),
                  "Disable can be retried after restoration becomes possible");
            if (!act.allocs.empty()) t.free_exec(cave);
        } else if (cave) t.free_exec(cave);
        if (site) t.free_exec(site);
    }

    // ── pointer map (.ptrmap) round trip ──
    // The cross-session workflow depends on this: scan -> save -> restart the
    // game -> load -> revalidate. A negative hop is included because writing it
    // as hex and reading it back is easy to get wrong.
    {
        App tmp;
        hx::PtrChain c1;
        c1.module = L"re3.exe";
        c1.module_offset = 0x1FC2204;
        c1.offsets = { 0x18, -0x40, 0x14 };
        hx::PtrChain c2;
        c2.module = L"some.dll";
        c2.module_offset = 0xABCD;
        c2.offsets = { 0x8 };
        tmp.ptrChains = { c1, c2 };
        tmp.ptrScanTarget = 0x7FF712345678ULL;

        std::string path = w2u(exe_dir()) + "hexforge-selftest.ptrmap";
        bool saved = save_ptrmap(tmp, path);
        check(saved, "ptrmap saves");

        App back;
        bool loaded = saved && load_ptrmap(back, path);
        check(loaded && back.ptrChains.size() == 2, "ptrmap loads every chain");
        if (loaded && back.ptrChains.size() == 2) {
            check(back.ptrChains[0].module == L"re3.exe" &&
                      back.ptrChains[0].module_offset == 0x1FC2204 &&
                      back.ptrChains[0].offsets == std::vector<int64_t>({0x18, -0x40, 0x14}),
                  "ptrmap round-trips module, offset and a negative hop");
            check(back.ptrScanTarget == 0x7FF712345678ULL, "ptrmap round-trips the target address");
        }
        DeleteFileA(path.c_str());
    }

    // ── SIMD scanner equivalence ──
    // The AVX2 fast path must never change a scan outcome. Prove it against the
    // scalar reference on every build rather than trusting the intrinsics.
    {
        std::string detail;
        bool agree = hx::scan_paths_agree(detail);
        check(agree, "SIMD scan path matches the scalar path exactly" +
                         (detail.empty() ? std::string() : "  [" + detail + "]"));
    }

    // ── struct dissector ──
    // Analyze must recognise the two field kinds that matter most (a real
    // pointer and a float), and a saved layout must come back intact.
    {
        static struct SynthObj { void* p; float f; int32_t i; } obj;
        obj.p = &obj;
        obj.f = 1.5f;
        obj.i = 42;

        App tmp;
        std::string e;
        if (tmp.target.attach(GetCurrentProcessId(), e)) {
            tmp.modules = tmp.target.modules();
            tmp.structRows = 2;
            struct_analyze(tmp, (uintptr_t)&obj);

            bool okPtr = !tmp.structFields.empty() && tmp.structFields[0].offset == 0 &&
                         strcmp(kFieldTypes[tmp.structFields[0].type].name, "pointer") == 0;
            check(okPtr, "struct analyze: a real pointer is typed as pointer");

            bool okFloat = false, okInt = false;
            for (const auto& f : tmp.structFields) {
                if (f.offset == 8) okFloat = strcmp(kFieldTypes[f.type].name, "float") == 0;
                if (f.offset == 12) okInt = strcmp(kFieldTypes[f.type].name, "int32") == 0;
            }
            check(okFloat, "struct analyze: a float is typed as float");
            check(okInt, "struct analyze: a small integer stays int32");

            // live value read-back through the field formatter
            size_t fi = 0;
            for (size_t k = 0; k < tmp.structFields.size(); ++k)
                if (tmp.structFields[k].offset == 8) fi = k;
            std::string shown = struct_field_text(tmp, (uintptr_t)&obj + 8, tmp.structFields[fi].type);
            check(shown.rfind("1.5", 0) == 0, "struct field formatter reads the live float");

            // write-back
            struct_write_field(tmp, (uintptr_t)&obj + 12, field_type_by_name("int32"), "777");
            check(obj.i == 777, "struct field write pokes the target value");
        } else {
            check(false, "struct test: attach to self");
        }

        // layout save/load round trip
        App lay;
        StructField a{};
        a.offset = 0x14;
        a.type = field_type_by_name("float");
        snprintf(a.name, sizeof(a.name), "health");
        StructField b{};
        b.offset = 0x20;
        b.type = field_type_by_name("pointer");
        snprintf(b.name, sizeof(b.name), "owner");
        lay.structFields = { a, b };
        lay.structClass = "Player";

        std::string path = w2u(exe_dir()) + "hexforge-selftest.hxs";
        bool saved = save_struct_layout(lay, path);
        check(saved, "struct layout saves");
        App back2;
        bool loaded = saved && load_struct_layout(back2, path);
        check(loaded && back2.structFields.size() == 2, "struct layout loads every field");
        if (loaded && back2.structFields.size() == 2) {
            check(back2.structFields[0].offset == 0x14 &&
                      strcmp(kFieldTypes[back2.structFields[0].type].name, "float") == 0 &&
                      strcmp(back2.structFields[0].name, "health") == 0,
                  "struct layout round-trips offset, type name and field name");
            check(back2.structClass == "Player", "struct layout round-trips the class name");
        }
        DeleteFileA(path.c_str());
    }

    char tail[128];
    snprintf(tail, sizeof(tail), "\n%d failed\n", fails);
    rep += tail;

    std::wstring path = exe_dir() + L"hexforge-selftest.txt";
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"wb") == 0 && f) {
        fwrite(rep.data(), 1, rep.size(), f);
        fclose(f);
    }
    return fails;
}

// ── entry point ──────────────────────────────────────────────────────────────
int APIENTRY wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    install_logging();

    if (wcsstr(GetCommandLineW(), L"--selftest")) return run_selftest();

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(101));
    wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"HexforgeToolWnd";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Hexforge", WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, 1240, 820, nullptr, nullptr, hInst, nullptr);
    g_hwnd = hwnd;
    if (!CreateDeviceD3D(hwnd)) {
        CleanupDeviceD3D();
        UnregisterClassW(wc.lpszClassName, hInst);
        return 1;
    }
    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    StyleHexforge();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_ctx);

    App app;
    g_app = &app;
    load_settings(app);
    StyleHexforge(app.accent);
    hx::enable_debug_privilege();
    app.refreshProcs();
    app.addlog("Hexforge ready. Rights: " + std::string(hx::is_elevated() ? "elevated" : "standard"));

    bool running = true;
    while (running) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) running = false;
        }
        if (!running) break;

        if (app.hotkeysDirty) { sync_hotkeys(app); app.hotkeysDirty = false; }

        if (g_resizeW && g_resizeH) {
            CleanupRTV();
            g_swap->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeW = g_resizeH = 0;
            CreateRTV();
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        drawUI(app);
        ImGui::Render();

        const float clear[4] = { 0.02f, 0.03f, 0.05f, 1.0f };
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0);
    }

    app.scanCancel = true;
    if (app.scanThread.joinable()) app.scanThread.join();
    app.ptrCancel = true;
    if (app.ptrThread.joinable()) app.ptrThread.join();
    for (int i = 0; i < 64; ++i) UnregisterHotKey(g_hwnd, HK_BASE + i);

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, hInst);
    return 0;
}
