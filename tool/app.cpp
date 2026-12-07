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
#include "struct_codegen.hpp"
#include "xref_index.hpp"
#include "trainer_layout.hpp"
#include "signature.hpp"
#include "recipe.hpp"
#include "ct_import.hpp"
#include "ct_tree.hpp"
#include "hook_expr.hpp"
#include "lua_text.hpp"
#include "mod_packager.hpp"
#include "brand.hpp"
#include "../tests/test_trainer.hpp"
#include "../tests/test_backend.hpp"
#include "../tests/test_debug_controller.hpp"
#include "../tests/test_debugger_native.hpp"

#include <Zydis/Zydis.h>
#include <dbghelp.h>
#include <commdlg.h>
#include <shellapi.h>

#include "imgui.h"
#include "imgui_internal.h"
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
#include <cctype>
#include <climits>
#include <cmath>
#include <memory>
#include <new>
#include <string_view>

// ── D3D11 plumbing ───────────────────────────────────────────────────────────
static ID3D11Device*            g_device = nullptr;
static ID3D11DeviceContext*     g_ctx = nullptr;
static IDXGISwapChain*          g_swap = nullptr;
static ID3D11RenderTargetView*  g_rtv = nullptr;
static UINT                     g_resizeW = 0, g_resizeH = 0;

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// ── logging + crash handling ─────────────────────────────────────────────────
static std::wstring widen(const std::string& s);   // defined with the path helpers
struct App;
static void save_settings(struct App& app);        // defined with the settings tab
static std::string read_whole_file(const std::wstring& path);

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
static const int HK_AUTOTRACK_BASE = 0xC000;
static const int kAutoTrackSteps = 3;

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

static bool prepare_app_close() noexcept;

static LRESULT WINAPI WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    switch (msg) {
        case WM_SIZE:
            if (wp != SIZE_MINIMIZED) { g_resizeW = LOWORD(lp); g_resizeH = HIWORD(lp); }
            return 0;
        case WM_HOTKEY:
            on_hotkey(wp);
            return 0;
        case WM_CLOSE:
            if (prepare_app_close()) DestroyWindow(hwnd);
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

static bool input_error(std::string* error, const std::string& message) {
    if (error) *error = message;
    return false;
}

static std::string_view trim_input(std::string_view s) {
    while (!s.empty() && isspace((unsigned char)s.front())) s.remove_prefix(1);
    while (!s.empty() && isspace((unsigned char)s.back())) s.remove_suffix(1);
    return s;
}

static bool text_equal_ci(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (tolower((unsigned char)a[i]) != tolower((unsigned char)b[i])) return false;
    return true;
}

static bool decode_utf8(std::string_view text, std::wstring& out) {
    if (text.empty() || text.size() > INT_MAX || text.find('\0') != std::string_view::npos) return false;
    int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(), nullptr, 0);
    if (!count) return false;
    std::wstring staged((size_t)count, 0);
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(), staged.data(), count) != count) return false;
    out.swap(staged);
    return true;
}

static bool process_name_equal(std::string_view a, std::string_view b) {
    std::wstring wa, wb;
    return decode_utf8(a, wa) && decode_utf8(b, wb) &&
           CompareStringOrdinal(wa.data(), (int)wa.size(), wb.data(), (int)wb.size(), TRUE) == CSTR_EQUAL;
}

static bool fits_ui_text(std::string_view text, size_t capacity) {
    return text.size() < capacity && text.find('\0') == std::string_view::npos;
}

static bool ui_buffer_text(const char* buffer, size_t capacity, std::string_view& out) {
    const char* end = (const char*)memchr(buffer, 0, capacity);
    if (!end) return false;
    out = std::string_view(buffer, (size_t)(end - buffer));
    return true;
}

template<size_t N>
static bool copy_ui_text(char (&buffer)[N], std::string_view text) {
    if (!fits_ui_text(text, N)) return false;
    if (!text.empty()) memmove(buffer, text.data(), text.size());
    buffer[text.size()] = 0;
    return true;
}

// Check the one-past end as well as the starting address, before any memory IO.
static bool checked_span(uintptr_t base, size_t offset, size_t extent, uintptr_t& out) {
    if (!base || !extent || offset > UINTPTR_MAX - base) return false;
    uintptr_t address = base + offset;
    if (extent > UINTPTR_MAX - address) return false;
    out = address;
    return true;
}

static bool parse_hex_uint(std::string_view text, uint64_t& out) {
    text = trim_input(text);
    if (text.empty() || text.front() == '+' || text.front() == '-') return false;
    return hx::parse_uint64(text, 16, out);
}

// Walk complete physical rows, including the final row without a newline.
template<class Row>
static bool parse_text_rows(std::string_view text, size_t maxText, size_t maxRows,
                            size_t maxRowBytes, Row&& row, std::string* error) {
    if (text.size() > maxText) return input_error(error, "text exceeds the file budget");
    if (text.find('\0') != std::string_view::npos) return input_error(error, "embedded NUL in text");
    size_t pos = 0, line = 0;
    while (pos < text.size()) {
        if (++line > maxRows) return input_error(error, "too many physical rows");
        size_t end = text.find('\n', pos);
        if (end == std::string_view::npos) end = text.size();
        std::string_view s = text.substr(pos, end - pos);
        pos = end == text.size() ? end : end + 1;
        if (s.size() > maxRowBytes) return input_error(error, "physical row exceeds the byte budget");
        if (!s.empty() && s.back() == '\r') s.remove_suffix(1);
        if (s.find('\r') != std::string_view::npos)
            return input_error(error, "embedded carriage return in a row");
        if (!row(s)) {
            if (error) *error = "line " + std::to_string(line) + ": " + *error;
            return false;
        }
    }
    return true;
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

static int field_type_by_name(std::string_view n) {
    for (int i = 0; i < kFieldTypeCount; ++i)
        if (text_equal_ci(kFieldTypes[i].name, n)) return i;
    return -1;
}

static bool valid_field_type(int type) { return type >= 0 && type < kFieldTypeCount; }

static bool struct_field_span(uintptr_t base, int offset, int type, uintptr_t& address) {
    return valid_field_type(type) && offset >= 0 &&
           checked_span(base, (size_t)offset, (size_t)kFieldTypes[type].size, address);
}

// Only these six interpretations have an exact representation in TrainerDoc.
static bool struct_trainer_type(int type, int& out, std::string* error = nullptr) {
    if (!valid_field_type(type)) return input_error(error, "invalid Struct field type");
    for (int i = 0; i < 6; ++i) {
        if (!strcmp(kFieldTypes[type].name, hx::scan_type_name(i))) { out = i; return true; }
    }
    return input_error(error, std::string("Trainer does not support the exact Struct type ") +
                              kFieldTypes[type].name);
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
    // Worker threads must not touch scanStatus (a std::string the UI reads every
    // frame): that is a heap race that can abort the process. Workers publish the
    // count here; the UI thread formats the status from it.
    std::atomic<size_t> scanResultCount{0};
    std::atomic<bool> scanResultCancelled{false};
    std::atomic<bool> scanJustFinished{false};   // UI thread formats the status
    bool hasScanned = false;

    // live single-address write (poke) opened from a scanner result
    uintptr_t editAddr = 0;
    hx::ScanType editType = hx::ScanType::I32;
    uint32_t editPid = 0;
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
    // Revalidation job: pinned session, cancellable, explicit outcome. Separate
    // from the scan worker so a scan and a revalidation cannot both own the UI.
    std::thread ptrRevalThread;
    std::atomic<bool> ptrRevalidating{false};
    std::atomic<bool> ptrRevalCancel{false};
    std::atomic<float> ptrRevalProgress{0.0f};
    std::mutex ptrRevalMtx;
    std::vector<uintptr_t> ptrRevalPending;
    hx::RevalidateReport ptrRevalReport;
    std::atomic<bool> ptrRevalDone{false};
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
    struct Patch { uintptr_t addr; std::vector<uint8_t> orig; std::string desc;
                   std::vector<uint32_t> boundaries; uintptr_t cave = 0; };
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

    // Auto Asm runs its AOB/template work on this worker so a large module scan
    // cannot freeze the UI. The UI polls aaDone and publishes the result.
    std::thread aaThread;
    std::atomic<bool> aaRunning{false};
    std::atomic<bool> aaCancel{false};
    std::atomic<float> aaProgress{0.0f};
    std::mutex aaMtx;
    std::atomic<bool> aaDone{false};
    bool aaJobDry = false;
    bool aaJobOk = false;
    int aaJobLine = 0;
    std::string aaJobError;
    std::vector<std::string> aaJobNotes;
    hx::ActiveScript aaJobScript;

    // struct dissector
    char structAddr[32] = "";
    int structRows = 16;             // rows produced by Analyze
    int structStep = 8;              // bytes per analyzed row (4 or 8)
    std::vector<StructField> structFields;
    std::vector<uintptr_t> structBack;   // follow-pointer history
    std::string structClass;             // RTTI class name, when detectable
    std::string structStatus;
    int structEdit = -1;                 // field index being value-edited
    uintptr_t structEditBase = 0;
    uintptr_t structEditAddr = 0;
    int structEditOffset = 0;
    int structEditType = -1;
    uint32_t structEditPid = 0;
    char structEditBuf[128] = "";

    // Trainer window layout editor (Phase F). Column count, button size, accent,
    // and per-cheat order/visibility for the exported trainer UI.
    hx::TrainerLayout layout;
    int layoutCheat = 0;
    bool layoutDirty = false;

    // Replace-instruction editor (Disasm tab). Safe mode analyses flags/stack;
    // advanced bypasses the analysis but still uses thread-stopped writes.
    char replaceAddr[32] = "";
    char replaceCode[512] = "";
    bool replaceAdvanced = false;

    // Module+RVA annotations (labels/comments). Persisted per target executable
    // name so a layout of one game does not leak into another.
    hx::XrefStore xrefs;
    std::vector<std::wstring> xrefStale;   // modules whose recorded build differs
    bool xrefLoaded = false;
    bool xrefAutoLoad = false;   // attach happened; load on next Disasm frame
    char xrefText[hx::XrefStore::kMaxText + 1] = "";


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
    // Find Writes is the only feature that arms a CPU hardware breakpoint (DR0)
    // and therefore the only one exposed to the Windows debug-detach window
    // (LLVM PR #115712). It is opt-in: the operator must acknowledge the
    // documented failure mode before a watch can start.
    bool watchRiskAck = false;
    // Auto-Track: Ctrl+F5/F6/F7 narrow an unknown value without alt-tabbing.
    bool autoTrackArmed = false;
    // Game values (health, ammo) live in heap memory, not inside the main module.
    // Scoping Auto-Track to the module made the first scan miss the value entirely,
    // so a 'decreased' step dropped the candidate set to zero. Scan the whole
    // process's writable memory by default, which is where the values are.
    bool autoTrackMainModule = false;

    // quick watch list (live, not exported)
    std::vector<Cheat> watches;

    // settings
    int accent = 0;              // 0 violet, 1 teal, 2 amber, 3 crimson
    bool settingsLoaded = false;
    // Expert mode: the operator accepted the one-time risk acknowledgement, so
    // newly created advanced features are pre-acknowledged instead of blocked.
    bool expertMode = false;
    bool expertPromptOpen = false;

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
    // Interactive Lua REPL: one-line prompt with history, and a running transcript.
    char luaPrompt[1024] = "";
    std::vector<std::string> luaHistory;
    int luaHistoryIndex = -1;
    std::string luaTranscript;
    int luaErrorLine = 0;
    // Async Lua: evalLua runs on a runtime worker, so a long scan never blocks
    // this UI or trips the 5s RPC watchdog. Pending id 0 = idle.
    uint64_t luaPending = 0;
    uint64_t luaPendingStart = 0;
    std::string luaPendingCode;
    bool luaPendingRepl = false;
    int luaPendingCheat = -1;   // >=0: the reply belongs to this Lua cheat's toggle
    bool luaPendingEnable = false;
    float rtLogHeight = 300.0f;   // resizable Runtime log-stream height
    // Auto-run a saved script when the runtime connects. Persisted in the ini so
    // a permanent cheat script runs on every injection without pasting it.
    char luaScriptPath[MAX_PATH] = "";
    bool luaRunOnConnect = false;
    bool luaAutoRan = false;      // reset on disconnect, fires once per connection
    // Mod packager inputs (Phase F).
    char modManifestPath[MAX_PATH] = "";
    char modEntryPath[MAX_PATH] = "";
    char modOutPath[MAX_PATH] = "";
    std::string modPackageStatus;
    // Editable tree over the most recent .CT import (Phase F).
    hx::CtImportResult ctLastImport;
    hx::CtTreeEditor ctTree;
    bool ctTreeBuilt = false;
    char ctTreeRename[96] = "";
    int ctTreeRenaming = -1;
    // Hook inspector: last snapshot plus a slow poll so a busy hook does not cost
    // an IPC round trip every frame.
    std::string hookInspectJson;
    double hookInspectAt = 0.0;
    // In-game overlay: rows are pushed to the runtime, which draws them over the
    // target; in-game toggles are polled back and applied here.
    bool overlayArmed = false;
    double overlayNextSync = 0.0;
    std::unordered_set<uint32_t> runtimePids;

    std::vector<Cheat> cheats;
    std::string trainerTarget;       // loaded table identity, independent of the current attachment
    char trainerFile[64] = "cheats.hexforge";
    char trainerTitle[64] = "My Trainer";
    char trainerGithub[160] = "https://github.com/SpectralZero/HexForge";
    char trainerDiscord[160] = "";
    char trainerAuthor[64] = "SpectralZero";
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

static void autotrack_step(App& app, int step);   // Auto-Track narrowing step

static hx::ScanType scanTypeOf(int i) { return hx::scan_type_of(i); }
static std::string fmtValueAt(hx::Target& t, uintptr_t addr, hx::ScanType ty) {
    return hx::fmt_value_at(t, addr, ty);
}

static void cancel_scalar_edit(App& app) {
    app.editAddr = 0;
    app.editPid = 0;
    app.editBuf[0] = 0;
    app.wantEditPopup = false;
}

static void cancel_struct_edit(App& app) {
    app.structEdit = -1;
    app.structEditBase = app.structEditAddr = 0;
    app.structEditOffset = 0;
    app.structEditType = -1;
    app.structEditPid = 0;
    app.structEditBuf[0] = 0;
}

static bool valid_scan_type(hx::ScanType type) {
    switch (type) {
        case hx::ScanType::I8: case hx::ScanType::I16: case hx::ScanType::I32:
        case hx::ScanType::I64: case hx::ScanType::F32: case hx::ScanType::F64: return true;
        default: return false;
    }
}

template<class T>
static T unpack_value(const uint8_t* bytes) {
    T value;
    memcpy(&value, bytes, sizeof(value));
    return value;
}

static std::string scalar_edit_text(const hx::Target& target, uintptr_t addr, hx::ScanType type) {
    uintptr_t at = 0;
    uint8_t bytes[8] = {};
    if (!valid_scan_type(type) || !checked_span(addr, 0, hx::type_size(type), at) ||
        !target.read(at, bytes, hx::type_size(type))) return "??";
    char text[64] = {};
    switch (type) {
        case hx::ScanType::I8: snprintf(text, sizeof(text), "%d", unpack_value<int8_t>(bytes)); break;
        case hx::ScanType::I16: snprintf(text, sizeof(text), "%d", unpack_value<int16_t>(bytes)); break;
        case hx::ScanType::I32: snprintf(text, sizeof(text), "%d", unpack_value<int32_t>(bytes)); break;
        case hx::ScanType::I64: snprintf(text, sizeof(text), "%lld", (long long)unpack_value<int64_t>(bytes)); break;
        case hx::ScanType::F32: snprintf(text, sizeof(text), "%.9g", unpack_value<float>(bytes)); break;
        case hx::ScanType::F64: snprintf(text, sizeof(text), "%.17g", unpack_value<double>(bytes)); break;
        default: return "??";
    }
    return text;
}

static void open_scalar_edit(App& app, uintptr_t addr, hx::ScanType type) {
    uintptr_t at = 0;
    if (!valid_scan_type(type) || !checked_span(addr, 0, hx::type_size(type), at)) {
        app.addlog("value edit refused: invalid type or address span");
        return;
    }
    std::string text = scalar_edit_text(app.target, addr, type);
    if (!copy_ui_text(app.editBuf, text)) { app.addlog("value edit refused: text is too long"); return; }
    app.editAddr = addr;
    app.editType = type;
    app.editPid = app.target.pid();
    app.wantEditPopup = true;
}

static bool writeTyped(App& app, uintptr_t addr, hx::ScanType ty, std::string_view text) {
    std::string error;
    bool ok = hx::write_typed(app.target, addr, ty, text, &error);
    char address[32];
    snprintf(address, sizeof(address), "%llX", (unsigned long long)addr);
    app.addlog(ok ? "wrote live " + std::string(address) + " = " + std::string(text)
                  : "value write failed @ " + std::string(address) + ": " + error);
    if (!ok) app.toast("value write failed - see Log");
    return ok;
}

static bool write_scalar_edit(App& app) {
    uintptr_t at = 0;
    if (!app.target.attached() || app.editPid != app.target.pid() || !valid_scan_type(app.editType) ||
        !checked_span(app.editAddr, 0, hx::type_size(app.editType), at)) {
        app.addlog("value write failed: stale target, type, or address context");
        cancel_scalar_edit(app);
        return false;
    }
    if (!writeTyped(app, at, app.editType, app.editBuf)) return false;
    cancel_scalar_edit(app);
    return true;
}

static bool write_scalar_batch(const hx::Target& target, const std::vector<uintptr_t>& addresses,
                               hx::ScanType type, std::string_view text, size_t& successes,
                               size_t& failures, std::string* error = nullptr) {
    successes = failures = 0;
    uint8_t bytes[8] = {};
    if (!valid_scan_type(type)) return input_error(error, "invalid scalar type");
    if (!hx::parse_typed_value(type, text, bytes, error)) return false;
    const size_t size = hx::type_size(type);
    for (uintptr_t address : addresses) {
        uintptr_t at = 0;
        if (checked_span(address, 0, size, at) && target.write(at, bytes, size)) ++successes;
        else ++failures;
    }
    if (failures && error) *error = "one or more address spans or writes failed";
    return true;
}

static bool import_aa_editor(App& app, std::string_view source, std::string_view name,
                             std::string* error = nullptr) {
    auto fail = [&](const std::string& why) {
        app.aaStatus = "editor import failed: " + why;
        app.aaErr = true;
        app.aaErrLine = 0;
        app.addlog(app.aaStatus);
        return input_error(error, why);
    };
    if (!fits_ui_text(source, sizeof(app.aaCode)))
        return fail("source must be NUL-free and at most 65535 bytes (the shared assembler limit remains 1 MiB)");
    if (!fits_ui_text(name, sizeof(app.aaName)))
        return fail("script name must be NUL-free and at most 63 bytes");
    try {
        // Inputs may alias the old editor. Stage both before publishing either.
        std::string nextSource(source), nextName(name);
        copy_ui_text(app.aaCode, nextSource);
        copy_ui_text(app.aaName, nextName);
    } catch (const std::bad_alloc&) { return fail("not enough memory to import the editor text"); }
    app.aaErr = false;
    app.aaErrLine = 0;
    return true;
}

static bool replace_cheat_source(Cheat& cheat, std::string_view source, std::string* error = nullptr) {
    if (cheat.kind != 2) return input_error(error, "not an auto-assembler cheat");
    if (hx::code_cheat_owns_memory(cheat)) return input_error(error, "disable the active or recovery-pending script before replacing its source");
    if (source.size() > hx::kMaxAsmSource || source.find('\0') != std::string_view::npos)
        return input_error(error, "replacement source is over the shared 1 MiB limit or contains NUL");
    try {
        std::string staged(source);
        cheat.script.swap(staged);
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to replace the source"); }
    return true;
}
// Apply a freeze honoring its freeze mode: locked / no-less-than / no-more-than.
static void apply_freeze(App& app, Cheat& c) {
    hx::apply_value_cheat(app.target, c, true);
}

static bool trainer_target_matches(const App& app, std::string* error = nullptr) {
    if (app.trainerTarget.empty()) return true; // legacy table without target metadata
    if (app.target.attached() && process_name_equal(app.trainerTarget, app.attachedName)) return true;
    return input_error(error, "trainer targets " + app.trainerTarget + "; attach that process before applying its cheats");
}

static bool set_cheat_value(App& app, Cheat& c) {
    if (!trainer_target_matches(app, &c.rtError) || !hx::apply_value_cheat(app.target, c)) {
        app.addlog(std::string("set refused: ") + c.label + " - " + c.rtError);
        app.toast("value write refused - see Log");
        return false;
    }
    app.addlog(std::string("set: ") + c.label + " = " + c.value);
    return true;
}

static App* g_app = nullptr;
static HWND g_hwnd = nullptr;
static const int HK_BASE = 0xB000;

static bool prepare_app_close() noexcept {
    if (!g_app) return true;
    try {
    App& app = *g_app;
    // Workers are cancelled/joined outside Target locks before dropping their
    // process lease. A failed cleanup leaves the UI and owner alive for retry.
    app.scanCancel = true;
    app.ptrCancel = true;
    if (app.scanThread.joinable()) app.scanThread.join();
    if (app.ptrThread.joinable()) app.ptrThread.join();
    app.ptrRevalCancel = true;
    if (app.ptrRevalThread.joinable()) app.ptrRevalThread.join();
    app.aaCancel = true;
    if (app.aaThread.joinable()) app.aaThread.join();
    std::string error;
    bool stopped = app.watch.stop(&error);
    if (stopped) stopped = app.target.retry_debugger_cleanup(&error);
    std::string debuggerError = stopped ? std::string() : error;
    bool undone = hx::disable_code_cheats(app.target, app.cheats, &error);
    for (size_t i = app.aaActive.size(); i-- > 0;) {
        std::string why;
        if (hx::asm_disable(app.target, app.aaActive[i], &why))
            app.aaActive.erase(app.aaActive.begin() + i);
        else {
            undone = false;
            if (error.empty()) error = why;
        }
    }
    if (app.target.liveness() == hx::TargetLife::Exited) app.patches.clear();
    else for (size_t i = app.patches.size(); i-- > 0;) {
        const auto& patch = app.patches[i];
        if (app.target.write(patch.addr, patch.orig.data(), patch.orig.size()))
            app.patches.erase(app.patches.begin() + i);
        else {
            undone = false;
            if (error.empty()) error = "Disasm original-byte restoration failed";
        }
    }
    bool recoveriesClean = true;
    for (const auto& recovery : hx::process_activity_recoveries()) {
        std::string why;
        if (!hx::retry_process_activity(recovery.recoveryID, &why)) {
            recoveriesClean = false;
            app.addlog("close delayed: remote execution recovery " + std::to_string(recovery.recoveryID) + " - " + why);
        }
    }
    for (const auto& recovery : hx::orphaned_debugger_recoveries()) {
        std::string why;
        if (!hx::retry_orphaned_debugger_recovery(recovery.recoveryID, &why)) {
            recoveriesClean = false;
            app.addlog("close delayed: retained debugger recovery " + std::to_string(recovery.recoveryID) + " - " + why);
        }
    }
    for (const auto& recovery : hx::orphaned_target_recoveries()) {
        std::string why;
        if (!hx::retry_orphaned_target_recovery(recovery.recoveryID, &why)) {
            recoveriesClean = false;
            app.addlog("close delayed: retained target recovery " + std::to_string(recovery.recoveryID) + " - " + why);
        }
    }
    if (!stopped) {
        app.addlog("close delayed: debugger recovery remains owned - " + debuggerError);
        app.toast("close delayed - retry debugger cleanup");
        return false;
    }
    if (!undone) {
        app.addlog("close delayed: code undo remains owned - " + error);
        app.toast("close delayed - retry code undo");
        return false;
    }
    if (!recoveriesClean) {
        app.toast("close delayed - retained recovery needs cleanup");
        return false;
    }
    if (!app.target.detach(&error)) {
        // A Retired cave (bytes restored, code cave memory retained) cannot be
        // discarded on a live detach by design: its memory is freed only when the
        // exact target exits. Rather than block the operator forever, allow the app
        // to close. The Target destructor orphans the retained record, and the cave
        // memory stays allocated inside the target until that target exits — the
        // same lifetime the retention rule exists to preserve. Nothing is silently
        // freed; we only stop tracking it because this process is ending.
        const auto owners = app.target.exec_allocations();
        const bool only_retired = !owners.empty() &&
            std::all_of(owners.begin(), owners.end(), [](const hx::ExecAllocationStatus& c) {
                return c.life == hx::ExecAllocationLife::Retired;
            });
        if (only_retired) {
            app.addlog("closing with " + std::to_string(owners.size()) +
                       " retained executable cave(s): their memory stays in the target until it exits, "
                       "and is not freed here");
            app.toast("closing; retained cave memory frees on target exit");
            cancel_scalar_edit(app);
            cancel_struct_edit(app);
            return true;
        }
        app.addlog("close delayed: target cleanup or executable lifetime remains owned - " + error);
        app.toast("close delayed - inspect retained cleanup in Log");
        return false;
    }
    cancel_scalar_edit(app);
    cancel_struct_edit(app);
    return true;
    } catch (...) {
        // Window-message boundaries must not unwind and destroy the owner on
        // allocation/join failure. The close remains refused for a later retry.
        return false;
    }
}

static void sync_hotkeys(App& app) {
    if (!g_hwnd) return;
    for (int i = 0; i < 64; ++i) UnregisterHotKey(g_hwnd, HK_BASE + i);
    std::vector<int> keys;
    keys.reserve(app.cheats.size());
    for (const auto& c : app.cheats) keys.push_back(c.hotkey);
    for (size_t i = 0; i < app.cheats.size() && i < 64; ++i) {
        if (!app.cheats[i].hotkey) continue;
        const int owner = hx::hotkey_owner(keys, i);
        if (owner >= 0) {
            app.addlog(std::string("hotkey conflict: ") + app.cheats[i].label + " and " +
                       std::string(app.cheats[(size_t)owner].label) + " both use " +
                       hx::hk_name(app.cheats[i].hotkey) + "; only the first is bound");
            continue;
        }
        if (!RegisterHotKey(g_hwnd, HK_BASE + (int)i, hx::hk_mods_of(app.cheats[i].hotkey),
                            hx::hk_vk_of(app.cheats[i].hotkey)))
            app.addlog(std::string("hotkey unavailable: ") + hx::hk_name(app.cheats[i].hotkey) +
                       " for " + app.cheats[i].label + " is already owned by another application");
    }
}

static void on_hotkey(WPARAM id) {
    // Auto-Track step hotkeys are a separate id range from cheat hotkeys.
    if ((int)id >= HK_AUTOTRACK_BASE && (int)id < HK_AUTOTRACK_BASE + kAutoTrackSteps) {
        if (g_app) autotrack_step(*g_app, (int)id - HK_AUTOTRACK_BASE);
        return;
    }
    int idx = (int)id - HK_BASE;
    if (!g_app || idx < 0 || idx >= (int)g_app->cheats.size()) return;
    Cheat& c = g_app->cheats[idx];
    if (c.mode == 1 && hx::is_value_cheat(c)) {
        set_cheat_value(*g_app, c);
    } else {             // Toggle: flip the freeze lock
        c.freeze = !c.freeze;
    }
}

static bool start_first_scan(App& app, bool unknown, int typeIndex = -1, const char* input = nullptr,
                               uintptr_t rangeLo = 0, uintptr_t rangeHi = 0, bool forceWritable = false) {
    if (typeIndex == -1) typeIndex = app.scanType;
    if (!input) input = app.scanValue;
    hx::ScanValue value;
    std::string error;
    const size_t inputLength = unknown ? 0 : strnlen_s(input, sizeof(app.scanValue));
    const std::string_view text(input, inputLength);
    if (typeIndex < 0 || typeIndex >= 6 ||
        (!unknown && (inputLength == sizeof(app.scanValue) ||
                      !hx::parse_scan_value(scanTypeOf(typeIndex), text, value, &error)))) {
        app.addlog("first scan refused: " + (error.empty() ? std::string("invalid scan type or input length") : error));
        app.toast("invalid scan input - see Log");
        return false;
    }
    if (app.scanThread.joinable()) app.scanThread.join();
    app.scanType = typeIndex;
    if (!unknown && input != app.scanValue) copy_ui_text(app.scanValue, text);
    app.scanCancel = false;
    app.scanProgress = 0.0f;
    app.scanPage = 0;
    app.scanning = true;
    hx::ScanType type = scanTypeOf(typeIndex);
    bool wo = forceWritable ? true : app.writableOnly;
    app.scanThread = std::thread([&app, unknown, type, value, wo, rangeLo, rangeHi] {
        size_t n = unknown
            ? app.target.first_scan_unknown(type, wo, &app.scanCancel, &app.scanProgress, 0, rangeLo, rangeHi)
            : app.target.first_scan(type, value, wo, &app.scanCancel, &app.scanProgress);
        app.scanResultCount = n;
        app.scanResultCancelled = app.scanCancel.load();
        app.scanJustFinished = true;
        app.hasScanned = true;
        app.scanning = false;
    });
    return true;
}

static bool start_next_scan(App& app, int compare = -1, const char* input = nullptr) {
    if (app.scanning.load()) return false;
    if (compare == -1) compare = app.scanCompare;
    if (!input) input = app.scanValue;
    hx::ScanValue value;
    std::string error;
    const size_t inputLength = compare == 0 ? strnlen_s(input, sizeof(app.scanValue)) : 0;
    const std::string_view text(input, inputLength);
    if (compare < 0 || compare >= 5 ||
        (compare == 0 && (inputLength == sizeof(app.scanValue) ||
                         !hx::parse_scan_value(app.target.scan_type(), text, value, &error)))) {
        app.addlog("next scan refused: " + (error.empty() ? std::string("invalid comparison or input length") : error));
        app.toast("invalid scan input - see Log");
        return false;
    }
    if (app.scanThread.joinable()) app.scanThread.join();
    app.scanCompare = compare;
    if (compare == 0 && input != app.scanValue) copy_ui_text(app.scanValue, text);
    app.scanCancel = false;
    app.scanProgress = 0.0f;
    app.scanPage = 0;
    app.scanning = true;
    app.scanThread = std::thread([&app, compare, value] {
        size_t n = app.target.next_scan((hx::ScanCompare)compare, value, &app.scanCancel, &app.scanProgress);
        app.scanResultCount = n;
        app.scanResultCancelled = app.scanCancel.load();
        app.scanJustFinished = true;
        app.scanning = false;
    });
    return true;
}

// ── Auto-Track: narrow an unknown value while you play ───────────────────────
// Three global hotkeys (Ctrl+F5/F6/F7) apply the unknown-value narrowing step
// without alt-tabbing. They reuse the certified first/next scan path; there is no
// separate scanner here. The user still confirms the final address (press
// "Add to Trainer"), so a false positive cannot silently become a cheat.

static void autotrack_step(App& app, int step) {
    if (!app.target.attached()) { app.addlog("auto-track: attach a target first"); return; }
    if (app.scanning.load()) return;   // one scan at a time
    // Never narrow a truncated candidate set. When the first scan hit its cap the
    // set is incomplete, so a decreased/increased step can legitimately keep
    // nothing even though the real value exists: that is the "Ctrl+F5 drops to 0"
    // report. Fail safe and tell the operator to scan a typed value instead.
    if (app.target.scan_truncated()) {
        app.addlog("auto-track refused: the unknown first scan was capped and is incomplete; "
                   "do a typed First Scan (or scope Auto-Track to the main module) before narrowing");
        app.toast("auto-track: candidate set is capped - use a typed scan");
        return;
    }
    static const hx::ScanCompare kinds[kAutoTrackSteps] = {
        hx::ScanCompare::Decreased, hx::ScanCompare::Increased, hx::ScanCompare::Unchanged };
    if (step < 0 || step >= kAutoTrackSteps) return;
    const char* names[kAutoTrackSteps] = { "decreased", "increased", "unchanged" };
    if (!start_next_scan(app, (int)kinds[step], nullptr)) return;
    app.addlog(std::string("auto-track: ") + names[step]);
}

static void autotrack_start(App& app) {
    if (!app.target.attached()) { app.toast("attach a target first"); return; }
    // Values live in heap memory, outside the game module. Scan the whole
    // process's writable memory by default. The scan cap is sized to physical
    // memory and heap regions are scanned first, so a large game still yields a
    // usable candidate set; the module-only option remains for static globals.
    uintptr_t lo = 0, hi = 0;
    if (app.autoTrackMainModule) {
        for (const auto& m : app.modules) {
            if (w2u(m.name) == app.attachedName) { lo = m.base; hi = m.base + m.size; break; }
        }
        if (!hi) for (const auto& m : app.modules)
            if (!m.name.empty() && m.base) { lo = m.base; hi = m.base + m.size; break; }
        if (!hi) {
            app.addlog("auto-track refused: could not identify the main module; "
                       "untick 'search inside the target module only' to scan the whole process");
            return;
        }
    }
    // forceWritable: game state is writable; scanning read-only pages only adds
    // noise and cost to an unknown scan.
    if (!start_first_scan(app, /*unknown=*/true, app.scanType, app.scanValue, lo, hi,
                          /*forceWritable=*/true)) return;
    if (g_hwnd) {
        const UINT keys[kAutoTrackSteps] = { VK_F5, VK_F6, VK_F7 };
        int bound = 0;
        for (int i = 0; i < kAutoTrackSteps; ++i)
            if (RegisterHotKey(g_hwnd, HK_AUTOTRACK_BASE + i, MOD_CONTROL, keys[i])) ++bound;
        app.autoTrackArmed = bound > 0;
        app.addlog(std::string("auto-track armed (") +
                   (app.autoTrackMainModule ? "main module only" : "whole process") +
                   "): Ctrl+F5 decreased, Ctrl+F6 increased, Ctrl+F7 unchanged" +
                   (bound == kAutoTrackSteps ? "" : " (some hotkeys were unavailable)"));
    }
}

static void autotrack_stop(App& app) {
    if (g_hwnd)
        for (int i = 0; i < kAutoTrackSteps; ++i) UnregisterHotKey(g_hwnd, HK_AUTOTRACK_BASE + i);
    app.autoTrackArmed = false;
    app.addlog("auto-track disarmed");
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
        app.scanResultCount = n;
        app.scanResultCancelled = app.scanCancel.load();
        app.scanJustFinished = true;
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
        app.scanResultCount = n;
        app.scanResultCancelled = app.scanCancel.load();
        app.scanJustFinished = true;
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
        for (const auto& c : app.cheats) if (hx::code_cheat_owns_memory(c)) ownedCode = true;
        hx::TargetLife life = app.target.liveness(&err);
        if (life == hx::TargetLife::QueryFailed) {
            app.addlog("switch refused: current process liveness is unknown - " + err);
        } else if (life != hx::TargetLife::Exited &&
                   ((life == hx::TargetLife::Running && app.target.pid() == app.selectedPid) || ownedCode ||
                    app.watch.pending() || app.target.debugger_status().pending())) {
            app.addlog(app.target.pid() == app.selectedPid ? "already attached to this process" :
                       "disable active code patches and stop Find Writes before switching processes");
        } else if (app.ptrRevalidating.load() || app.ptrScanning.load() || app.aaRunning.load()) {
            app.addlog("switch refused: a worker is still running a scan or script - cancel it first");
        } else if (app.target.attach(app.selectedPid, err)) {
            app.addlog("attached to pid " + std::to_string(app.selectedPid) + " (" + app.selectedName + ")");
            app.attachedName = app.selectedName;
            app.modules = app.target.modules();
            app.regions = app.target.regions();
            // Annotations are per-target and keyed by module+RVA. Loading needs
            // the module list, and the helper is defined below, so mark it for
            // the Disasm tab to load on its next frame.
            app.xrefLoaded = false;
            app.xrefAutoLoad = true;
            // Any code patch from a previous process is gone with it: drop the
            // stale undo state so ticked cheats re-arm against this process.
            hx::reset_code_cheat_state(app.cheats);
            app.aaActive.clear();
            app.patches.clear();
            cancel_scalar_edit(app);
            cancel_struct_edit(app);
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

    // Format the status here, on the UI thread. Worker threads only publish the
    // count, because writing the shared std::string from a worker is a heap race.
    if (app.scanJustFinished.exchange(false)) {
        app.scanStatus = std::to_string(app.scanResultCount.load()) +
                         (app.scanResultCancelled.load() ? " matches (cancelled)" : " matches");
        if (app.target.scan_truncated())
            app.scanStatus += " (CAPPED: this target is too large for a complete unknown scan - "
                              "use a typed value scan instead)";
    }

    if (app.target.scan_truncated())
        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f),
            "This list is INCOMPLETE: the process was larger than the scan cap, so some addresses "
            "were never recorded. Narrowing it can miss the real value. Reset and use a typed "
            "(exact) First Scan, or attach to a smaller target.");

    ImGui::TextDisabled("1) type + number -> First Scan.  2) change it in the target -> pick increased/decreased -> Next Scan.  3) repeat. Right-click a result for options.");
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
            if (start_first_scan(app, false))
                app.addlog("first scan started (" + std::string(types[app.scanType]) + " = " + app.scanValue + ")");
        }
        ImGui::SameLine();
        if (ImGui::Button("First Scan (unknown)", ImVec2(160, 0))) {
            if (start_first_scan(app, true)) app.addlog("unknown-value first scan started");
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120);
        ImGui::Combo("##cmp", &app.scanCompare, cmps, 5);
        ImGui::SameLine();
        if (ImGui::Button("Next Scan", ImVec2(110, 0))) {
            if (start_next_scan(app)) app.addlog("next scan (" + std::string(cmps[app.scanCompare]) + ")");
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset")) {
            app.target.clear_scan();
            app.scanStatus = "cleared";
            app.hasScanned = false;
        }
        if (!attached || scanning) ImGui::EndDisabled();

        // ── Auto-Track ────────────────────────────────────────────────────────
        // Start an unknown scan, then narrow with the buttons or Ctrl+F5/F6/F7
        // while playing. Same certified scan path; nothing here auto-writes.
        ImGui::Spacing();
        if (!attached) ImGui::BeginDisabled();
        if (!app.autoTrackArmed) {
            ImGui::Checkbox("search inside the target module only", &app.autoTrackMainModule);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Leave unticked for almost all targets: values are kept\n"
                                  "in heap memory, which is outside the module. Ticking it limits\n"
                                  "the search to the target's .exe module, for values stored there.");
            ImGui::SameLine();
            if (ImGui::Button("Start Auto-Track (unknown value)")) autotrack_start(app);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.55f, 0.33f, 1.0f));
            if (ImGui::Button("Decreased (Ctrl+F5)")) autotrack_step(app, 0);
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (ImGui::Button("Increased (Ctrl+F6)")) autotrack_step(app, 1);
            ImGui::SameLine();
            if (ImGui::Button("Unchanged (Ctrl+F7)")) autotrack_step(app, 2);
            ImGui::SameLine();
            if (ImGui::Button("Stop Auto-Track")) autotrack_stop(app);
        }
        if (!attached) ImGui::EndDisabled();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Find a value without knowing its type: start, then press the\n"
                              "matching button (or hotkey) after each change in the target.\n"
                              "Finish by clicking a result -> Add to Trainer, so you confirm it.");
        if (app.autoTrackArmed)
            ImGui::TextDisabled("Auto-Track: play, then Ctrl+F5 when it drops, Ctrl+F6 when it rises, "
                                "Ctrl+F7 when unchanged.");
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
        ImGui::TextDisabled("Finds a byte signature. Survives target restarts/updates better than a raw address; great for Lua AOB cheats.");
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

    scanning = app.scanning.load();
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
        auto all = app.target.results_snapshot(resultCount);
        size_t successes = 0, failures = 0;
        std::string error;
        if (!write_scalar_batch(app.target, all, scanTypeOf(app.scanType), app.setValue,
                                successes, failures, &error))
            app.addlog("bulk value write failed before writing any addresses: " + error);
        else
            app.addlog("bulk value write: " + std::to_string(successes) + " succeeded, " +
                       std::to_string(failures) + " failed" + (failures ? " - " + error : ""));
    }
    if (!attached || noResults) ImGui::EndDisabled();
    ImGui::TextDisabled("Writes go straight into the target (no trainer needed): a row's [Set] pokes the 'new value' into that one address; right-click -> Edit value to type a value; [Apply to all] writes every result.");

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
                    open_scalar_edit(app, res[i], scanTypeOf(app.scanType));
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
                writeTyped(app, res[i], scanTypeOf(app.scanType), app.setValue);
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
        if (!app.editAddr) ImGui::CloseCurrentPopup();
        else {
            ImGui::Text("Write live to %016llX", (unsigned long long)app.editAddr);
            ImGui::SetNextItemWidth(180);
            bool enter = ImGui::InputText("value", app.editBuf, sizeof(app.editBuf),
                                          ImGuiInputTextFlags_EnterReturnsTrue);
            if (ImGui::Button("Write") || enter) {
                if (write_scalar_edit(app)) ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Close")) { cancel_scalar_edit(app); ImGui::CloseCurrentPopup(); }
        }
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
static void prepare_ptr_cache(const hx::Target& target, const std::vector<hx::PtrChain>& chains,
                              std::vector<uintptr_t>& resolved, std::string& status) {
    std::vector<uintptr_t> next(chains.size(), 0);
    size_t ok = 0;
    if (target.attached()) for (size_t i = 0; i < chains.size(); ++i) {
        next[i] = target.resolve_chain(chains[i]);
        if (next[i]) ++ok;
    }
    std::string nextStatus = std::to_string(chains.size()) + " chains, " +
                             std::to_string(ok) + " resolve now" + (target.attached() ? "" : " (not attached)");
    resolved.swap(next);
    status.swap(nextStatus);
}

static void start_ptr_revalidate(App& app) {
    if (app.ptrRevalidating.load() || app.ptrScanning.load()) return;
    if (app.ptrChains.empty()) { app.ptrStatus = "no pointer chains to revalidate"; return; }
    if (app.ptrRevalThread.joinable()) app.ptrRevalThread.join();
    app.ptrRevalCancel = false;
    app.ptrRevalProgress = 0.0f;
    app.ptrRevalDone = false;
    app.ptrRevalidating = true;
    // Copy on the UI thread: the worker must never read a vector the UI can
    // replace when a scan publishes or a map is loaded.
    std::vector<hx::PtrChain> chains = app.ptrChains;
    app.ptrRevalThread = std::thread([&app, chains = std::move(chains)]() mutable {
        try {
            std::vector<uintptr_t> resolved;
            auto report = app.target.revalidate_chains(chains, resolved, 0,
                                                       &app.ptrRevalCancel, &app.ptrRevalProgress);
            {
                std::lock_guard<std::mutex> lk(app.ptrRevalMtx);
                app.ptrRevalPending = std::move(resolved);
                app.ptrRevalReport = report;
                app.ptrRevalDone = true;
            }
        } catch (const std::bad_alloc&) {
            std::lock_guard<std::mutex> lk(app.ptrRevalMtx);
            app.ptrRevalReport = hx::RevalidateReport{};
            app.ptrRevalReport.reason = hx::RevalidateReason::Error;
            app.ptrRevalReport.chains = chains.size();
            app.ptrRevalReport.error = "not enough memory to revalidate";
            app.ptrRevalDone = true;
        }
        app.ptrRevalidating = false;
    });
}

// Publish a finished job only if it resolved the session the UI is still showing.
static void poll_ptr_revalidate(App& app) {
    if (!app.ptrRevalDone.load()) return;
    std::lock_guard<std::mutex> lk(app.ptrRevalMtx);
    if (!app.ptrRevalDone.exchange(false)) return;
    auto report = app.ptrRevalReport;
    auto resolved = std::move(app.ptrRevalPending);
    app.ptrRevalPending.clear();
    const uint64_t live = app.target.pin_session().identity();
    if (report.published() && report.sessionID != 0 && report.sessionID == live) {
        app.ptrResolved = std::move(resolved);
        app.ptrStatus = report.status();
        app.addlog("pointer map revalidated: " + app.ptrStatus);
    } else {
        // Never write results from a cancelled, failed, or stale job over the
        // cache the operator is looking at.
        app.ptrStatus = report.status() +
            (report.published() ? " (session changed; kept previous results)" : " (kept previous results)");
        app.addlog("pointer revalidation did not publish: " + app.ptrStatus);
    }
}

static void start_pointer_scan(App& app) {
    if (app.ptrScanning.load()) return;
    uintptr_t t = (uintptr_t)strtoull(app.ptrAddr, nullptr, 16);
    if (!t) { app.ptrStatus = "enter a target address first"; return; }
    if (app.ptrThread.joinable()) app.ptrThread.join();
    app.ptrRevalCancel = true;
    if (app.ptrRevalThread.joinable()) app.ptrRevalThread.join();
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
        // Clear the running flag BEFORE publishing: the UI starts the revalidation
        // job when it observes ptrDone, and that job refuses to start while a scan
        // is still marked running.
        app.ptrScanning = false;
        {
            std::lock_guard<std::mutex> lk(app.ptrMtx);
            app.ptrPending = std::move(chains);
            app.ptrDone = true;
        }
    });
}

static constexpr size_t kMaxPtrMapText = 128u << 20;
static constexpr size_t kMaxPtrMapRows = 100000;
static constexpr size_t kMaxPtrModuleBytes = 4096;
static constexpr size_t kMaxMapRowBytes = 8192;

struct PtrMapText {
    std::vector<hx::PtrChain> chains;
    uintptr_t target = 0;
    bool hasTarget = false;
};

static bool ptr_module_from_utf8(std::string_view text, std::wstring& out, std::string* error) {
    if (text.empty() || text.size() > kMaxPtrModuleBytes || text.front() == '#' ||
        text.find_first_of("|\r\n") != std::string_view::npos || text.find('\0') != std::string_view::npos)
        return input_error(error, "module name is empty, reserved, too long, or contains a delimiter");
    if (!decode_utf8(text, out)) return input_error(error, "module name is not complete valid UTF-8");
    return true;
}

// .ptrmap hops are uint64 bit patterns, not .hexforge signed-magnitude literals.
static bool parse_ptrmap_text(std::string_view text, PtrMapText& out, std::string* error = nullptr) {
    try {
        PtrMapText staged;
        bool header = false;
        bool ok = parse_text_rows(text, kMaxPtrMapText, kMaxPtrMapRows + 2, kMaxMapRowBytes,
            [&](std::string_view row) {
                if (row.empty()) return true;
                if (row == "HEXPTR1") {
                    if (header || !staged.chains.empty()) return input_error(error, "duplicate or misplaced HEXPTR1 header");
                    header = true;
                    return true;
                }
                if (row.front() == '#') {
                    if (row.substr(0, 8) == "#TARGET=") {
                        uint64_t value = 0;
                        if (!parse_hex_uint(row.substr(8), value) || value > UINTPTR_MAX)
                            return input_error(error, "invalid target address");
                        staged.target = (uintptr_t)value;
                        staged.hasTarget = true;
                    }
                    return true;
                }
                if (staged.chains.size() >= kMaxPtrMapRows) return input_error(error, "too many pointer chains");
                size_t p1 = row.find('|'), p2 = p1 == std::string_view::npos ? p1 : row.find('|', p1 + 1);
                if (p1 == std::string_view::npos || p2 == std::string_view::npos ||
                    row.find('|', p2 + 1) != std::string_view::npos)
                    return input_error(error, "expected module|RVA|hop,hop,...");
                hx::PtrChain chain;
                if (!ptr_module_from_utf8(row.substr(0, p1), chain.module, error)) return false;
                uint64_t rva = 0;
                if (!parse_hex_uint(row.substr(p1 + 1, p2 - p1 - 1), rva) || rva > SIZE_MAX)
                    return input_error(error, "invalid module RVA");
                chain.module_offset = (size_t)rva;
                std::string_view hops = row.substr(p2 + 1);
                size_t start = 0;
                for (;;) {
                    if (chain.offsets.size() >= 16) return input_error(error, "a pointer chain may have at most 16 hops");
                    size_t comma = hops.find(',', start);
                    uint64_t bits = 0;
                    if (!parse_hex_uint(hops.substr(start, comma == std::string_view::npos ? comma : comma - start), bits))
                        return input_error(error, "each pointer hop must be nonempty complete uint64 hexadecimal bits");
                    int64_t hop = 0;
                    memcpy(&hop, &bits, sizeof(hop));
                    chain.offsets.push_back(hop);
                    if (comma == std::string_view::npos) break;
                    start = comma + 1;
                }
                staged.chains.push_back(std::move(chain));
                return true;
            }, error);
        if (!ok) return false;
        if (!header && staged.chains.empty()) return input_error(error, "empty map requires an explicit HEXPTR1 header");
        out = std::move(staged);
        return true;
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to parse the pointer map"); }
}

static bool serialize_ptrmap_text(const std::vector<hx::PtrChain>& chains, uintptr_t target,
                                  std::string& out, std::string* error = nullptr) {
    if (chains.size() > kMaxPtrMapRows) return input_error(error, "too many pointer chains to save");
    try {
        char number[64];
        snprintf(number, sizeof(number), "HEXPTR1\n#TARGET=%llX\n", (unsigned long long)target);
        std::string staged = number;
        for (const auto& chain : chains) {
            if (chain.module.empty() || chain.module.size() > kMaxPtrModuleBytes ||
                chain.module.find(L'\0') != std::wstring::npos || chain.offsets.empty() || chain.offsets.size() > 16)
                return input_error(error, "invalid module name or hop count in the pointer map");
            int count = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, chain.module.data(),
                                           (int)chain.module.size(), nullptr, 0, nullptr, nullptr);
            if (count <= 0 || (size_t)count > kMaxPtrModuleBytes)
                return input_error(error, "module name is not valid UTF-16 or exceeds 4096 UTF-8 bytes");
            std::string row((size_t)count, 0);
            if (WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, chain.module.data(), (int)chain.module.size(),
                                    row.data(), count, nullptr, nullptr) != count)
                return input_error(error, "could not encode the module name");
            std::wstring checkedModule;
            if (!ptr_module_from_utf8(row, checkedModule, error)) return false;
            snprintf(number, sizeof(number), "|%llX|", (unsigned long long)chain.module_offset);
            row += number;
            for (size_t i = 0; i < chain.offsets.size(); ++i) {
                uint64_t bits = 0;
                memcpy(&bits, &chain.offsets[i], sizeof(bits));
                snprintf(number, sizeof(number), "%s%llX", i ? "," : "", (unsigned long long)bits);
                row += number;
            }
            if (row.size() > kMaxMapRowBytes || row.size() + 1 > kMaxPtrMapText - staged.size())
                return input_error(error, "serialized pointer map exceeds a text or physical-row budget");
            staged += row;
            staged += '\n';
        }
        PtrMapText checked;
        if (!parse_ptrmap_text(staged, checked, error)) return false;
        out.swap(staged);
        return true;
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to serialize the pointer map"); }
}

static bool load_ptrmap_text(App& app, std::string_view text, std::string* error = nullptr) {
    std::string why;
    auto fail = [&] {
        app.addlog("pointer map load failed: " + why);
        return input_error(error, why);
    };
    if (app.ptrScanning.load()) { why = "a pointer scan is still running"; return fail(); }
    PtrMapText staged;
    if (!parse_ptrmap_text(text, staged, &why)) return fail();
    try {
        std::vector<uintptr_t> resolved;
        std::string status;
        prepare_ptr_cache(app.target, staged.chains, resolved, status);
        char address[32] = {};
        if (staged.hasTarget) snprintf(address, sizeof(address), "%llX", (unsigned long long)staged.target);
        app.ptrChains.swap(staged.chains);
        app.ptrResolved.swap(resolved);
        app.ptrStatus.swap(status);
        if (staged.hasTarget) {
            app.ptrScanTarget = staged.target;
            copy_ui_text(app.ptrAddr, address);
        }
        return true;
    } catch (const std::bad_alloc&) { why = "not enough memory to prepare the pointer cache"; return fail(); }
}

static bool save_ptrmap(App& app, const std::string& path) {
    std::string text, error;
    if (!serialize_ptrmap_text(app.ptrChains, app.ptrScanTarget, text, &error) ||
        !hx::save_file(u2w(path), text, &error)) {
        app.addlog("pointer map save failed: " + error);
        return false;
    }
    return true;
}

static bool load_ptrmap(App& app, const std::string& path) {
    std::string text, error;
    if (!hx::read_file(u2w(path), kMaxPtrMapText, text, &error)) {
        app.addlog("pointer map load failed: " + error);
        return false;
    }
    return load_ptrmap_text(app, text);
}

static void drawPointerScan(App& app) {
    bool attached = app.target.attached();
    bool scanning = app.ptrScanning.load();
    poll_ptr_revalidate(app);
    const bool revalidating = app.ptrRevalidating.load();

    // collect the worker's output once it finishes
    if (app.ptrDone) {
        std::lock_guard<std::mutex> lk(app.ptrMtx);
        if (app.ptrDone) {
            app.ptrChains = std::move(app.ptrPending);
            app.ptrPending.clear();
            app.ptrDone = false;
            if (app.ptrCancel.load()) app.ptrStatus = "scan cancelled";
            app.addlog("pointer scan from " + std::string(app.ptrAddr) + ": " +
                       std::to_string(app.ptrChains.size()) + " chains");
            // Resolve the new chains off the UI thread; the job logs its own
            // complete/cancelled/truncated/error outcome when it publishes.
            start_ptr_revalidate(app);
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
    // Use the frame's snapshot (`revalidating`), not a fresh atomic read: reading
    // the live flag again at EndDisabled is the same bug as the Auto Asm block --
    // the worker can finish between the two reads and unbalance the ImGui stack.
    if (!attached || scanning || revalidating || app.ptrChains.empty()) ImGui::BeginDisabled();
    if (ImGui::Button("Revalidate")) start_ptr_revalidate(app);
    if (!attached || scanning || revalidating || app.ptrChains.empty()) ImGui::EndDisabled();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Re-resolve every path now. Do this after a target restart:\n"
                          "paths that still go green are the stable ones worth keeping.");
    ImGui::SameLine();
    if (app.ptrChains.empty() || scanning) ImGui::BeginDisabled();
    if (ImGui::Button("Save map")) {
        std::string p = pick_file(true, L"Hexforge pointer map\0*.ptrmap\0All files\0*.*\0", L"ptrmap");
        if (!p.empty() && save_ptrmap(app, p)) app.addlog("saved pointer map: " + p);
    }
    if (app.ptrChains.empty() || scanning) ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(scanning);
    if (ImGui::Button("Load map")) {
        std::string p = pick_file(false, L"Hexforge pointer map\0*.ptrmap\0All files\0*.*\0", L"ptrmap");
        if (!p.empty()) {
            if (load_ptrmap(app, p)) app.addlog("loaded pointer map: " + p + " - " + app.ptrStatus);
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Pointer maps are the cross-session workflow:\n"
                          "scan -> Save map -> restart the target -> Load map -> Revalidate.\n"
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
    if (revalidating) {
        ImGui::Separator();
        ImGui::Text("Revalidating %zu chains on a pinned session...", app.ptrChains.size());
        ImGui::ProgressBar(app.ptrRevalProgress.load(), ImVec2(-1, 0));
        if (ImGui::Button("Cancel revalidation")) app.ptrRevalCancel = true;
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
                if (vi < 0 || (size_t)vi >= rows.size()) continue;
                int i = rows[vi];
                if (i < 0 || (size_t)i >= app.ptrChains.size()) continue;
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

static std::vector<hx::ActiveScript> code_patch_owners(const App& app) {
    std::vector<hx::ActiveScript> busy = hx::armed_code_patches(app.target, app.cheats);
    busy.insert(busy.end(), app.aaActive.begin(), app.aaActive.end());
    hx::ActiveScript dis;
    dis.name = "Disasm patch list";
    for (const auto& p : app.patches) dis.restore.push_back({p.addr, p.orig});
    if (!dis.restore.empty()) busy.push_back(std::move(dis));
    return busy;
}

// Thread-stopped write where the target supports it.
//
// A raw WriteProcessMemory can be observed by a thread executing the bytes being
// replaced and kill the game. write_code suspends the target's threads, proves
// none is parked mid-instruction, writes, and resumes. Models without thread
// control fall back to the ordinary write, which is how the tests drive this.
static bool safe_code_write(App& app, uintptr_t addr, const std::vector<uint8_t>& bytes,
                            const std::vector<uint32_t>& boundaries, std::string& error) {
    if (app.target.can_write_code())
        return app.target.write_code(addr, bytes.data(), bytes.size(), boundaries, &error);
    error.clear();
    return app.target.write(addr, bytes.data(), bytes.size());
}

// Write a patch, saving original bytes for one-click revert. `boundaries` lists
// the offsets inside the range where a suspended thread may sit and still be
// safe: the start of every whole instruction being replaced.
static void apply_patch(App& app, uintptr_t addr, const std::vector<uint8_t>& bytes,
                        const std::string& desc,
                        const std::vector<uint32_t>& boundaries = std::vector<uint32_t>{0}) {
    std::vector<hx::ActiveScript> busy = code_patch_owners(app);
    std::string conflict = hx::patch_conflict(addr, bytes.size(), busy);
    if (!conflict.empty()) { app.addlog("patch refused: " + conflict); return; }
    std::vector<uint8_t> orig(bytes.size());
    if (!app.target.read(addr, orig.data(), orig.size())) { app.addlog("patch: read failed"); return; }
    std::string error;
    if (!safe_code_write(app, addr, bytes, boundaries, error)) {
        app.addlog("patch refused: " + (error.empty() ? std::string("the write failed") : error));
        app.toast("patch refused - see Log");
        return;
    }
    app.patches.push_back({addr, orig, desc, boundaries});
    app.toast(desc);
    app.addlog("patched " + desc);
}

static void revert_patch(App& app, size_t idx) {
    if (idx >= app.patches.size()) return;
    auto& p = app.patches[idx];
    std::string error;
    if (p.cave) {
        // A detour: restore the entry through the same thread-stopped path the
        // installer used, then retire the cave it owns.
        hx::DetourResult detour;
        detour.ok = true;
        detour.site = p.addr;
        detour.total = p.orig.size();
        detour.original = p.orig;
        detour.boundaries = p.boundaries;
        detour.cave = p.cave;
        if (!hx::revert_detour(app.target, detour, &error)) {
            app.addlog("revert failed; patch retained for retry: " + p.desc +
                       (error.empty() ? "" : " - " + error));
            return;
        }
    } else if (!safe_code_write(app, p.addr, p.orig, p.boundaries, error)) {
        app.addlog("revert failed; patch retained for retry: " + p.desc +
                   (error.empty() ? "" : " - " + error));
        return;
    }
    app.addlog("reverted " + p.desc);
    app.patches.erase(app.patches.begin() + idx);
}

// UI wrapper: install the verified detour through the shared implementation in
// autoasm (so the probe and the tests exercise the exact product path), record
// it in the patch list, and report the outcome.
static bool install_auto_detour(App& app, uintptr_t site) {
    // A live Find Writes watch holds the debugger mutation barrier, so a code
    // patch cannot be installed until it is stopped. Say so plainly instead of
    // letting the allocator fail with an opaque "could not allocate a cave".
    if (hx::debugger_process_reserved(app.target.pid())) {
        app.addlog("detour: a Find Writes/debugger session is still active; stop the watch first "
                   "(the target must be free of a live hardware-watch barrier before patching code)");
    }
    auto detour = hx::install_detour(app.target, site);
    if (!detour.ok) {
        app.addlog("detour refused: " + detour.error);
        app.toast("detour refused - see Log");
        return false;
    }
    char desc[96];
    snprintf(desc, sizeof(desc), "detour %016llX (%zu bytes -> cave %llX)",
             (unsigned long long)site, detour.total, (unsigned long long)detour.cave);
    app.patches.push_back({site, detour.original, desc, detour.boundaries, detour.cave});
    app.toast(desc);
    app.addlog("installed " + std::string(desc));
    return true;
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

// ── module+RVA annotations ───────────────────────────────────────────────────
// Keyed by module name and RVA so they survive ASLR. Each module's build stamp is
// recorded so a different build of the same module is reported as stale instead
// of silently pointing at whichever code now lives at that offset.
static std::wstring xref_file(const App& app) {
    std::string name = "hexforge_xrefs";
    if (!app.attachedName.empty()) {
        for (char c : app.attachedName) {
            const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                            (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
            name.push_back(ok ? c : '_');
        }
    }
    return exe_dir() + widen(name + ".hxx");
}

// Read the PE headers of a loaded module to identify its build. Best effort:
// an unreadable header yields an unknown stamp, which is never claimed stale.
static hx::XrefBuildStamp module_stamp(const hx::Target& target, const hx::ModuleEntry& m) {
    hx::XrefBuildStamp stamp;
    uint8_t dos[64] = {};
    if (!target.read(m.base, dos, sizeof(dos))) return stamp;
    uint32_t lfanew = 0;
    memcpy(&lfanew, dos + 0x3C, 4);
    if (lfanew < 0x40 || lfanew > 0x1000) return stamp;
    uint8_t nt[264] = {};
    if (!target.read(m.base + lfanew, nt, sizeof(nt))) return stamp;
    if (memcmp(nt, "PE\0\0", 4) != 0) return stamp;
    // TimeDateStamp is at nt+8; OptionalHeader starts at nt+24, CheckSum at
    // optional+64, SizeOfImage at optional+56.
    memcpy(&stamp.timestamp, nt + 8, 4);
    memcpy(&stamp.checksum, nt + 24 + 64, 4);
    memcpy(&stamp.imageSize, nt + 24 + 56, 4);
    stamp.known = true;
    return stamp;
}

// Returns the module containing `address`, its current stamp, and the RVA.
static const hx::ModuleEntry* module_of(const App& app, uintptr_t address, uint32_t& rva) {
    for (const auto& m : app.modules) {
        if (address >= m.base && address - m.base < m.size) {
            rva = static_cast<uint32_t>(address - m.base);
            return &m;
        }
    }
    return nullptr;
}

// Parse an address box entry into an absolute address. Accepts a bare hex address,
// 0x-hex, a decimal, or module+hexOffset resolved against the loaded modules (the
// same shapes the Quick Hook accepts). On a module+offset whose module is not
// loaded, returns 0 and sets `err`. This is what makes "re3.exe+CD41E1" work in the
// Disasm box instead of clearing to 0.
static uintptr_t resolve_addr_input(App& app, const char* raw, std::string* err) {
    std::vector<hx::NamedBase> mods;
    mods.reserve(app.modules.size());
    for (const auto& m : app.modules) {
        std::string name;
        for (wchar_t wc : m.name) name.push_back((char)wc);   // module names are ASCII
        mods.push_back({name, m.base});
    }
    return hx::resolve_addr_with_modules(raw ? raw : "", mods, err);
}

static void xref_load(App& app) {
    std::string bytes;
    const std::wstring path = xref_file(app);
    if (!hx::read_file(path, hx::XrefStore::kMaxFileBytes, bytes, nullptr)) {
        app.xrefs.clear();
        app.xrefStale.clear();
        app.xrefLoaded = true;
        return;
    }
    hx::XrefStore loaded;
    std::string error;
    if (!hx::XrefStore::parse(bytes, loaded, &error)) {
        app.addlog("annotations not loaded (" + error + "); file left untouched");
        app.xrefs.clear();
        app.xrefStale.clear();
        app.xrefLoaded = true;
        return;
    }
    app.xrefs = std::move(loaded);
    // Record the live build stamps so a later save keeps them, then report any
    // module whose recorded build differs from what is loaded now.
    std::map<std::wstring, hx::XrefBuildStamp> live;
    for (const auto& m : app.modules) {
        std::wstring key = m.name;
        for (wchar_t& c : key) c = (wchar_t)towlower(c);
        live[key] = module_stamp(app.target, m);
    }
    app.xrefStale = app.xrefs.stale_modules(live);
    app.xrefLoaded = true;
    app.addlog("annotations loaded: " + std::to_string(app.xrefs.entry_count()) + " entries" +
               (app.xrefStale.empty() ? std::string() : ", " +
                std::to_string(app.xrefStale.size()) + " module(s) are a different build"));
}

static void xref_save(App& app) {
    // Refresh the stamp of every module we have annotations for, using the live
    // image, so a save always describes the build the annotations were made on.
    for (const auto& m : app.modules) {
        if (app.xrefs.entries_for(m.name).empty()) continue;
        app.xrefs.set_module(m.name, module_stamp(app.target, m), nullptr);
    }
    std::string error;
    if (!hx::save_file(xref_file(app), app.xrefs.serialize(), &error)) {
        app.addlog("annotations not saved: " + error);
        return;
    }
    app.addlog("annotations saved: " + std::to_string(app.xrefs.entry_count()) + " entries");
}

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
    if (attached && app.xrefAutoLoad && !app.xrefLoaded) {
        app.xrefAutoLoad = false;
        xref_load(app);
    }
    ImGui::SetNextItemWidth(220);
    const bool addrEnter = ImGui::InputTextWithHint("##daddr", "address | module+offset", app.disasmAddr,
                                                    sizeof(app.disasmAddr),
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
    bool addrActive = ImGui::IsItemActive();
    ImGui::SameLine();
    if (!attached) ImGui::BeginDisabled();
    // Resolve module+offset (and 0x/bare hex) the same way the Quick Hook does, so
    // "re3.exe+CD41E1" lands here instead of clearing to 0.
    auto go_disasm = [&](const char* text) {
        std::string perr;
        uintptr_t a = resolve_addr_input(app, text, &perr);
        if (!a) { if (!perr.empty()) app.addlog("disasm: " + perr + ": " + std::string(text)); return; }
        disassemble_at(app, a);
    };
    if (ImGui::Button("Disassemble") || addrEnter) go_disasm(app.disasmAddr);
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

    // ── annotations for the current address (module + RVA, survives ASLR) ──
    if (attached) {
        const uintptr_t here = resolve_addr_input(app, app.disasmAddr, nullptr);
        uint32_t rva = 0;
        const hx::ModuleEntry* mod = here ? module_of(app, here, rva) : nullptr;
        ImGui::SetNextItemWidth(260);
        ImGui::InputTextWithHint("##xrtext", "label / note for this address", app.xrefText,
                                 sizeof(app.xrefText));
        ImGui::SameLine();
        if (!mod) ImGui::BeginDisabled();
        if (ImGui::Button("Set label")) {
            std::string error;
            const auto why = app.xrefs.set(mod->name, rva, hx::XrefKind::Label, app.xrefText, &error);
            if (why == hx::XrefRefusal::None) {
                app.xrefs.set_module(mod->name, module_stamp(app.target, *mod), nullptr);
                xref_save(app);
            } else {
                app.addlog(std::string("label refused: ") + error);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Set note")) {
            std::string error;
            const auto why = app.xrefs.set(mod->name, rva, hx::XrefKind::Comment, app.xrefText, &error);
            if (why == hx::XrefRefusal::None) {
                app.xrefs.set_module(mod->name, module_stamp(app.target, *mod), nullptr);
                xref_save(app);
            } else {
                app.addlog(std::string("note refused: ") + error);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear")) {
            if (app.xrefs.erase(mod->name, rva, hx::XrefKind::Label) |
                app.xrefs.erase(mod->name, rva, hx::XrefKind::Comment))
                xref_save(app);
        }
        if (!mod) ImGui::EndDisabled();
        if (ImGui::IsItemHovered() && !mod)
            ImGui::SetTooltip("The address is not inside a loaded module, so it cannot be\n"
                              "keyed by module+RVA and would not survive ASLR.");
        if (mod) {
            const hx::XrefEntry* label = app.xrefs.find(mod->name, rva, hx::XrefKind::Label);
            const hx::XrefEntry* note = app.xrefs.find(mod->name, rva, hx::XrefKind::Comment);
            ImGui::SameLine();
            ImGui::TextDisabled("%s+%X  %s%s%s", w2u(mod->name).c_str(), rva,
                                label ? label->text.c_str() : "",
                                label && note ? "  // " : "", note ? note->text.c_str() : "");
        }
        if (!app.xrefStale.empty()) {
            std::string names;
            for (size_t i = 0; i < app.xrefStale.size() && i < 4; ++i) {
                if (i) names += ", ";
                names += w2u(app.xrefStale[i]);
            }
            ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f),
                               "annotations for %s were made on a different build of that module",
                               names.c_str());
        }
    }

    // ── replace instruction(s) with user code (real trainer patch) ────────────
    if (attached) {
        if (ImGui::CollapsingHeader("Replace instruction with code", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::TextDisabled("Replace the instruction(s) at the address with your own code. The tool "
                                "jumps to a cave, runs your code, and jumps back.");
            ImGui::SetNextItemWidth(160);
            ImGui::InputTextWithHint("##repaddr", "address (hex)", app.replaceAddr, sizeof(app.replaceAddr));
            ImGui::SameLine();
            if (ImGui::SmallButton("use current address"))
                copy_ui_text(app.replaceAddr, std::string_view(app.disasmAddr));
            ImGui::InputTextMultiline("##repcode", app.replaceCode, sizeof(app.replaceCode),
                                      ImVec2(-1, 60), ImGuiInputTextFlags_AllowTabInput);
            ImGui::Checkbox("Advanced (unsafe): skip flag/stack checks", &app.replaceAdvanced);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Safe mode refuses code that would leave the stack unbalanced, and\n"
                                  "refuses to replace an instruction that changes CPU flags (it wraps\n"
                                  "your code in pushfq/popfq otherwise). Advanced skips those checks.");
            if (ImGui::Button("Apply replacement")) {
                uint64_t at = 0;
                std::string err;
                if (!hx::parse_uint64(app.replaceAddr, 16, at) || !at || at > UINTPTR_MAX) {
                    app.addlog("replace refused: enter a valid hexadecimal address");
                } else if (app.replaceCode[0] == '\0') {
                    app.addlog("replace refused: the code box is empty");
                } else {
                    auto rep = hx::replace_instructions(app.target, (uintptr_t)at, app.replaceCode,
                                                        app.replaceAdvanced);
                    if (!rep.ok) {
                        app.addlog("replace refused: " + rep.error);
                        app.toast("replace refused - see Log");
                    } else {
                        char desc[96];
                        snprintf(desc, sizeof(desc), "replace %016llX%s",
                                 (unsigned long long)at, rep.wrappedFlags ? " (flags wrapped)" : "");
                        app.patches.push_back({(uintptr_t)at, rep.original, desc, rep.boundaries, rep.cave});
                        app.toast("replacement applied");
                        app.addlog(std::string("applied ") + desc);
                    }
                }
            }
            ImGui::SameLine();
            ImGui::TextDisabled("e.g.  mov dword ptr [rcx+0x20], 999");
        }
    }

    // Auto-disassemble when the address was set elsewhere (navigation), but not
    // while the user is typing in the box.
    if (attached && !addrActive) {
        uintptr_t cur = resolve_addr_input(app, app.disasmAddr, nullptr);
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
        // Inline annotation for this instruction, if one is recorded for its
        // module+RVA. Cheap: a single map lookup per visible row.
        uint32_t rowRva = 0;
        if (const hx::ModuleEntry* rowMod = module_of(app, ia, rowRva)) {
            if (const hx::XrefEntry* label = app.xrefs.find(rowMod->name, rowRva, hx::XrefKind::Label)) {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.45f, 0.9f, 0.55f, 1), "%s", label->text.c_str());
            }
            if (const hx::XrefEntry* note = app.xrefs.find(rowMod->name, rowRva, hx::XrefKind::Comment)) {
                ImGui::SameLine();
                ImGui::TextDisabled("// %s", note->text.c_str());
            }
        }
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
            if (ImGui::MenuItem("Install detour (patch this code)")) {
                install_auto_detour(app, ia);
            }
            if (ImGui::MenuItem("Replace with code...")) {
                // Prefill the replace editor below with this instruction's address.
                snprintf(app.replaceAddr, sizeof(app.replaceAddr), "%llX", (unsigned long long)ia);
                app.addlog("edit the 'Replace instruction with code' box under the address bar");
            }
            if (ImGui::MenuItem("Create code cave here")) {
                // The script publisher only admits one exact leaf body, so this is
                // offered as an editable template, not a one-click apply.
                int total = ilen;
                for (size_t k = i + 1; total < 5 && k < app.disasmMeta.size(); ++k)
                    total += app.disasmMeta[k].second;
                std::vector<uint8_t> ob((size_t)total);
                if (total > 0 && app.target.read(ia, ob.data(), ob.size())) {
                    std::string mexpr = addr_to_module(app, ia);
                    std::string site;
                    size_t plus = mexpr.find('+');
                    if (!mexpr.empty() && plus != std::string::npos)
                        site = "\"" + mexpr.substr(0, plus) + "\"+" + mexpr.substr(plus + 1);
                    int reloc = 0, unsafe = 0;
                    std::string body = relocate_block(ia, ob.data(), total, reloc, unsafe, &app.modules);
                    std::string tpl = hx::asm_cave_template(ia, total, body, site);
                    char name[64];
                    snprintf(name, sizeof(name), "cave %llX", (unsigned long long)ia);
                    const bool hadText = app.aaCode[0] != '\0';
                    if (import_aa_editor(app, tpl, name)) {
                        app.pendingTab = "Auto Asm";
                        // Say explicitly that the editor was (re)written, so it is
                        // never a silent no-op when the box already had text.
                        app.addlog(std::string("cave script ") + (hadText ? "replaced the editor" : "opened") +
                                   " for " + std::string(app.aaName) + " (" + std::to_string(tpl.size()) +
                                   " bytes). Review it, then Check / Enable.");
                        app.toast(hadText ? "cave script replaced the editor" : "cave script opened");
                    }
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
        if (a >= m.base && a - m.base < m.size) {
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
        "Allocate a code cave, redirect target code into it, run your own instructions, then jump "
        "back. This is how real trainers make \"all weapons\" / \"unlimited\" cheats: they change "
        "the code, not one value. Disable restores the original bytes and frees the cave.");
    if (!attached)
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.35f, 1), "Attach to a process first (left panel).");

    // Neither a 32-bit target nor a failed architecture query permits x64 code.
    std::string architectureError;
    const auto architecture = attached ? app.target.architecture(&architectureError) : hx::TargetArchitecture::Unknown;
    const bool is32 = architecture == hx::TargetArchitecture::X86;
    if (is32)
        ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.42f, 1),
                           "This target is a 32-bit (x86) process. The assembler emits x64 code, "
                           "so Check/Enable are disabled to avoid corrupting it.");
    if (attached && architecture == hx::TargetArchitecture::Unknown)
        ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.42f, 1), "%s; Check/Enable are disabled.", architectureError.c_str());
    const bool canRun = architecture == hx::TargetArchitecture::X64;

    ImGui::Separator();

    ImGui::SetNextItemWidth(200);
    ImGui::InputTextWithHint("##aaname", "script name", app.aaName, sizeof(app.aaName));
    ImGui::SameLine();
    if (ImGui::Button("Load")) {
        std::string p = pick_file(false, L"Auto-assembler script\0*.asm;*.txt\0All files\0*.*\0", L"asm");
        if (!p.empty()) {
            std::string source, error;
            std::string_view name;
            if (!hx::read_file(u2w(p), hx::kMaxAsmSource, source, &error) ||
                !ui_buffer_text(app.aaName, sizeof(app.aaName), name)) {
                app.aaStatus = "script load failed: " + (error.empty() ? "unterminated editor name" : error);
                app.aaErr = true;
                app.aaErrLine = 0;
                app.addlog(app.aaStatus);
            } else if (import_aa_editor(app, source, name)) {
                app.aaStatus = "loaded " + p;
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Save")) {
        std::string p = pick_file(true, L"Auto-assembler script\0*.asm\0All files\0*.*\0", L"asm");
        if (!p.empty()) {
            std::string_view source;
            std::string error;
            if (!ui_buffer_text(app.aaCode, sizeof(app.aaCode), source) ||
                !hx::save_file(u2w(p), source, &error)) {
                app.aaStatus = "script save failed: " + (error.empty() ? "unterminated editor source" : error);
                app.aaErr = true;
                app.addlog(app.aaStatus);
            } else {
                app.aaStatus = "saved " + p;
                app.aaErr = false;
                app.addlog(app.aaStatus);
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) { app.aaCode[0] = 0; app.aaNotes.clear(); }

    ImGui::InputTextMultiline("##aacode", app.aaCode, sizeof(app.aaCode), ImVec2(-1, 270),
                              ImGuiInputTextFlags_AllowTabInput);

    // Launch the script on a worker. A large module AOB scan runs here, not on the
    // UI thread, and can be cancelled. The UI polls and publishes when it finishes.
    auto run_script = [&](bool dry) {
        if (app.aaRunning.load()) return;
        if (app.aaThread.joinable()) app.aaThread.join();
        // Everything the worker needs is copied on the UI thread.
        std::vector<hx::ActiveScript> busy = code_patch_owners(app);
        std::string source(app.aaCode);
        std::string name(app.aaName);
        app.aaActive.reserve(app.aaActive.size() + 1);
        app.aaErr = false;
        app.aaErrLine = 0;
        app.aaNotes.clear();
        app.aaStatus = dry ? "checking..." : "applying...";
        app.aaCancel = false;
        app.aaProgress = 0.0f;
        {
            std::lock_guard<std::mutex> lk(app.aaMtx);
            app.aaDone = false;
            app.aaJobDry = dry;
        }
        app.aaRunning = true;
        app.aaThread = std::thread([&app, dry, busy = std::move(busy), source = std::move(source),
                                    name = std::move(name)]() mutable {
            hx::ActiveScript act;
            hx::AsmResult res;
            bool ok = false;
            try {
                ok = hx::asm_enable(app.target, source, name, act, res, dry, &busy,
                                    &app.aaCancel, &app.aaProgress);
            } catch (const std::bad_alloc&) {
                res.error = "not enough memory to prepare this script";
            } catch (...) {
                res.error = "the assembler stopped unexpectedly";
            }
            std::lock_guard<std::mutex> lk(app.aaMtx);
            app.aaJobOk = ok;
            app.aaJobLine = res.line;
            app.aaJobError = res.error;
            app.aaJobNotes = std::move(res.notes);
            app.aaJobScript = std::move(act);
            app.aaDone = true;
            app.aaRunning = false;
        });
    };

    // Publish a finished worker on the UI thread.
    auto poll_script = [&]() {
        if (!app.aaDone) return;
        std::lock_guard<std::mutex> lk(app.aaMtx);
        if (!app.aaDone) return;
        app.aaDone = false;
        const bool dry = app.aaJobDry;
        const bool ok = app.aaJobOk;
        const bool owns = !app.aaJobScript.restore.empty() || !app.aaJobScript.allocs.empty();
        if (owns) app.aaActive.push_back(std::move(app.aaJobScript));
        app.aaNotes = std::move(app.aaJobNotes);
        app.aaErr = !ok;
        app.aaErrLine = app.aaJobLine;
        if (!ok) {
            app.aaStatus = "error: " + app.aaJobError;
            app.addlog("auto-asm failed: " + app.aaJobError);
            return;
        }
        if (dry) {
            app.aaStatus = "check passed - script assembles cleanly (nothing written)";
            app.addlog("auto-asm check passed");
        } else {
            app.aaStatus = "enabled: " + app.aaActive.back().name;
            app.addlog("auto-asm enabled: " + app.aaActive.back().name);
            app.toast("script enabled");
        }
    };
    poll_script();

    // Evaluate the disabled condition ONCE. Reading app.aaRunning twice is a bug:
    // the worker can finish between BeginDisabled and EndDisabled, so the second
    // read is false and ImGui::EndDisabled() runs with nothing on its stack
    // ("Calling EndDisabled() too many times!").
    const bool scriptBusy = !canRun || app.aaRunning.load();
    if (scriptBusy) ImGui::BeginDisabled();
    if (ImGui::Button("Enable (apply)")) run_script(false);
    ImGui::SameLine();
    if (ImGui::Button("Check (no writes)")) run_script(true);
    if (scriptBusy) ImGui::EndDisabled();
    if (app.aaRunning.load()) {
        ImGui::SameLine();
        ImGui::ProgressBar(app.aaProgress.load(), ImVec2(160, 0));
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) app.aaCancel = true;
    }
    ImGui::SameLine();
    // The pipeline's last step: a cave script becomes a real trainer cheat, so
    // it can be hotkeyed, saved to .hexforge, and shipped in an exported .exe.
    if (ImGui::Button("Add to Trainer")) {
        hx::Cheat c;
        std::string_view source, name;
        if (!ui_buffer_text(app.aaCode, sizeof(app.aaCode), source) ||
            !ui_buffer_text(app.aaName, sizeof(app.aaName), name) || !fits_ui_text(name, sizeof(c.label))) {
            app.addlog("script Trainer conversion failed: source/name must be terminated and the label must fit 47 bytes");
        } else {
            c.kind = 2;
            c.script.assign(source);
            copy_ui_text(c.label, name);
            snprintf(c.value, sizeof(c.value), "script");
            c.mode = 0;
            c.freeze = false;
            app.cheats.push_back(std::move(c));
            app.gotoTrainer = true;
            app.hotkeysDirty = true;
            app.toast("script added to Trainer");
            app.addlog("auto-asm script added to the trainer table: " + std::string(name));
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Turns this script into a trainer cheat (hotkey + Export Trainer).\n"
                          "It re-applies itself every session, so it survives target restarts.");
    ImGui::SameLine();
    ImGui::TextDisabled("Check validates caves/labels/encodings without touching the target.");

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
    const auto lifetimes = app.target.exec_allocations();
    const size_t retained = (size_t)std::count_if(lifetimes.begin(), lifetimes.end(), [](const auto& cave) {
        return cave.life != hx::ExecAllocationLife::Unpublished;
    });
    if (retained) {
        ImGui::TextDisabled("Retained code caves: %zu. Published memory stays owned until target exit.", retained);
        ImGui::TextDisabled("Disable restores entries, not saved code references. Switching/closing can wait for exit.");
    }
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
            import_aa_editor(app, app.aaActive[i].source, app.aaActive[i].name);
        }
        ImGui::PopID();
    }
    if (app.aaActive.empty())
        ImGui::TextDisabled("No active byte-undo records. Published cave lifetime remains owned separately.");
    if (disableIdx >= 0 && (size_t)disableIdx < app.aaActive.size()) {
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
            "                 register the target still needs.\n"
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
        ImGui::TextDisabled("Note: closing Hexforge leaves active patches in the target (like Cheat Engine). "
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
                writeTyped(app, w.addr, scanTypeOf(w.type), w.value);
            ImGui::SameLine();
            if (ImGui::SmallButton("Hex")) snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)w.addr);
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) removeIdx = (int)i;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (removeIdx >= 0 && (size_t)removeIdx < app.watches.size()) app.watches.erase(app.watches.begin() + removeIdx);
}

// ── Find what writes/accesses an address (debugger + hardware breakpoint) ─────
// A trap RIP points just *after* the instruction that touched the address, so the
// interesting instruction starts some bytes earlier. Decode backward to the
// instruction boundary that ends exactly at `rip`. Returns false if no boundary
// is found. This is the single source of truth for "where does the writer start",
// used by Disasm / Make AOB / Make Sig / +NOP so they can never disagree.
static bool writer_start(App& app, uintptr_t rip, uintptr_t* start, int* len) {
    if (start) *start = rip;
    if (len) *len = 0;
    uint8_t code[64] = {};
    const uintptr_t from = rip > 40 ? rip - 40 : rip;
    if (!app.target.read(from, code, sizeof(code))) return false;
    const size_t target = (size_t)(rip - from);
    if (target > sizeof(code)) return false;

    ZydisDecoder dec;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);
    for (size_t c = 0; c <= target; ++c) {
        size_t off = c;
        while (off < sizeof(code)) {
            ZydisDecodedInstruction ins;
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&dec, nullptr, code + off,
                                                            sizeof(code) - off, &ins)))
                break;
            if (off + ins.length == target) {
                if (start) *start = from + c;
                if (len) *len = (int)(target - c);
                return true;
            }
            if (off + ins.length > target) break;
            off += ins.length;
        }
    }
    return false;
}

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

// Build a restart-proof signature for the instruction that ends at `rip`.
//
// Finds the instruction boundary that ends exactly at the write address, then
// grows a wildcarded signature one instruction at a time until it is unique in
// executable memory. Returns the text form ("48 8B ?? ?? ..."), or empty when the
// instruction cannot be decoded. `confidence` reports whether the result is
// unique and long enough to survive a rebuild.
static std::string make_signature_from_rip(App& app, uintptr_t rip, int* writerLen,
                                           hx::SignatureConfidence* confidence,
                                           size_t* matchCount, size_t* fixedBytes) {
    if (writerLen) *writerLen = 0;
    if (confidence) *confidence = hx::SignatureConfidence::Unusable;
    if (matchCount) *matchCount = 0;
    if (fixedBytes) *fixedBytes = 0;

    uint8_t code[96] = {};
    const uintptr_t start = rip > 40 ? rip - 40 : rip;
    if (!app.target.read(start, code, sizeof(code))) return "";
    const size_t target = (size_t)(rip - start);

    ZydisDecoder dec;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    for (size_t c = 0; c <= target; ++c) {
        size_t off = c;
        bool aligned = false;
        while (off < sizeof(code)) {
            ZydisDecodedInstruction ins;
            if (!ZYAN_SUCCESS(ZydisDecoderDecodeInstruction(&dec, nullptr, code + off, sizeof(code) - off, &ins)))
                break;
            if (off + ins.length == target) { aligned = true; break; }
            if (off + ins.length > target) break;
            off += ins.length;
        }
        if (!aligned) continue;

        const size_t anchorLen = target - c;
        if (writerLen) *writerLen = (int)anchorLen;

        // Grow until unique, preferring the shortest that also has enough fixed
        // bytes to be meaningful.
        hx::CodeSignature best;
        size_t bestMatches = 0;
        for (size_t n = 1; n <= 4; ++n) {
            hx::CodeSignature sig;
            auto built = hx::build_code_signature(code + c, sizeof(code) - c, anchorLen, n, sig);
            if (!built.ok()) break;
            const size_t matches = app.target.pattern_match_count(sig.bytes, sig.mask, 3, true);
            best = sig;
            bestMatches = matches;
            if (matches == 1 && hx::signature_fixed_bytes(sig) >= 6) break;
        }
        if (best.empty()) return "";
        if (confidence) *confidence = hx::signature_confidence(bestMatches, hx::signature_fixed_bytes(best));
        if (matchCount) *matchCount = bestMatches;
        if (fixedBytes) *fixedBytes = hx::signature_fixed_bytes(best);
        return hx::format_signature(best);
    }
    return "";
}

static void drawFindWrites(App& app) {
    bool attached = app.target.attached();
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "Find what writes/reads an address");
    ImGui::TextWrapped("Arms a CPU hardware breakpoint and records the exact instructions that touch this address. "
                       "This is how you discover shared code (e.g. the ammo-decrement that hits every weapon). "
                       "The tool becomes the target's debugger while running; click Stop to detach cleanly.");
    ImGui::Spacing();
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.71f, 0.33f, 1.0f));
    ImGui::TextWrapped("KNOWN LIMITATION: Find Writes is the only feature that uses Windows hardware breakpoints. "
                       "In the debug-detach window, under heavy thread churn, Windows can deliver a breakpoint "
                       "exception after the debugger has detached, which terminates the target process "
                       "(STATUS_SINGLE_STEP). This is a documented Windows debug-API limitation (LLVM PR #115712, "
                       "GDB windows-nat.c), not a HexForge defect. HexForge fails closed (no corruption, no forced "
                       "detach with debt), but the target process can die. Measured: 1/40 native runs on an idle "
                       "host, 5/40 under CPU contention. Do not point this at a process whose termination is "
                       "unacceptable.");
    ImGui::PopStyleColor();
    // The acknowledgement is what makes risk explicit: clearing it disables Start
    // again. BeginDisabled is the affordance; the explicit check is a belt-and-
    // braces guard if a future change drops the disable.
    ImGui::Checkbox("I understand Find Writes can terminate the target process, and accept that risk", &app.watchRiskAck);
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

    bool pending = app.watch.pending();
    if (!pending) {
        if (!app.watchRiskAck) ImGui::BeginDisabled();
        const bool clicked = ImGui::Button("Start watching", ImVec2(140, 0));
        if (!app.watchRiskAck) ImGui::EndDisabled();
        if (clicked && !app.watchRiskAck)
            app.addlog("watch start refused: acknowledge the documented hardware-breakpoint risk first");
        else if (clicked && app.watchAddr[0]) {
            uint64_t address = 0;
            std::string err;
            if (!hx::parse_uint64(app.watchAddr, 16, address) || !address || address > UINTPTR_MAX)
                app.addlog("watch start failed: enter a complete nonzero hexadecimal address");
            else if (!app.watch.start(app.target, static_cast<uintptr_t>(address), app.watchSize, app.watchWrite, err))
                app.addlog("watch start failed: " + err);
            else app.addlog("watch started @ " + std::string(app.watchAddr));
        }
    } else {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.7f, 0.25f, 0.25f, 1));
        if (ImGui::Button(app.watch.running() ? "Stop" : "Retry Stop", ImVec2(140, 0))) {
            std::string error;
            if (!app.watch.stop(&error)) app.addlog("watch stop retained recovery: " + error);
            else app.addlog("watch stopped; debugger ownership released");
        }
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
                // Point at the START of the writing instruction, not an arbitrary
                // few bytes before the trap RIP (that used to land mid-instruction,
                // so the Disasm tab opened 3-4 bytes past the hit).
                uintptr_t wstart = hits[i].rip;
                int wlen = 0;
                if (!writer_start(app, hits[i].rip, &wstart, &wlen)) wstart = hits[i].rip;
                snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)wstart);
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
                    // Signature reconstruction supplies a candidate, not safe code admission.
                    snprintf(app.luaCode, sizeof(app.luaCode),
                             "-- auto-generated from Find Writes\n"
                             "local hit = umf.aob(\"%s\")\n"
                              "-- This is an unverified candidate, not patch admission.\n"
                              "if hit then umf.log(string.format('candidate @ %%X; extent %d bytes', hit))\n"
                             "else umf.log('pattern not found') end\n",
                             aob.c_str(), wlen);
                    app.addlog("AOB from writer @ " + addr_to_module(app, hits[i].rip) + " = " + aob);
                    app.toast("AOB copied -> Scanner + Lua candidate preview");
                } else {
                    app.toast("could not rebuild the instruction");
                }
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Make Sig")) {
                int wlen = 0;
                size_t matches = 0, fixed = 0;
                hx::SignatureConfidence conf = hx::SignatureConfidence::Unusable;
                std::string sig = make_signature_from_rip(app, hits[i].rip, &wlen, &conf, &matches, &fixed);
                if (!sig.empty()) {
                    snprintf(app.aobText, sizeof(app.aobText), "%s", sig.c_str());
                    app.scanKind = 1;
                    ImGui::SetClipboardText(sig.c_str());
                    const char* cname = hx::signature_confidence_name(conf);
                    app.addlog(std::string("signature (") + cname + ", " + std::to_string(matches) +
                               " match" + (matches == 1 ? "" : "es") + ", " + std::to_string(fixed) +
                               " fixed bytes) = " + sig);
                    if (conf == hx::SignatureConfidence::Unique)
                        app.toast("unique restart-proof signature copied");
                    else
                        app.toast("signature is not unique - extend the code or pick another site");
                } else {
                    app.toast("could not decode the writer instruction");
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

static constexpr size_t kMaxStructText = 8u << 20;
static constexpr size_t kMaxStructFields = 16384;
static constexpr size_t kMaxStructClassBytes = 4096;

struct StructLayoutText {
    std::vector<StructField> fields;
    std::string className;
};

static bool struct_edit_context_valid(const App& app, uintptr_t base) {
    if (app.structEdit < 0 || (size_t)app.structEdit >= app.structFields.size() ||
        !app.target.attached() || app.structEditPid != app.target.pid() || base != app.structEditBase) return false;
    const auto& field = app.structFields[(size_t)app.structEdit];
    uintptr_t address = 0;
    return field.type == app.structEditType && field.offset == app.structEditOffset &&
           struct_field_span(base, field.offset, field.type, address) && address == app.structEditAddr;
}

static void clear_struct_layout(App& app) {
    cancel_struct_edit(app);
    app.structFields.clear();
    app.structClass.clear();
    app.structStatus.clear();
}

static bool struct_add_field(App& app) {
    if (app.structFields.size() >= kMaxStructFields) {
        app.addlog("Struct add field failed: the 16384-field budget is full");
        return false;
    }
    StructField field;
    if (!app.structFields.empty()) {
        const auto& last = app.structFields.back();
        if (!valid_field_type(last.type) || last.offset < 0 || last.offset > INT_MAX - kFieldTypes[last.type].size) {
            app.addlog("Struct add field failed: invalid type or signed offset overflow");
            return false;
        }
        field.offset = last.offset + kFieldTypes[last.type].size;
    }
    try { app.structFields.push_back(field); }
    catch (const std::bad_alloc&) { app.addlog("Struct add field failed: not enough memory"); return false; }
    cancel_struct_edit(app);
    return true;
}

static bool struct_remove_field(App& app, size_t index) {
    if (index >= app.structFields.size()) return false;
    cancel_struct_edit(app);
    app.structFields.erase(app.structFields.begin() + index);
    return true;
}

// Read an MSVC RTTI class name for a polymorphic object at `base`.
//   [base]      -> vtable
//   [vtable-8]  -> CompleteObjectLocator (COL)
//   [COL+12]    -> image-relative pointer to a TypeDescriptor
//   [TD+16]     -> mangled name, e.g. ".?AVPlayer@@"
// The image base is the module that contains the COL. Returns "" when the
// object isn't polymorphic or anything looks wrong - this is best-effort.
static std::string rtti_class_name(App& app, uintptr_t base) {
    uintptr_t address = 0;
    if (!checked_span(base, 0, 8, address)) return "";
    uintptr_t vt = 0;
    if (!app.target.read(address, &vt, 8) || vt < 0x10000) return "";
    uintptr_t col = 0;
    if (!checked_span(vt - 8, 0, 8, address) || !app.target.read(address, &col, 8) || col < 0x10000) return "";

    uintptr_t modBase = 0;
    for (const auto& m : app.modules)
        if (col >= m.base && col - m.base < m.size) { modBase = m.base; break; }
    if (!modBase) return "";

    uint32_t tdRel = 0;
    if (!checked_span(col, 12, 4, address) || !app.target.read(address, &tdRel, 4) || !tdRel) return "";
    char raw[160] = {};
    uintptr_t descriptor = 0;
    if (!checked_span(modBase, tdRel, 16, descriptor) ||
        !checked_span(descriptor, 16, sizeof(raw) - 1, address) ||
        !app.target.read(address, raw, sizeof(raw) - 1)) return "";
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
    clear_struct_layout(app);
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
        uintptr_t address = 0;
        if (!checked_span(base, (size_t)off, 8, address) || !app.target.read(address, b, 8)) break;

        uintptr_t q = 0;
        memcpy(&q, b, 8);
        bool looks_ptr = false;
        if (q >= 0x10000 && q < 0x00007FFFFFFFFFFFULL) {
            uint8_t probe = 0;
            looks_ptr = checked_span(q, 0, 1, address) && app.target.read(address, &probe, 1);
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

static bool read_struct_field(const App& app, uintptr_t base, int offset, int type,
                              uint8_t (&out)[32], std::string* error = nullptr) {
    uintptr_t address = 0;
    if (!struct_field_span(base, offset, type, address))
        return input_error(error, "invalid Struct type, offset, or address span");
    uint8_t staged[32] = {};
    if (!app.target.read(address, staged, (size_t)kFieldTypes[type].size))
        return input_error(error, "could not read the complete Struct field");
    memcpy(out, staged, sizeof(staged));
    return true;
}

static std::string format_struct_bytes(App& app, const uint8_t* b, int type, bool editable) {
    if (!valid_field_type(type)) return "??";
    char out[128] = {};
    const char* tn = kFieldTypes[type].name;
    if (!strcmp(tn, "int32"))   snprintf(out, sizeof(out), "%d", unpack_value<int32_t>(b));
    else if (!strcmp(tn, "uint32")) snprintf(out, sizeof(out), "%u", unpack_value<uint32_t>(b));
    else if (!strcmp(tn, "float"))  snprintf(out, sizeof(out), editable ? "%.9g" : "%.4f", unpack_value<float>(b));
    else if (!strcmp(tn, "int64"))  snprintf(out, sizeof(out), "%lld", (long long)unpack_value<int64_t>(b));
    else if (!strcmp(tn, "double")) snprintf(out, sizeof(out), editable ? "%.17g" : "%.6f", unpack_value<double>(b));
    else if (!strcmp(tn, "int16"))  snprintf(out, sizeof(out), "%d", unpack_value<int16_t>(b));
    else if (!strcmp(tn, "uint16")) snprintf(out, sizeof(out), "%u", (unsigned)unpack_value<uint16_t>(b));
    else if (!strcmp(tn, "int8"))   snprintf(out, sizeof(out), "%d", unpack_value<int8_t>(b));
    else if (!strcmp(tn, "uint8"))  snprintf(out, sizeof(out), "%u", (unsigned)b[0]);
    else if (!strcmp(tn, "bool"))   snprintf(out, sizeof(out), "%s", b[0] ? "true" : "false");
    else if (!strcmp(tn, "vec3"))   snprintf(out, sizeof(out), editable ? "%.9g, %.9g, %.9g" : "%.3f, %.3f, %.3f",
                                             unpack_value<float>(b), unpack_value<float>(b + 4), unpack_value<float>(b + 8));
    else if (!strcmp(tn, "string")) {
        size_t length = 0;
        while (length < 32 && b[length]) ++length;
        bool printable = true;
        for (size_t i = 0; i < 16 && i < length; ++i)
            if (b[i] < 0x20 || b[i] > 0x7E) { printable = false; break; }
        return editable || printable ? std::string((const char*)b, length) : "(not text)";
    } else if (!strcmp(tn, "pointer")) {
        uint64_t p = unpack_value<uint64_t>(b);
        std::string mod = !editable && p <= UINTPTR_MAX ? addr_to_module(app, (uintptr_t)p) : "";
        if (!mod.empty()) snprintf(out, sizeof(out), "%016llX -> %s", (unsigned long long)p, mod.c_str());
        else snprintf(out, sizeof(out), "%016llX", (unsigned long long)p);
    } else if (!strcmp(tn, "hex64")) {
        snprintf(out, sizeof(out), "%016llX", (unsigned long long)unpack_value<uint64_t>(b));
    } else {
        return "??";
    }
    return out;
}

static std::string struct_field_text(App& app, uintptr_t base, int offset, int type, bool editable = false) {
    uint8_t bytes[32] = {};
    if (!read_struct_field(app, base, offset, type, bytes)) return "??";
    return format_struct_bytes(app, bytes, type, editable);
}

static bool parse_struct_value(int type, std::string_view text, uint8_t (&out)[32], std::string* error = nullptr) {
    if (!valid_field_type(type)) return input_error(error, "invalid Struct field type");
    if (text.find('\0') != std::string_view::npos) return input_error(error, "embedded NUL in a Struct value");
    uint8_t staged[32] = {};
    const char* tn = kFieldTypes[type].name;
    int sharedType = -1;
    if (struct_trainer_type(type, sharedType)) {
        if (!hx::parse_typed_value(scanTypeOf(sharedType), text, staged, error)) return false;
    } else if (!strcmp(tn, "string")) {
        if (text.size() > 31) return input_error(error, "string fields allow at most 31 payload bytes");
        if (!text.empty()) memcpy(staged, text.data(), text.size());
    } else if (!strcmp(tn, "bool")) {
        text = trim_input(text);
        if (text_equal_ci(text, "true") || text == "1") staged[0] = 1;
        else if (!text_equal_ci(text, "false") && text != "0")
            return input_error(error, "bool must be true, false, 0, or 1");
    } else if (!strcmp(tn, "vec3")) {
        size_t start = 0;
        for (int i = 0; i < 3; ++i) {
            size_t comma = text.find(',', start);
            if ((i < 2 && comma == std::string_view::npos) || (i == 2 && comma != std::string_view::npos))
                return input_error(error, "vec3 requires exactly three comma-separated finite floats");
            std::string_view token = text.substr(start, comma == std::string_view::npos ? comma : comma - start);
            if (!hx::parse_typed_value(hx::ScanType::F32, token, staged + i * 4, error)) return false;
            if (!std::isfinite(unpack_value<float>(staged + i * 4))) return input_error(error, "vec3 components must be finite");
            if (i < 2) start = comma + 1;
        }
    } else if (!strcmp(tn, "pointer") || !strcmp(tn, "hex64")) {
        uint64_t value = 0;
        if (!parse_hex_uint(text, value)) return input_error(error, "pointer/hex64 requires complete unsigned hexadecimal");
        memcpy(staged, &value, sizeof(value));
    } else if (!strcmp(tn, "uint8") || !strcmp(tn, "uint16") || !strcmp(tn, "uint32")) {
        text = trim_input(text);
        uint64_t value = 0;
        int base = text.size() >= 2 && text[0] == '0' && (text[1] == 'x' || text[1] == 'X') ? 16 : 10;
        uint64_t maximum = !strcmp(tn, "uint8") ? UINT8_MAX : !strcmp(tn, "uint16") ? UINT16_MAX : UINT32_MAX;
        if (text.empty() || text.front() == '-' || text.front() == '+' ||
            !hx::parse_uint64(text, base, value) || value > maximum)
            return input_error(error, "unsigned Struct value is invalid or out of range");
        if (!strcmp(tn, "uint8")) { uint8_t v = (uint8_t)value; memcpy(staged, &v, sizeof(v)); }
        else if (!strcmp(tn, "uint16")) { uint16_t v = (uint16_t)value; memcpy(staged, &v, sizeof(v)); }
        else { uint32_t v = (uint32_t)value; memcpy(staged, &v, sizeof(v)); }
    } else return input_error(error, "unsupported Struct value type");
    memcpy(out, staged, sizeof(staged));
    return true;
}

static bool struct_write_field(App& app, uintptr_t base, int offset, int type, std::string_view text,
                                std::string* error = nullptr) {
    uintptr_t address = 0;
    if (!struct_field_span(base, offset, type, address))
        return input_error(error, "invalid Struct type, offset, or address span");
    uint8_t bytes[32] = {};
    if (!parse_struct_value(type, text, bytes, error)) return false;
    if (!app.target.write(address, bytes, (size_t)kFieldTypes[type].size))
        return input_error(error, "could not write the complete Struct field");
    return true;
}

static bool begin_struct_edit(App& app, size_t index, uintptr_t base) {
    std::string error;
    if (index >= app.structFields.size() || index > INT_MAX) {
        app.addlog("Struct edit failed: stale field index");
        return false;
    }
    const auto& field = app.structFields[index];
    uint8_t bytes[32] = {};
    uintptr_t address = 0;
    if (!struct_field_span(base, field.offset, field.type, address) ||
        !read_struct_field(app, base, field.offset, field.type, bytes, &error)) {
        app.addlog("Struct edit failed: " + (error.empty() ? "invalid field span" : error));
        return false;
    }
    std::string text = format_struct_bytes(app, bytes, field.type, true);
    if (!copy_ui_text(app.structEditBuf, text)) {
        app.addlog("Struct edit failed: the complete editable value does not fit");
        return false;
    }
    app.structEdit = (int)index;
    app.structEditBase = base;
    app.structEditAddr = address;
    app.structEditOffset = field.offset;
    app.structEditType = field.type;
    app.structEditPid = app.target.pid();
    return true;
}

static bool commit_struct_edit(App& app, uintptr_t base) {
    if (!struct_edit_context_valid(app, base)) {
        app.addlog("Struct write failed: stale field, type, base, or target context");
        cancel_struct_edit(app);
        return false;
    }
    std::string error;
    if (!struct_write_field(app, app.structEditBase, app.structEditOffset, app.structEditType, app.structEditBuf, &error)) {
        app.addlog("Struct write failed: " + error);
        app.toast("Struct write failed - see Log");
        return false;
    }
    std::string_view name;
    const auto& field = app.structFields[(size_t)app.structEdit];
    if (!ui_buffer_text(field.name, sizeof(field.name), name) || name.empty()) name = "field";
    app.addlog("struct write " + std::string(name) + " = " + app.structEditBuf);
    cancel_struct_edit(app);
    return true;
}

static bool follow_struct_field(App& app, uintptr_t base, size_t index) {
    if (index >= app.structFields.size()) { app.addlog("Struct follow failed: stale field index"); return false; }
    const auto& field = app.structFields[index];
    uint8_t bytes[32] = {};
    std::string error;
    if (field.type != field_type_by_name("pointer") ||
        !read_struct_field(app, base, field.offset, field.type, bytes, &error)) {
        app.addlog("Struct follow failed: " + (error.empty() ? "not a pointer field" : error));
        return false;
    }
    uint64_t pointer = unpack_value<uint64_t>(bytes);
    if (!pointer || pointer > UINTPTR_MAX) { app.addlog("Struct follow failed: invalid pointer address"); return false; }
    app.structBack.push_back(base);
    snprintf(app.structAddr, sizeof(app.structAddr), "%llX", (unsigned long long)pointer);
    struct_analyze(app, (uintptr_t)pointer);
    return true;
}

// .hxs layout file: type names (not indices) so the file survives reordering.
static bool parse_struct_layout_text(std::string_view text, StructLayoutText& out, std::string* error = nullptr) {
    try {
        StructLayoutText staged;
        bool header = false;
        bool ok = parse_text_rows(text, kMaxStructText, kMaxStructFields + 2, kMaxMapRowBytes,
            [&](std::string_view row) {
                if (row.empty()) return true;
                if (row == "HEXSTRUCT1") {
                    if (header || !staged.fields.empty()) return input_error(error, "duplicate or misplaced HEXSTRUCT1 header");
                    header = true;
                    return true;
                }
                if (row.front() == '#') {
                    if (row.substr(0, 7) == "#CLASS=") {
                        if (row.size() - 7 > kMaxStructClassBytes) return input_error(error, "class name exceeds 4096 bytes");
                        staged.className.assign(row.substr(7));
                    }
                    return true;
                }
                if (staged.fields.size() >= kMaxStructFields) return input_error(error, "too many Struct fields");
                size_t p1 = row.find('|');
                if (p1 == std::string_view::npos) return input_error(error, "expected offset|type|optional name");
                size_t p2 = row.find('|', p1 + 1);
                uint64_t offset = 0;
                if (!parse_hex_uint(row.substr(0, p1), offset) || offset > INT_MAX)
                    return input_error(error, "Struct offset must be nonnegative hexadecimal at most INT_MAX");
                std::string_view type = row.substr(p1 + 1, p2 == std::string_view::npos ? p2 : p2 - p1 - 1);
                StructField field;
                field.offset = (int)offset;
                field.type = field_type_by_name(type);
                if (!valid_field_type(field.type)) return input_error(error, "unknown Struct type name");
                std::string_view name = p2 == std::string_view::npos ? std::string_view() : row.substr(p2 + 1);
                if (!copy_ui_text(field.name, name)) return input_error(error, "field name exceeds 47 bytes");
                staged.fields.push_back(field); // Order and overlapping interpretations are intentional.
                return true;
            }, error);
        if (!ok) return false;
        if (!header && staged.fields.empty()) return input_error(error, "empty layout requires an explicit HEXSTRUCT1 header");
        out = std::move(staged);
        return true;
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to parse the Struct layout"); }
}

static bool serialize_struct_layout_text(const std::vector<StructField>& fields, std::string_view className,
                                         std::string& out, std::string* error = nullptr) {
    if (fields.size() > kMaxStructFields || className.size() > kMaxStructClassBytes ||
        className.find('\0') != std::string_view::npos || className.find_first_of("\r\n") != std::string_view::npos)
        return input_error(error, "invalid class name or too many Struct fields to save");
    try {
        std::string staged = "HEXSTRUCT1\n";
        if (!className.empty()) { staged += "#CLASS="; staged += className; staged += '\n'; }
        for (const auto& field : fields) {
            std::string_view name;
            if (!valid_field_type(field.type) || field.offset < 0 ||
                !ui_buffer_text(field.name, sizeof(field.name), name) || name.find_first_of("\r\n") != std::string_view::npos)
                return input_error(error, "invalid field type, offset, or name to save");
            char prefix[32];
            int count = snprintf(prefix, sizeof(prefix), "%X|%s|", (unsigned)field.offset, kFieldTypes[field.type].name);
            if (count < 0 || (size_t)count >= sizeof(prefix)) return input_error(error, "field prefix cannot be serialized completely");
            std::string row = prefix;
            row += name;
            if (row.size() > kMaxMapRowBytes || row.size() + 1 > kMaxStructText - staged.size())
                return input_error(error, "serialized layout exceeds a text or physical-row budget");
            staged += row;
            staged += '\n';
        }
        StructLayoutText checked;
        if (!parse_struct_layout_text(staged, checked, error)) return false;
        out.swap(staged);
        return true;
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to serialize the Struct layout"); }
}

static bool load_struct_layout_text(App& app, std::string_view text, std::string* error = nullptr) {
    StructLayoutText staged;
    std::string why;
    auto fail = [&] {
        app.addlog("Struct layout load failed: " + why);
        return input_error(error, why);
    };
    if (!parse_struct_layout_text(text, staged, &why)) return fail();
    try {
        std::string status = std::to_string(staged.fields.size()) + " fields loaded";
        app.structFields.swap(staged.fields);
        app.structClass.swap(staged.className);
        app.structStatus.swap(status);
        cancel_struct_edit(app);
        return true;
    } catch (const std::bad_alloc&) { why = "not enough memory to prepare the layout status"; return fail(); }
}

static bool save_struct_layout(App& app, const std::string& path) {
    std::string text, error;
    if (!serialize_struct_layout_text(app.structFields, app.structClass, text, &error) ||
        !hx::save_file(u2w(path), text, &error)) {
        app.addlog("Struct layout save failed: " + error);
        return false;
    }
    return true;
}

static bool load_struct_layout(App& app, const std::string& path) {
    std::string text, error;
    if (!hx::read_file(u2w(path), kMaxStructText, text, &error)) {
        app.addlog("Struct layout load failed: " + error);
        return false;
    }
    return load_struct_layout_text(app, text);
}

// Emit a compilable C++ header for the current layout and save it next to the
// executable. The header asserts every offset and the total size at compile
// time, so a wrong offset becomes a build error instead of a silent misread.
// Refuses (and says why) rather than writing code that could not compile.
static void struct_export_cpp(App& app) {
    hx::StructSpec spec;
    if (app.structClass.empty()) {
        char name[64];
        snprintf(name, sizeof(name), "Struct_%s", app.structAddr[0] ? app.structAddr : "unknown");
        spec.name = name;
    } else {
        spec.name = app.structClass;
    }
    // The class name from RTTI can contain characters that are not identifiers
    // (namespaces, templates, '<'); reduce it to a safe identifier.
    std::string safe;
    for (char c : spec.name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                        (c >= '0' && c <= '9') || c == '_';
        safe.push_back(ok ? c : '_');
    }
    if (safe.empty() || (safe[0] >= '0' && safe[0] <= '9')) safe = "S_" + safe;
    spec.name = safe;

    spec.fields.reserve(app.structFields.size());
    for (const auto& f : app.structFields) {
        if (f.type < 0 || f.type >= kFieldTypeCount) continue;
        hx::StructFieldSpec fs;
        fs.offset = f.offset;
        fs.type = kFieldTypes[f.type].name;
        fs.name = f.name;
        spec.fields.push_back(std::move(fs));
    }

    auto result = hx::generate_struct_header(spec);
    if (!result.ok) {
        app.addlog("C++ export refused: " + result.error);
        app.structStatus = "export refused: " + result.error;
        return;
    }
    const std::string file = "hexforge_struct_" + spec.name + ".h";
    std::string error;
    if (!hx::save_file(exe_dir() + widen(file), result.header, &error)) {
        app.addlog("C++ export failed: " + error);
        return;
    }
    app.structStatus = "wrote " + file + " (" + std::to_string(result.size) + " bytes)";
    app.addlog("struct C++ header written: " + file);
}

static void drawStruct(App& app) {
    bool attached = app.target.attached();

    ImGui::SetNextItemWidth(200);
    if (ImGui::InputTextWithHint("##sa", "base address (hex)", app.structAddr, sizeof(app.structAddr))) cancel_struct_edit(app);
    ImGui::SameLine();
    uint64_t baseBits = 0;
    uintptr_t base = parse_hex_uint(app.structAddr, baseBits) && baseBits <= UINTPTR_MAX ? (uintptr_t)baseBits : 0;
    if (app.structEdit >= 0 && !struct_edit_context_valid(app, base)) cancel_struct_edit(app);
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
            base = prev;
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
    if (ImGui::Button("+ field")) struct_add_field(app);
    ImGui::SameLine();
    if (app.structFields.empty()) ImGui::BeginDisabled();
    if (ImGui::Button("Export C++")) struct_export_cpp(app);
    if (app.structFields.empty()) ImGui::EndDisabled();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Write a compilable header with static_assert(offsetof(...)) for every\n"
                          "field and sizeof(), next to the executable. Refuses overlapping or\n"
                          "misaligned layouts instead of emitting code that cannot compile.");
    ImGui::SameLine();
    if (ImGui::Button("Clear")) clear_struct_layout(app);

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
            uintptr_t addr = 0;
            bool spanOk = struct_field_span(base, fl.offset, fl.type, addr);
            ImGui::TableNextRow();
            ImGui::PushID((int)(9000 + i));

            ImGui::TableSetColumnIndex(0);
            ImGui::Text("+%X", fl.offset);
            if (spanOk && ImGui::IsItemHovered())
                ImGui::SetTooltip("%016llX", (unsigned long long)addr);

            ImGui::TableSetColumnIndex(1);
            ImGui::SetNextItemWidth(-1);
            if (ImGui::BeginCombo("##ty", valid_field_type(fl.type) ? kFieldTypes[fl.type].name : "invalid")) {
                for (int t = 0; t < kFieldTypeCount; ++t)
                    if (ImGui::Selectable(kFieldTypes[t].name, t == fl.type) && fl.type != t) {
                        fl.type = t;
                        cancel_struct_edit(app);
                    }
                ImGui::EndCombo();
            }
            spanOk = struct_field_span(base, fl.offset, fl.type, addr);

            ImGui::TableSetColumnIndex(2);
            ImGui::SetNextItemWidth(-1);
            ImGui::InputTextWithHint("##nm", "name it", fl.name, sizeof(fl.name));

            ImGui::TableSetColumnIndex(3);
            if (!spanOk) {
                ImGui::TextDisabled("invalid type/offset/span");
            } else if (app.structEdit == (int)i) {
                ImGui::SetNextItemWidth(-28);
                if (ImGui::InputText("##ev", app.structEditBuf, sizeof(app.structEditBuf),
                                     ImGuiInputTextFlags_EnterReturnsTrue)) commit_struct_edit(app, base);
                ImGui::SameLine();
                if (ImGui::SmallButton("x")) cancel_struct_edit(app);
            } else {
                std::string v = struct_field_text(app, base, fl.offset, fl.type);
                ImGui::TextUnformatted(v.c_str());
                if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(0)) begin_struct_edit(app, i, base);
            }

            ImGui::TableSetColumnIndex(4);
            ImGui::BeginDisabled(!spanOk);
            if (fl.type == field_type_by_name("pointer")) {
                if (ImGui::SmallButton("Follow")) followIdx = (int)i;
                ImGui::SameLine();
            }
            if (ImGui::SmallButton("Hex")) {
                snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)addr);
                app.pendingTab = "Hex";
            }
            ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) removeIdx = (int)i;

            if (ImGui::BeginPopupContextItem("fctx")) {
                if (ImGui::MenuItem("Edit value", nullptr, false, spanOk)) begin_struct_edit(app, i, base);
                if (ImGui::MenuItem("Add to Trainer", nullptr, false, spanOk)) {
                    int st = -1;
                    std::string error;
                    if (!struct_trainer_type(fl.type, st, &error)) {
                        app.addlog("Struct Trainer conversion failed: " + error);
                        app.toast("Struct type cannot be exported - see Log");
                    } else {
                        size_t previous = app.cheats.size();
                        add_cheat_from(app, addr, st);
                        if (app.cheats.size() > previous && !app.cheats.empty() && fl.name[0])
                            copy_ui_text(app.cheats.back().label, fl.name);
                    }
                }
                if (ImGui::MenuItem("Watch who writes this", nullptr, false, spanOk)) {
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

        bool followed = followIdx >= 0 && follow_struct_field(app, base, (size_t)followIdx);
        // A successful Follow replaced the layout; pending indices belonged to the old one.
        if (!followed && removeIdx >= 0) struct_remove_field(app, (size_t)removeIdx);
    }
    ImGui::EndChild();
}


// Push the cheat list to the runtime overlay: one row per cheat with its label,
// hotkey and current on/off. Called when the overlay is enabled and periodically
// so the overlay reflects changes made in the tool.
static void overlay_push_rows(App& app) {
    if (!app.rt.connected()) return;
    std::string err;
    app.rt.call("overlayBegin", "null", err);
    for (const auto& c : app.cheats) {
        std::string label(c.label);
        std::string params = "{\"label\":\"" + json_escape(label) + "\",\"hotkey\":\"" +
                             std::to_string(c.hotkey) + "\",\"on\":\"" +
                             (c.freeze || c.rtApplied ? "1" : "0") + "\"}";
        app.rt.call("overlayRow", params, err);
    }
    app.rt.call("overlayEnd", "null", err);
}

// Read back toggles the user clicked in-game and reflect them on the matching
// cheat. tick_trainer then applies/reverts the actual patch in this process.
static void overlay_poll_toggles(App& app) {
    if (!app.rt.connected()) return;
    for (int guard = 0; guard < 64; ++guard) {
        std::string err;
        std::string res = app.rt.call("overlayPoll", "null", err);
        if (res.empty()) return;
        int index = -1, on = 0;
        size_t ip = res.find("\"index\":");
        size_t op = res.find("\"on\":");
        if (ip != std::string::npos) index = atoi(res.c_str() + ip + 8);
        if (op != std::string::npos) on = atoi(res.c_str() + op + 5);
        if (index < 0) return;
        if ((size_t)index < app.cheats.size()) {
            app.cheats[(size_t)index].freeze = on != 0;
            app.addlog(std::string("overlay toggled '") + app.cheats[(size_t)index].label + "' " +
                       (on ? "ON" : "off"));
        }
    }
}

/* Extract and unescape a string field from a small JSON object. Used to show the
 * real Lua error from evalLua's reply, which the runtime now includes. */
static std::string json_string_field(const std::string& json, const char* key) {    std::string pat = std::string("\"") + key + "\":\"";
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
        } else {
            out += c;
        }
    }
    return out;
}

static bool lua_reply_ok(const std::string& res) {
    return res.find("\"ok\":true") != std::string::npos;
}

static std::string lua_reply_text(const std::string& res) {
    if (lua_reply_ok(res)) return "ok";
    std::string err = json_string_field(res, "error");
    return err.empty() ? res : ("error: " + err);
}

// Submit a Lua chunk without blocking the UI. The reply is collected by
// poll_lua_pending() on a later frame, however long the chunk takes.
// `cheatIndex >= 0` tags the reply as a Lua-cheat toggle (enable/disable).
static void lua_submit(App& app, const std::string& code, bool repl,
                       int cheatIndex = -1, bool enable = false) {
    if (!app.rt.connected()) { app.rtOutput = "error: not connected"; return; }
    if (app.luaPending) { app.toast("a Lua chunk is still running"); return; }
    std::string err;
    uint64_t id = app.rt.request("evalLua", "{\"code\":\"" + json_escape(code) + "\"}", err);
    if (!id) { app.rtOutput = "error: " + err; return; }
    app.luaPending = id;
    app.luaPendingStart = GetTickCount64();
    app.luaPendingCode = code;
    app.luaPendingRepl = repl;
    app.luaPendingCheat = cheatIndex;
    app.luaPendingEnable = enable;
    if (cheatIndex >= 0 && (size_t)cheatIndex < app.cheats.size())
        app.cheats[(size_t)cheatIndex].rtLuaPending = true;
    if (repl) {
        app.luaTranscript += "> " + code + "\n";
        if (app.luaTranscript.size() > 40000)
            app.luaTranscript.erase(0, app.luaTranscript.size() - 40000);
    } else if (cheatIndex < 0) {
        app.rtOutput = "running...";
    }
}

// Collect a finished async Lua reply. Safe to call every frame from any tab.
static void poll_lua_pending(App& app) {
    if (!app.luaPending) return;
    std::string res;
    if (!app.rt.take_result(app.luaPending, res)) {
        if (!app.rt.connected()) {
            app.luaPending = 0;
            app.rtOutput = "error: the runtime disconnected while Lua was running";
            app.luaPendingCode.clear();
            if (app.luaPendingCheat >= 0 && (size_t)app.luaPendingCheat < app.cheats.size())
                app.cheats[(size_t)app.luaPendingCheat].rtLuaPending = false;
            app.luaPendingCheat = -1;
        }
        return;
    }
    const bool ok = lua_reply_ok(res);
    const std::string text = lua_reply_text(res);
    if (app.luaPendingCheat >= 0 && (size_t)app.luaPendingCheat < app.cheats.size()) {
        Cheat& c = app.cheats[(size_t)app.luaPendingCheat];
        c.rtLuaPending = false;
        if (ok) {
            c.rtLuaOn = app.luaPendingEnable;
            c.rtError.clear();
            app.addlog(std::string("Lua cheat '") + c.label + "' " +
                       (app.luaPendingEnable ? "enabled" : "disabled"));
        } else {
            // A failed enable leaves the toggle OFF so it is not mistaken for ON.
            if (app.luaPendingEnable) c.freeze = false;
            c.rtError = text;
            app.addlog(std::string("Lua cheat '") + c.label + "' failed: " + text);
            app.toast("Lua cheat failed - see Log");
        }
    } else if (app.luaPendingRepl) {
        app.luaTranscript += text + "\n\n";
        if (app.luaTranscript.size() > 40000)
            app.luaTranscript.erase(0, app.luaTranscript.size() - 40000);
    } else {
        app.rtOutput = text;
    }
    app.luaErrorLine = ok ? 0 : hx::lua_error_line(text);
    app.luaPending = 0;
    app.luaPendingCode.clear();
    app.luaPendingCheat = -1;
}

static void drawRuntime(App& app) {    if (ImGui::Button("Refresh runtimes")) app.refreshProcs();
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
        if (ImGui::Button("Disconnect")) { app.rt.disconnect(); app.luaAutoRan = false; app.addlog("runtime disconnected"); }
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

    // ── In-game overlay ──────────────────────────────────────────────────────
    ImGui::Separator();
    ImGui::TextUnformatted("In-game overlay");
    ImGui::TextDisabled("Draws the cheat list over the target's D3D11 view so you can toggle in-game.");
    if (!connected) ImGui::BeginDisabled();
    if (!app.overlayArmed) {
        if (ImGui::Button("Show in-game overlay")) {
            std::string err;
            std::string res = app.rt.call("overlayArm", "null", err);
            if (res.find("true") != std::string::npos) {
                app.overlayArmed = true;
                overlay_push_rows(app);
                app.addlog("overlay armed; it appears on the target's next frame");
                app.toast("overlay armed");
            } else {
                app.addlog("overlay could not arm: " + (err.empty() ? res : err));
                app.toast("overlay failed - see Log");
            }
        }
    } else {
        if (ImGui::Button("Push rows now")) overlay_push_rows(app);
        ImGui::SameLine();
        if (ImGui::Button("Hide overlay")) {
            std::string err;
            app.rt.call("overlayDisable", "null", err);
            app.overlayArmed = false;
            app.addlog("overlay disabled");
        }
    }
    if (!connected) ImGui::EndDisabled();
    if (!connected) ImGui::TextDisabled("(connect to the runtime first)");
    if (app.overlayArmed)
        ImGui::TextDisabled("Ticked cheats in-game are applied here automatically.");

    ImGui::Separator();
    // No-code hook: by default a safe pass-through detour (callback runs, then the
    // original executes), which is valid at ANY instruction. Force-return is opt-in
    // and warned about, because at a mid-function instruction its `ret` corrupts the
    // stack — the exact crash a "return a constant" hook caused on a 3-byte mov.
    {
        static char hkAddr[96] = "";
        static int hkRet = 0;
        static bool hkForce = false;
        ImGui::TextUnformatted("Quick hook:");
        ImGui::SetNextItemWidth(220);
        ImGui::InputTextWithHint("##hka", "address: 7FF6.. | 0x7FF6.. | mod.exe+1A2B | dll!func",
                                 hkAddr, sizeof(hkAddr));
        ImGui::SameLine();
        ImGui::Checkbox("force return", &hkForce);
        if (hkForce) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(70);
            ImGui::InputInt("##hkret", &hkRet);
        }
        if (!connected) ImGui::BeginDisabled();
        if (ImGui::Button("Install hook") && hkAddr[0]) {
            std::string expr = hx::hook_target_expr(hkAddr);
            if (expr.empty()) {
                app.addlog(std::string("quick hook: '") + hkAddr +
                           "' is not an address, 0x address, module+offset, or dll!func");
            } else {
                char code[640];
                if (hkForce) {
                    // Force-return: warning note; the runtime refuses it at a site
                    // that does not look like a function entry unless allow_any.
                    snprintf(code, sizeof(code),
                             "local _t = %s\n"
                             "if not _t then umf.log('quick hook: target did not resolve')\n"
                             "else umf.hook(_t, function() return %d end, {mode='return', allow_any=true})\n"
                             "  ; umf.log('force-return hook (expert) at ' .. string.format('%%X', _t)) end\n",
                             expr.c_str(), hkRet);
                } else {
                    // Detour: run a no-op callback, then the original. Safe anywhere.
                    snprintf(code, sizeof(code),
                             "local _t = %s\n"
                             "if not _t then umf.log('quick hook: target did not resolve')\n"
                             "else umf.hook(_t, function(rcx,rdx,r8,r9) umf.log(string.format('hit rcx=%%X rdx=%%X', rcx, rdx)) end)\n"
                             "  ; umf.log('detour hook at ' .. string.format('%%X', _t)) end\n",
                             expr.c_str());
                }
                lua_submit(app, code, false);
                app.toast(hkForce ? "installing force-return hook..." : "installing detour hook...");
            }
        }
        if (!connected) ImGui::EndDisabled();
        if (hkForce)
            ImGui::TextColored(ImVec4(1, 0.55f, 0.3f, 1),
                               "Force-return skips the original and returns a constant. It is only safe at a "
                               "true function entry; at a mid-function instruction it can crash the target.");
        ImGui::TextDisabled("Detour (default) calls your callback then the original - safe at any instruction. "
                            "See 'Hooks' above to list; results in Hook inspector.");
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
          "-- Get a REAL pattern first: Find Writes -> fire in the target -> 'Make AOB'\n"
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
          "-- instruction - the target will crash. (The Auto Asm tab does this for you.)\n"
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
        { "Ammo floor freeze (scoped scan + per-frame)",
          "-- Scan only writable memory (heap/data): far faster than whole-process.\n"
          "-- Type 2 = I32. Use \"re3.exe\" instead to scan just the module image.\n"
          "-- Run Lua runs in the background, so the window stays responsive.\n"
          "h = umf.scan(2, 30, \"writable\")\n"
          "umf.log(\"candidates: \" .. umf.scan_count(h))\n"
          "for i = 0, math.min(umf.scan_count(h), 8) - 1 do\n"
          "  umf.log(string.format(\"  [%d] 0x%X = %d\", i,\n"
          "           umf.scan_addr(h, i), umf.scan_value(h, i)))\n"
          "end\n"
          "-- Fire one shot, then narrow (3 = DECREASED vs the value you pass):\n"
          "--    umf.scan_next(h, 3, 30)\n"
          "--    umf.scan_next(h, 0, 29)\n"
          "-- Freeze at 30 by re-writing it every frame (no code detour):\n"
          "--    ammo = umf.scan_addr(h, 0)\n"
          "--    umf.on_frame(function()\n"
          "--      if umf.read_i32(ammo) < 30 then umf.write_i32(ammo, 30) end\n"
          "--    end)\n"
          "-- NOTE: use globals (no `local`) so values survive between REPL lines.\n"
          "umf.scan_free(h)\n" },
        { "Freeze through a pointer chain",
          "-- Resolve base -> [base+off1] -> [ptr+off2] and freeze the value there.\n"
          "-- ASLR-proof: base is the module handle, offsets are RVAs you found once.\n"
          "local base = umf.module_base(\"re3.exe\")\n"
          "local addr = base and umf.read_ptr_chain(base, 0x10, 0x20)\n"
          "if not addr then umf.log(\"chain is null\") return end\n"
          "umf.log(string.format(\"value @ 0x%X\", addr))\n"
          "umf.on_frame(function()\n"
          "  if umf.read_i32(addr) < 30 then umf.write_i32(addr, 30) end\n"
          "end)\n" },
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

    // Highlighted preview: a colourised read-only view of the same text, so a
    // plain text box still gives readable Lua. Lines are tokenised individually
    // and concatenated with zero spacing, so spaces inside a line are preserved.
    if (ImGui::CollapsingHeader("Highlighted preview")) {
        auto colorFor = [](hx::LuaToken k) -> ImVec4 {
            switch (k) {
                case hx::LuaToken::Keyword: return ImVec4(0.55f, 0.72f, 1.0f, 1);
                case hx::LuaToken::String: return ImVec4(0.85f, 0.68f, 0.45f, 1);
                case hx::LuaToken::Comment: return ImVec4(0.48f, 0.62f, 0.48f, 1);
                case hx::LuaToken::Number: return ImVec4(0.75f, 0.55f, 0.95f, 1);
                case hx::LuaToken::Identifier: return ImVec4(0.90f, 0.90f, 0.90f, 1);
                default: return ImVec4(0.72f, 0.72f, 0.72f, 1);
            }
        };
        ImGui::BeginChild("luahighlight", ImVec2(0, 140), true);
        const std::string_view src(app.luaCode);
        int line = 1;
        size_t start = 0;
        while (start <= src.size()) {
            size_t end = src.find('\n', start);
            const size_t stop = end == std::string_view::npos ? src.size() : end;
            const std::string_view text = src.substr(start, stop - start);
            const bool isErr = (line == app.luaErrorLine);
            ImGui::PushStyleColor(ImGuiCol_Text, isErr ? ImVec4(1, 0.45f, 0.45f, 1) : ImVec4(0.45f, 0.45f, 0.45f, 1));
            ImGui::Text("%3d", line);
            ImGui::PopStyleColor();
            if (!text.empty()) {
                for (const auto& span : hx::tokenize_lua(text)) {
                    ImGui::SameLine(0, 0);
                    ImGui::PushStyleColor(ImGuiCol_Text, colorFor(span.kind));
                    ImGui::TextUnformatted(std::string(text.substr(span.begin, span.length)).c_str());
                    ImGui::PopStyleColor();
                }
            }
            if (end == std::string_view::npos) break;
            start = end + 1;
            ++line;
        }
        ImGui::EndChild();
        if (app.luaErrorLine > 0)
            ImGui::TextColored(ImVec4(1, 0.5f, 0.5f, 1), "last error was on line %d", app.luaErrorLine);
    }

    if (!connected) ImGui::BeginDisabled();
    const bool luaBusy = app.luaPending != 0;
    if (luaBusy) ImGui::BeginDisabled();
    if (ImGui::Button("Run Lua") && !luaBusy) lua_submit(app, app.luaCode, false);
    if (luaBusy) ImGui::EndDisabled();
    if (luaBusy) {
        ImGui::SameLine();
        const double secs = (GetTickCount64() - app.luaPendingStart) / 1000.0;
        ImGui::TextDisabled("running for %.1fs (UI stays responsive; a whole-process scan can take a while)", secs);
    }
    if (!connected) ImGui::EndDisabled();

    // ── Auto-run a saved script on connect ───────────────────────────────────
    ImGui::Separator();
    ImGui::TextUnformatted("Run a saved script when the runtime connects:");
    ImGui::SetNextItemWidth(-150);
    ImGui::InputTextWithHint("##luascript", "path to a .lua file", app.luaScriptPath, sizeof(app.luaScriptPath));
    ImGui::SameLine();
    if (ImGui::Button("Browse##luaauto")) {
        std::string p = pick_file(false, L"Lua scripts (*.lua)\0*.lua\0All files\0*.*\0", L"lua");
        if (!p.empty()) { snprintf(app.luaScriptPath, sizeof(app.luaScriptPath), "%s", p.c_str()); save_settings(app); }
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("Run on connect", &app.luaRunOnConnect)) save_settings(app);
    ImGui::SameLine();
    if (!connected || luaBusy) ImGui::BeginDisabled();
    if (ImGui::Button("Run file now") && app.luaScriptPath[0]) {
        std::string code = read_whole_file(widen(std::string(app.luaScriptPath)));
        if (code.empty()) app.addlog("auto-run: cannot read or the file is empty: " + std::string(app.luaScriptPath));
        else lua_submit(app, code, false);
    }
    if (!connected || luaBusy) ImGui::EndDisabled();
    ImGui::TextDisabled("Saved in hexforge.ini. The file runs once per connection through the async eval path.");
    // One line at a time, with Up/Down history, evaluated through the same
    // evalLua path as Run Lua. The transcript keeps prompt + response together.
    ImGui::Separator();
    ImGui::TextUnformatted("REPL:");
    ImGui::BeginChild("luatranscript", ImVec2(0, 120), true);
    ImGui::TextUnformatted(app.luaTranscript.empty() ? "(type Lua below and press Enter)"
                                                      : app.luaTranscript.c_str());
    ImGui::EndChild();
    ImGui::SetNextItemWidth(-1);
    if (!connected || luaBusy) ImGui::BeginDisabled();
    auto historyCallback = [](ImGuiInputTextCallbackData* data) -> int {
        App* self = static_cast<App*>(data->UserData);
        if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory && self) {
            const int prev = self->luaHistoryIndex;
            if (data->EventKey == ImGuiKey_UpArrow && !self->luaHistory.empty()) {
                if (self->luaHistoryIndex < 0) self->luaHistoryIndex = (int)self->luaHistory.size() - 1;
                else if (self->luaHistoryIndex > 0) --self->luaHistoryIndex;
            } else if (data->EventKey == ImGuiKey_DownArrow && !self->luaHistory.empty()) {
                if (self->luaHistoryIndex >= 0) {
                    ++self->luaHistoryIndex;
                    if (self->luaHistoryIndex >= (int)self->luaHistory.size()) self->luaHistoryIndex = -1;
                }
            }
            if (prev != self->luaHistoryIndex) {
                const char* text = self->luaHistoryIndex >= 0
                                       ? self->luaHistory[self->luaHistoryIndex].c_str() : "";
                data->DeleteChars(0, data->BufTextLen);
                data->InsertChars(0, text);
            }
        }
        return 0;
    };
    const bool submit = ImGui::InputText("##luaprompt", app.luaPrompt, sizeof(app.luaPrompt),
                                         ImGuiInputTextFlags_EnterReturnsTrue |
                                             ImGuiInputTextFlags_CallbackHistory,
                                         historyCallback, &app);
    if (!connected || luaBusy) ImGui::EndDisabled();
    if (submit && !luaBusy && app.luaPrompt[0]) {
        const std::string code = app.luaPrompt;
        app.luaHistory.push_back(code);
        app.luaHistoryIndex = -1;
        lua_submit(app, code, true);
        app.luaPrompt[0] = '\0';
        ImGui::SetKeyboardFocusHere(-1);
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear REPL")) app.luaTranscript.clear();
    ImGui::SameLine();
    if (ImGui::Button("Clear output")) app.rtOutput.clear();
    ImGui::SameLine();
    ImGui::TextDisabled("API: read/write_*, read_ptr/write_ptr/read_ptr_chain, aob, nop/restore, module_base,\n"
                        "resolve, hook, log, alloc/free/assemble/detour/protect, scan(type, value [, \"writable\"|module]),\n"
                        "scan_next/scan_addr/scan_value, on_frame/off_frame. umf.nop returns the original bytes.");

    ImGui::TextUnformatted("Response:");
    ImGui::BeginChild("rtresp", ImVec2(0, 160), true);
    ImGui::TextWrapped("%s", app.rtOutput.empty() ? "(no response yet)" : app.rtOutput.c_str());
    ImGui::EndChild();

    ImGui::TextUnformatted("Hook inspector:");
    if (ImGui::Button("Refresh hooks")) app.hookInspectAt = 0.0;   // force a poll now
    ImGui::SameLine();
    ImGui::TextDisabled("each umf.hook slot's last four register arguments and result");
    if (app.rt.connected() && (GetTickCount64() / 1000.0) >= app.hookInspectAt) {
        std::string herr;
        std::string hres = app.rt.call("hookInspect", "null", herr);
        app.hookInspectJson = hres.empty() ? ("error: " + herr) : hres;
        app.hookInspectAt = (GetTickCount64() / 1000.0) + 0.25;
    }
    ImGui::BeginChild("hookinsp", ImVec2(0, 150), true);
    {
        const std::string& j = app.hookInspectJson;
        if (j.empty()) ImGui::TextDisabled("(connect to a runtime and install a umf.hook to see hits)");
        else if (j.rfind("error:", 0) == 0) ImGui::TextColored(ImVec4(1, 0.55f, 0.3f, 1), "%s", j.c_str());
        else if (j == "[]") ImGui::TextDisabled("(no active Lua hooks)");
        else {
            /* Parse the small array the runtime returns. Each element:
             * {"id":N,"target":"HEX","hits":N,"tick":MS,"args":["a","b","c","d"],"result":"HEX"} */
            if (ImGui::BeginTable("hi", 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                              ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollX)) {
                ImGui::TableSetupColumn("id"); ImGui::TableSetupColumn("target");
                ImGui::TableSetupColumn("hits"); ImGui::TableSetupColumn("rcx");
                ImGui::TableSetupColumn("rdx"); ImGui::TableSetupColumn("r8");
                ImGui::TableSetupColumn("r9 / ret"); ImGui::TableSetupColumn("xmm0-3 (low64)");
                ImGui::TableHeadersRow();
                size_t p = 0;
                while ((p = j.find("\"id\":", p)) != std::string::npos) {
                    auto num = [&](const char* key, long long fallback) -> long long {
                        size_t k = j.find(key, p);
                        if (k == std::string::npos) return fallback;
                        k += strlen(key);
                        return strtoll(j.c_str() + k, nullptr, 10);
                    };
                    auto hexfield = [&](const char* key) -> std::string {
                        std::string pat = std::string("\"") + key + "\":\"";
                        size_t k = j.find(pat, p);
                        if (k == std::string::npos) return "?";
                        k += pat.size();
                        size_t end = j.find('"', k);
                        return j.substr(k, end == std::string::npos ? 0 : end - k);
                    };
                    auto arrayelem = [&](const char* arr, int i) -> std::string {
                        std::string key = std::string("\"") + arr + "\":[";
                        size_t k = j.find(key, p);
                        if (k == std::string::npos) return "?";
                        k += key.size();
                        for (int n = 0; n < i; ++n) { k = j.find(',', k); if (k == std::string::npos) return "?"; ++k; }
                        const size_t q1 = j.find('"', k);
                        const size_t q2 = q1 == std::string::npos ? std::string::npos : j.find('"', q1 + 1);
                        return q1 == std::string::npos || q2 == std::string::npos ? "?" : j.substr(q1 + 1, q2 - q1 - 1);
                    };
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::Text("%lld", num("\"id\":", -1));
                    ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(hexfield("target").c_str());
                    ImGui::TableSetColumnIndex(2); ImGui::Text("%lld", num("\"hits\":", 0));
                    ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(arrayelem("args", 0).c_str());
                    ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(arrayelem("args", 1).c_str());
                    ImGui::TableSetColumnIndex(5); ImGui::TextUnformatted(arrayelem("args", 2).c_str());
                    ImGui::TableSetColumnIndex(6);
                    ImGui::Text("%s / %s", arrayelem("args", 3).c_str(), hexfield("result").c_str());
                    ImGui::TableSetColumnIndex(7);
                    ImGui::Text("%s %s %s %s", arrayelem("xmm", 0).c_str(), arrayelem("xmm", 1).c_str(),
                                arrayelem("xmm", 2).c_str(), arrayelem("xmm", 3).c_str());
                    size_t close = j.find('}', p);
                    p = close == std::string::npos ? j.size() : close + 1;
                }
                ImGui::EndTable();
            }
        }
    }
    ImGui::EndChild();

    ImGui::TextUnformatted("Runtime log stream:");
    if (ImGui::Button("Copy Log")) {
        std::string all;
        for (const auto& s : app.rt.logs()) { all += s; all += '\n'; }
        ImGui::SetClipboardText(all.c_str());
        app.toast("runtime log copied");
    }
    ImGui::SameLine();
    if (ImGui::Button("Open in Notepad")) {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        std::wstring path = std::wstring(tmp) + L"hexforge-runtime-log.txt";
        std::string all;
        for (const auto& s : app.rt.logs()) { all += s; all += '\n'; }
        std::string error;
        if (hx::save_file(path, all, &error)) {
            ShellExecuteW(nullptr, L"open", L"notepad.exe", path.c_str(), nullptr, SW_SHOWNORMAL);
        } else {
            app.addlog("could not write the runtime log: " + error);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear stream")) app.rt.clear_logs();
    ImGui::SameLine();
    ImGui::TextDisabled("drag the splitter below the box to resize");

    ImGui::BeginChild("rtlog", ImVec2(0, app.rtLogHeight), true);
    const auto& lg = app.rt.logs();
    size_t shown = std::min<size_t>(lg.size(), 400);
    for (size_t i = lg.size() - shown; i < lg.size(); ++i) ImGui::TextUnformatted(lg[i].c_str());
    if (lg.empty()) ImGui::TextDisabled("(no log notifications)");
    ImGui::EndChild();

    /* Horizontal splitter: a full-width invisible button whose drag changes the
     * box height. Without it the box used the leftover content height, which
     * collapsed to a few pixels inside a scrolling tab. */
    ImGui::InvisibleButton("##rtlogsplit", ImVec2(-1, 6));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    if (ImGui::IsItemActive()) {
        app.rtLogHeight += ImGui::GetIO().MouseDelta.y;
        app.rtLogHeight = std::clamp(app.rtLogHeight, 80.0f, 900.0f);
    }
    ImGui::Separator();

    // ── Package a mod (.umf) ────────────────────────────────────────────────
    if (ImGui::CollapsingHeader("Package a mod (.umf)")) {
        ImGui::TextDisabled("Bundle a validated mod.json manifest and its entry file into one .umf.");
        ImGui::SetNextItemWidth(-120);
        ImGui::InputTextWithHint("##modman", "mod.json path", app.modManifestPath, sizeof(app.modManifestPath));
        ImGui::SameLine();
        if (ImGui::Button("Browse##modman")) {
            std::string p = pick_file(false, L"Manifest (*.json)\0*.json\0All files\0*.*\0", L"json");
            if (!p.empty()) snprintf(app.modManifestPath, sizeof(app.modManifestPath), "%s", p.c_str());
        }
        ImGui::SetNextItemWidth(-120);
        ImGui::InputTextWithHint("##modentry", "entry path (.lua or .dll)", app.modEntryPath, sizeof(app.modEntryPath));
        ImGui::SameLine();
        if (ImGui::Button("Browse##modentry")) {
            std::string p = pick_file(false, L"Entry (*.lua;*.dll)\0*.lua;*.dll\0All files\0*.*\0", L"lua");
            if (!p.empty()) snprintf(app.modEntryPath, sizeof(app.modEntryPath), "%s", p.c_str());
        }
        ImGui::SetNextItemWidth(-120);
        ImGui::InputTextWithHint("##modout", "output .umf path", app.modOutPath, sizeof(app.modOutPath));
        ImGui::SameLine();
        if (ImGui::Button("Browse##modout")) {
            std::string p = pick_file(true, L"Mod package (*.umf)\0*.umf\0", L"umf");
            if (!p.empty()) snprintf(app.modOutPath, sizeof(app.modOutPath), "%s", p.c_str());
        }
        if (ImGui::Button("Validate") && app.modManifestPath[0]) {
            std::string manifest, err;
            if (!hx::read_file(widen(std::string(app.modManifestPath)), hx::kMaxModManifest, manifest, &err))
                app.modPackageStatus = "cannot read manifest: " + err;
            else {
                std::string entry;
                app.modPackageStatus = hx::validate_mod_manifest(manifest, entry, &err)
                    ? ("valid manifest; entry = " + entry) : ("invalid manifest: " + err);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Package .umf") && app.modManifestPath[0] && app.modEntryPath[0] && app.modOutPath[0]) {
            std::string manifest, entryBytes, err;
            if (!hx::read_file(widen(std::string(app.modManifestPath)), hx::kMaxModManifest, manifest, &err))
                app.modPackageStatus = "cannot read manifest: " + err;
            else if (!hx::read_file(widen(std::string(app.modEntryPath)), hx::kMaxModEntry, entryBytes, &err))
                app.modPackageStatus = "cannot read entry: " + err;
            else {
                std::string entryName = std::string(app.modEntryPath);
                size_t slash = entryName.find_last_of("\\/");
                if (slash != std::string::npos) entryName.erase(0, slash + 1);
                auto pkg = hx::build_mod_package({manifest, entryName, entryBytes});
                if (!pkg.ok) app.modPackageStatus = "refused: " + pkg.error;
                else if (!hx::save_file(widen(std::string(app.modOutPath)), pkg.bytes, &err))
                    app.modPackageStatus = "cannot write package: " + err;
                else app.modPackageStatus = "wrote " + std::to_string(pkg.bytes.size()) + " bytes to " + app.modOutPath;
            }
            app.addlog("mod package: " + app.modPackageStatus);
        }
        if (!app.modPackageStatus.empty()) ImGui::TextWrapped("%s", app.modPackageStatus.c_str());
    }
}

static int hk_index(int vk) { return hx::hk_key_index(hx::hk_vk_of(vk)); }
static int hk_vk(int index) { return hx::hk_key_vk(index); }

static std::wstring widen(const std::string& s) {
    return u2w(s);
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
    return w2u(buf);
}

// Build a shareable trainer document from the current table.
static bool trainer_doc(const App& app, hx::TrainerDoc& out, std::string* error = nullptr) {
    std::string_view title, github, discord, author, version;
    if (!ui_buffer_text(app.trainerTitle, sizeof(app.trainerTitle), title) ||
        !ui_buffer_text(app.trainerGithub, sizeof(app.trainerGithub), github) ||
        !ui_buffer_text(app.trainerDiscord, sizeof(app.trainerDiscord), discord) ||
        !ui_buffer_text(app.trainerAuthor, sizeof(app.trainerAuthor), author) ||
        !ui_buffer_text(app.trainerVersion, sizeof(app.trainerVersion), version))
        return input_error(error, "unterminated trainer UI metadata");
    if (app.cheats.size() > hx::kMaxTrainerEntries) return input_error(error, "too many trainer entries");
    try {
        hx::TrainerDoc staged;
        staged.title = title.empty() ? "Hexforge Trainer" : std::string(title);
        staged.target = !app.trainerTarget.empty() ? app.trainerTarget :
                        !app.attachedName.empty() ? app.attachedName : app.selectedName;
        std::string gh(github), au(author), av(version);
        // Never ship an exported trainer without credit/community links: fall back
        // to the project identity when the author left branding empty.
        staged.github = gh.empty() ? std::string(hx::kRepoUrl) : gh;
        staged.discord.assign(discord);
        staged.author = au.empty() ? std::string(hx::kAuthor) : au;
        staged.version = av.empty() ? std::string(hx::kVersion) : av;
        staged.cheats = app.cheats;
        // Attach the window layout only if it is valid for this cheat list; an
        // invalid layout is saved as default rather than baked broken into an .exe.
        if (hx::validate_layout(app.layout, app.cheats.size()).ok) staged.layout = app.layout;
        else staged.layout = hx::default_layout(app.cheats.size());
        out = std::move(staged);
        return true;
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to prepare the trainer document"); }
}

static std::string read_whole_file(const std::wstring& path) {
    std::string text;
    if (!hx::read_file(path, 1u << 20, text)) return {};
    return text;
}

// Run the saved script once, on the transition to a connected runtime. The chunk
// goes through the same async evalLua path as Run Lua, so it can never block the
// UI; a script that installs on_frame callbacks stays live for the session.
static void maybe_autorun_lua(App& app) {
    if (!app.rt.connected()) { app.luaAutoRan = false; return; }
    if (app.luaAutoRan || !app.luaRunOnConnect || !app.luaScriptPath[0]) return;
    app.luaAutoRan = true;                     // one attempt per connection
    std::string code = read_whole_file(widen(std::string(app.luaScriptPath)));
    if (code.empty()) {
        app.addlog("auto-run: cannot read or the file is empty: " + std::string(app.luaScriptPath));
        return;
    }
    app.addlog("auto-run: executing " + std::string(app.luaScriptPath));
    lua_submit(app, code, false);
}

static void save_trainer(App& app) {
    std::string_view file;
    hx::TrainerDoc doc;
    std::string error;
    if (!ui_buffer_text(app.trainerFile, sizeof(app.trainerFile), file) || file.empty()) {
        app.addlog("trainer save failed: missing or unterminated filename");
        return;
    }
    if (!trainer_doc(app, doc, &error)) { app.addlog("trainer save failed: " + error); return; }
    std::string text = hx::serialize_trainer(doc);
    if (text.empty()) { app.addlog("trainer save failed: invalid document or exceeded trainer budgets"); return; }
    if (!hx::save_file(exe_dir() + widen(std::string(file)), text, &error)) {
        app.addlog("trainer save failed: " + error);
        return;
    }
    app.addlog("saved " + std::string(file) + " (" + std::to_string(app.cheats.size()) + " cheats)");
}

static bool publish_trainer_doc(App& app, hx::TrainerDoc&& doc, std::string* error = nullptr) {
    // Check every fixed UI destination before moving the table or copying metadata.
    if (!fits_ui_text(doc.title, sizeof(app.trainerTitle)) ||
        !fits_ui_text(doc.github, sizeof(app.trainerGithub)) ||
        !fits_ui_text(doc.discord, sizeof(app.trainerDiscord)) ||
        !fits_ui_text(doc.author, sizeof(app.trainerAuthor)) ||
        !fits_ui_text(doc.version, sizeof(app.trainerVersion)))
        return input_error(error, "trainer metadata does not fit the UI (title/author 63, links 159, version 23 bytes)");
    for (const auto& c : app.cheats) if (hx::code_cheat_owns_memory(c)) {
        return input_error(error, "disable active code cheats before replacing the table");
    }
    try {
        if (app.target.attached() && app.attachedName.empty() && !doc.target.empty())
            return input_error(error, "attached target identity is unknown");
        if (app.target.attached() && !app.attachedName.empty() && !doc.target.empty() && !process_name_equal(doc.target, app.attachedName))
            return input_error(error, "trainer target " + doc.target + " does not match the attached process " + app.attachedName);
        std::string target = doc.target;
        app.cheats.swap(doc.cheats);
        app.trainerTarget.swap(target);
        if (!app.target.attached()) app.attachedName.clear();
        copy_ui_text(app.trainerTitle, doc.title);
        copy_ui_text(app.trainerGithub, doc.github);
        copy_ui_text(app.trainerDiscord, doc.discord);
        copy_ui_text(app.trainerAuthor, doc.author);
        copy_ui_text(app.trainerVersion, doc.version);
    } catch (const std::bad_alloc&) { return input_error(error, "not enough memory to prepare trainer UI metadata"); }
    app.hotkeysDirty = true;
    return true;
}

static bool load_trainer_text(App& app, const std::string& text, std::string* error = nullptr) {
    hx::TrainerDoc doc;
    std::string why;
    if (!hx::parse_trainer(text, doc, &why) || !publish_trainer_doc(app, std::move(doc), &why)) {
        app.addlog("trainer load failed: " + why);
        return input_error(error, why);
    }
    return true;
}

static void load_trainer(App& app) {
    std::string_view file;
    if (!ui_buffer_text(app.trainerFile, sizeof(app.trainerFile), file) || file.empty()) {
        app.addlog("trainer load failed: missing or unterminated filename");
        return;
    }
    std::string text, error;
    if (!hx::read_file(exe_dir() + widen(std::string(file)), hx::kMaxTrainerText, text, &error)) {
        app.addlog("trainer load failed: " + error);
        return;
    }
    if (load_trainer_text(app, text))
        app.addlog("loaded " + std::string(file) + " (" + std::to_string(app.cheats.size()) + " cheats)");
}

// The shared exporter prepares runner + overlay and publishes one atomic file.
static void export_trainer(App& app) {
    if (app.cheats.empty()) { app.exportStatus = "add at least one cheat first"; return; }
    hx::TrainerDoc d;
    std::string error;
    if (!trainer_doc(app, d, &error)) {
        app.exportStatus = "trainer export failed: " + error;
        app.addlog(app.exportStatus);
        return;
    }
    if (d.target.empty()) {
        app.exportStatus = "attach to the target first so the trainer knows which process to find";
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
    std::string_view imagePath;
    if (!ui_buffer_text(app.trainerImage, sizeof(app.trainerImage), imagePath)) {
        app.exportStatus = "trainer export failed: unterminated cover image path";
        app.addlog(app.exportStatus);
        return;
    }
    if (!imagePath.empty()) {
        std::string bytes;
        if (!hx::read_file(widen(std::string(imagePath)), hx::kMaxTrainerImage, bytes, &error) || bytes.empty()) {
            app.exportStatus = "image read failed: " + (error.empty() ? "empty image file" : error);
            app.addlog(app.exportStatus);
            return;
        }
        try {
            d.image.assign(bytes.begin(), bytes.end()); // Binary image data may contain NUL.
            size_t slash = imagePath.find_last_of("\\/");
            d.imageName.assign(slash == std::string_view::npos ? imagePath : imagePath.substr(slash + 1));
        } catch (const std::bad_alloc&) {
            app.exportStatus = "trainer export failed: not enough memory to prepare the cover image";
            app.addlog(app.exportStatus);
            return;
        }
    }

    if (!hx::export_trainer(outPath, base, d, &error)) {
        app.exportStatus = "trainer export failed: " + error;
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
        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1), "Attach to a target first using the left panel (pick it, click Attach).");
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
        ImGui::TextWrapped("Look at your %s in the target. Type that number below and click 'Find it'. "
                           "If it has no visible number, click \"I don't know\".", app.wizName);
        ImGui::SetNextItemWidth(160);
        ImGui::InputText("current value", app.wizValue, sizeof(app.wizValue));
        if (scanning) ImGui::BeginDisabled();
        if (ImGui::Button("Find it", ImVec2(110, 0))) {
            if (start_first_scan(app, false, app.wizType, app.wizValue)) {
                app.wizStep = 2;
                app.addlog(std::string("wizard: find ") + app.wizName + " = " + app.wizValue);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("I don't know", ImVec2(120, 0))) {
            if (start_first_scan(app, true, app.wizType)) {
                app.wizStep = 2;
                app.addlog(std::string("wizard: find ") + app.wizName + " (unknown start)");
            }
        }
        if (scanning) ImGui::EndDisabled();
    }

    // Step 3 — narrow down.
    if (app.wizStep >= 2) {
        ImGui::Separator();
        ImGui::Text("Step 3  -  Narrow it down");
        ImGui::TextWrapped("Change your %s in the target (take damage, spend money, fire a shot), then tell me what happened. "
                           "Repeat until only a few addresses remain.", app.wizName);
        if (scanning) ImGui::BeginDisabled();
        if (ImGui::Button("It went DOWN")) start_next_scan(app, 4);
        ImGui::SameLine();
        if (ImGui::Button("It went UP")) start_next_scan(app, 3);
        ImGui::SameLine();
        if (ImGui::Button("It CHANGED")) start_next_scan(app, 1);
        ImGui::SameLine();
        if (ImGui::Button("Still the SAME")) start_next_scan(app, 2);
        ImGui::SetNextItemWidth(140);
        ImGui::InputText("exact now", app.wizValue, sizeof(app.wizValue));
        ImGui::SameLine();
        if (ImGui::Button("It's this now")) {
            start_next_scan(app, 0, app.wizValue);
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
            ImGui::TextDisabled("%zu matches - change the value in the target again and press a button above to narrow.", count);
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

// Import value cheats from a Cheat Engine .CT table. Fixed-address entries become
// absolute value cheats; module-relative entries are resolved against the attached
// modules' current base when possible. Pointer chains and scripts are reported,
// never silently converted, because they need the user's own verification.
static void import_ct_table(App& app) {
    const std::string path = pick_file(false, L"Cheat Engine table (*.CT)\0*.CT\0All files\0*.*\0", L"CT");
    if (path.empty()) return;
    std::string bytes;
    std::string error;
    if (!hx::read_file(widen(path), 4u << 20, bytes, &error)) {
        app.addlog("CT import failed: " + error);
        return;
    }
    auto result = hx::parse_ct(bytes);
    if (!result.ok()) {
        app.addlog("CT import failed: " + result.error);
        app.toast("CT import failed - see Log");
        return;
    }

    size_t added = 0, unresolved = 0;
    for (const auto& ct : result.cheats) {
        uintptr_t address = ct.value;
        if (ct.moduleRelative) {
            address = 0;
            for (const auto& m : app.modules) {
                std::wstring name = m.name;
                for (wchar_t& c : name) c = (wchar_t)towlower(c);
                std::wstring want = ct.module;
                for (wchar_t& c : want) c = (wchar_t)towlower(c);
                if (name == want) { address = m.base + ct.value; break; }
            }
            if (!address) { ++unresolved; continue; }   // module not loaded yet
        }
        Cheat c;
        c.kind = 0;
        c.type = ct.type;
        c.addr = address;
        snprintf(c.label, sizeof(c.label), "%s", ct.description.substr(0, 63).c_str());
        app.cheats.push_back(std::move(c));
        ++added;
    }
    for (const auto& note : result.notes) app.addlog("CT: " + note);
    app.ctLastImport = result;
    app.hotkeysDirty = true;
    std::string summary = "CT import: " + std::to_string(added) + " added";
    if (unresolved) summary += ", " + std::to_string(unresolved) + " awaiting their module";
    if (result.skippedPointer || result.skippedScript || result.skippedOther)
        summary += ", " + std::to_string(result.skippedPointer + result.skippedScript + result.skippedOther) +
                   " skipped (see Log)";
    app.addlog(summary);
    app.toast(summary);
}

// True when a raw-detour script declares a dynamic variable with alloc(NAME,SIZE),
// i.e. a Value/Apply should be shown for it. Pure parse; no target needed, so the
// row can render the editable box before the detour is applied.
static bool cheat_declares_dynamic_var(const Cheat& c) {
    if (c.kind != 4 || c.script.empty()) return false;
    std::vector<hx::DynamicVarSpec> vars;
    std::string code, error;
    return hx::parse_dynamic_allocs(c.script, vars, code, error) && !vars.empty();
}

// Add one imported CT entry to the live Trainer, resolving a module-relative
// address against the modules currently attached. Returns false (and logs) when
// the module is not loaded yet. Tree editing itself never touches the Trainer;
// this is the explicit promote step.
static bool promote_ct_cheat(App& app, const hx::CtCheat& ct) {
    uintptr_t address = ct.value;
    if (ct.moduleRelative) {
        address = 0;
        std::wstring want = ct.module;
        for (wchar_t& c : want) c = (wchar_t)towlower(c);
        for (const auto& m : app.modules) {
            std::wstring name = m.name;
            for (wchar_t& c : name) c = (wchar_t)towlower(c);
            if (name == want) { address = m.base + ct.value; break; }
        }
        if (!address) {
            app.addlog("CT tree: '" + ct.description + "' waits for its module to load");
            return false;
        }
    }
    Cheat c;
    c.kind = 0;
    c.type = ct.type;
    c.addr = address;
    snprintf(c.label, sizeof(c.label), "%s", ct.description.substr(0, 63).c_str());
    app.cheats.push_back(std::move(c));
    app.hotkeysDirty = true;
    return true;
}

// Draw one node and its subtree. Buttons live in a context menu so the tree stays
// readable even with many entries.
static void draw_ct_node(App& app, int id, bool* removedSelf) {
    const hx::CtTreeNode* n = app.ctTree.find(id);
    if (!n || n->removed) return;
    ImGui::PushID(id);
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth |
                               ImGuiTreeNodeFlags_DefaultOpen;
    if (!n->folder) flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    const char* icon = n->folder ? "[D] " : "";
    const bool open = ImGui::TreeNodeEx("##node", flags, "%s%s", icon, n->name.c_str());

    // Drag a node: folders and items can both be dragged.
    if (ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoDisableHover)) {
        ImGui::SetDragDropPayload("CT_NODE", &id, sizeof(int));
        ImGui::Text("Move: %s", n->name.c_str());
        ImGui::EndDragDropSource();
    }
    // Drop onto a node: a folder receives children; an item means "same folder as
    // this item", which is how you reorder or move next to a sibling.
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("CT_NODE")) {
            const int src = *(const int*)p->Data;
            if (src != id) {
                if (n->folder) app.ctTree.move(src, id, 0);
                else {
                    const hx::CtTreeNode* srcNode = app.ctTree.find(src);
                    const hx::CtTreeNode* dstNode = app.ctTree.find(id);
                    if (srcNode && dstNode) {
                        // Insert just before the target within its parent.
                        auto sibs = app.ctTree.children_of(dstNode->parent);
                        int at = 0;
                        for (size_t k = 0; k < sibs.size(); ++k) if (sibs[k] == id) { at = (int)k; break; }
                        app.ctTree.move(src, dstNode->parent, at);
                    }
                }
            }
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopupContextItem("##ctx")) {
        if (ImGui::MenuItem("Rename")) {
            app.ctTreeRenaming = id;
            snprintf(app.ctTreeRename, sizeof(app.ctTreeRename), "%s", n->name.c_str());
        }
        if (ImGui::MenuItem("Move up")) app.ctTree.move_up(id);
        if (ImGui::MenuItem("Move down")) app.ctTree.move_down(id);
        if (n->folder && ImGui::BeginMenu("Move into")) {
            for (int fid : app.ctTree.folders()) {
                if (fid == id) continue;
                const hx::CtTreeNode* f = app.ctTree.find(fid);
                if (!f || f->removed) continue;
                if (ImGui::MenuItem(f->name.c_str())) app.ctTree.move(id, fid, 0);
            }
            ImGui::EndMenu();
        }
        if (n->folder && ImGui::MenuItem("New subfolder"))
            app.ctTree.add_folder(id, "New folder");
        if (!n->folder && ImGui::MenuItem("Add to Trainer")) promote_ct_cheat(app, n->item);
        if (ImGui::MenuItem("Delete")) {
            app.ctTree.remove(id);
            *removedSelf = true;
        }
        ImGui::EndPopup();
    }

    if (open) {
        if (n->folder) {
            for (int child : app.ctTree.children_of(id)) {
                bool removed = false;
                draw_ct_node(app, child, &removed);
                if (removed) break;   // the child vector is stale after a removal
            }
            ImGui::TreePop();
        }
    }
    ImGui::PopID();
}

static void draw_ct_tree(App& app) {
    if (!ImGui::CollapsingHeader("CT tree editor")) return;
    ImGui::TextDisabled("Group imported .CT entries into folders, then promote them to the Trainer.");
    if (ImGui::Button("Build tree from last .CT import")) {
        if (app.ctLastImport.cheats.empty()) app.addlog("CT tree: import a .CT file first");
        else {
            app.ctTree.build_from_import(app.ctLastImport, "Imported");
            app.ctTreeBuilt = true;
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Add top-level folder")) {
        app.ctTree.add_folder(-1, "New folder");
        app.ctTreeBuilt = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear tree")) { app.ctTree = hx::CtTreeEditor(); app.ctTreeBuilt = false; }
    if (!app.ctTreeBuilt) { ImGui::TextDisabled("(no tree yet)"); return; }

    // Rename editor is a single active field, applied on Enter or Apply.
    if (app.ctTreeRenaming >= 0) {
        ImGui::SetNextItemWidth(240);
        const bool enter = ImGui::InputText("##rename", app.ctTreeRename, sizeof(app.ctTreeRename),
                                            ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SameLine();
        const bool apply = ImGui::Button("Apply");
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) app.ctTreeRenaming = -1;
        else if (enter || apply) {
            if (app.ctTreeRename[0]) app.ctTree.rename(app.ctTreeRenaming, app.ctTreeRename);
            app.ctTreeRenaming = -1;
        }
    }

    ImGui::BeginChild("cttree", ImVec2(0, 260), true);
    for (int root : app.ctTree.children_of(-1)) {
        bool removed = false;
        draw_ct_node(app, root, &removed);
        if (removed) break;
    }
    // Dropping on the empty area below the tree moves the node to the root, so
    // you can promote an entry out of a folder by dragging it to blank space.
    ImGui::Dummy(ImVec2(-1, 24));
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* p = ImGui::AcceptDragDropPayload("CT_NODE")) {
            const int src = *(const int*)p->Data;
            app.ctTree.move(src, -1, 1 << 20);
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::EndChild();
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
    ImGui::SameLine();
    if (ImGui::Button("Import .CT")) import_ct_table(app);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Import value cheats from a Cheat Engine .CT table.\n"
                          "Fixed-address and module-relative entries are added;\n"
                          "pointer chains and scripts are reported, not converted.");
    draw_ct_tree(app);

    if (ImGui::Button("Add blank")) { app.cheats.push_back(Cheat{}); app.hotkeysDirty = true; }
    ImGui::SameLine();
    if (ImGui::Button("Add raw detour")) {
        // Unproven injection: defaults to NOT acknowledged, so Enable refuses until
        // the operator ticks the box in the cheat's editor. In expert mode the
        // one-time acceptance already covers it, so it starts acknowledged.
        Cheat c;
        c.kind = 4;
        c.advanced = app.expertMode;
        strcpy_s(c.label, "raw detour");
        app.cheats.push_back(c);
        app.hotkeysDirty = true;
        app.addlog(app.expertMode
            ? "raw detour added (expert mode: pre-acknowledged)"
            : "raw detour added: fill in location pattern + code, then tick the acknowledgement");
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Inject your own code at a pattern-resolved site. Unproven; requires\n"
                          "an explicit acknowledgement and is labelled as the author's responsibility.");
    ImGui::SameLine();
    if (ImGui::Button("Add Lua cheat")) {
        Cheat c;
        c.kind = 5;
        strcpy_s(c.label, "Lua cheat");
        app.cheats.push_back(c);
        app.hotkeysDirty = true;
        app.addlog("Lua cheat added: open its 'i' popup and paste the enable/disable chunks");
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Toggle a Lua script from the Trainer (and the in-game overlay).\n"
                          "Runs through the injected runtime; requires HexForge Studio.");
    ImGui::SameLine();
    if (!attached) ImGui::BeginDisabled();
    if (ImGui::Button("Diagnose recipe")) {
        // Report which saved anchors no longer resolve, so a patched game shows
        // "this signature broke" instead of a wall of unresolved cheats.
        hx::TrainerDoc doc;
        doc.cheats = app.cheats;
        auto report = hx::diagnose_recipe(app.target, doc, nullptr);
        app.addlog("recipe diagnosis: " + report.summary());
        for (const auto& issue : report.issues)
            app.addlog("  " + issue.label + ": " + hx::recipe_issue_name(issue.kind) +
                       (issue.matchCount ? " (" + std::to_string(issue.matchCount) + " matches)" : "") +
                       (issue.detail.empty() ? "" : " - " + issue.detail));
        if (report.clean()) app.toast("all cheats resolve in this build");
        else app.toast(std::to_string(report.issues.size()) + " cheat(s) need attention - see log");
    }
    if (!attached) ImGui::EndDisabled();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Check every AOB and pointer cheat against the attached target.\n"
                          "Shows which ones broke and why. Script cheats need a live apply to check.");
    ImGui::SameLine(); if (ImGui::Button("All OFF")) { for (auto& c : app.cheats) c.freeze = false; }
    ImGui::SameLine();
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.55f, 0.33f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.27f, 0.70f, 0.42f, 1.0f));
    if (ImGui::Button("Export Trainer (.exe)")) export_trainer(app);
    ImGui::PopStyleColor(2);
    ImGui::SameLine();
    const char* tgt = !app.attachedName.empty() ? app.attachedName.c_str()
                      : (app.selectedName.empty() ? "(attach a target)" : app.selectedName.c_str());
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
        if (!p.empty() && !copy_ui_text(app.trainerImage, p)) app.addlog("image selection failed: path exceeds 299 UTF-8 bytes");
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear img")) app.trainerImage[0] = 0;

    // ── Trainer window layout (Phase F) ─────────────────────────────────────
    if (ImGui::CollapsingHeader("Trainer window layout")) {
        ImGui::SetNextItemWidth(90);
        if (ImGui::SliderInt("columns", &app.layout.columns, 1, 4)) app.layoutDirty = true;
        ImGui::SameLine(); ImGui::SetNextItemWidth(110);
        if (ImGui::SliderInt("button width", &app.layout.buttonWidth, 80, 600)) app.layoutDirty = true;
        ImGui::SameLine(); ImGui::SetNextItemWidth(110);
        if (ImGui::SliderInt("button height", &app.layout.buttonHeight, 20, 120)) app.layoutDirty = true;
        ImGui::SameLine(); ImGui::SetNextItemWidth(80);
        if (ImGui::SliderInt("spacing", &app.layout.spacing, 0, 40)) app.layoutDirty = true;
        float accent[4] = {
            ((app.layout.accent >> 24) & 0xFF) / 255.0f, ((app.layout.accent >> 16) & 0xFF) / 255.0f,
            ((app.layout.accent >> 8) & 0xFF) / 255.0f, (app.layout.accent & 0xFF) / 255.0f };
        if (ImGui::ColorEdit4("accent", accent, ImGuiColorEditFlags_NoInputs)) {
            app.layout.accent = ((uint32_t)(accent[0] * 255) << 24) | ((uint32_t)(accent[1] * 255) << 16) |
                                ((uint32_t)(accent[2] * 255) << 8) | (uint32_t)(accent[3] * 255);
            app.layoutDirty = true;
        }
        ImGui::TextDisabled("Cheat order and visibility:");

        // Keep the layout's item list in sync with the cheat list (append new).
        if (app.layout.items.size() != app.cheats.size()) {
            auto fresh = hx::default_layout(app.cheats.size());
            // Preserve user-set order/hidden for cheats that still exist.
            for (auto& item : fresh.items)
                for (const auto& old : app.layout.items)
                    if (old.cheat == item.cheat) { item.order = old.order; item.hidden = old.hidden; }
            app.layout.items = std::move(fresh.items);
            app.layoutDirty = true;
        }
        for (size_t i = 0; i < app.cheats.size(); ++i) {
            auto& item = app.layout.items[i];
            ImGui::PushID((int)i);
            ImGui::Text("%2zu", i);
            ImGui::SameLine();
            bool hidden = item.hidden;
            if (ImGui::Checkbox("hidden", &hidden)) { item.hidden = hidden; app.layoutDirty = true; }
            ImGui::SameLine();
            if (ImGui::SmallButton("up") && i > 0) {
                std::swap(app.layout.items[i].order, app.layout.items[i - 1].order);
                app.layoutDirty = true;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("down") && i + 1 < app.layout.items.size()) {
                std::swap(app.layout.items[i].order, app.layout.items[i + 1].order);
                app.layoutDirty = true;
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%s", app.cheats[i].label);
            ImGui::PopID();
        }
        auto check = hx::validate_layout(app.layout, app.cheats.size());
        if (!check.ok)
            ImGui::TextColored(ImVec4(1, 0.5f, 0.5f, 1), "layout invalid: %s", check.error.c_str());
        else
            ImGui::TextDisabled("layout valid; the exported trainer uses it");
        ImGui::SameLine();
        if (ImGui::Button("Reset layout")) { app.layout = hx::default_layout(app.cheats.size()); app.layoutDirty = true; }
    }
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
    const char* hks[] = { "none", "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9", "F10", "F11", "F12", "Numpad1", "Numpad2", "Numpad3", "Numpad4", "Numpad5", "Numpad6", "Numpad7", "Numpad8", "Numpad9" };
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
            } else if (c.kind == 5) {
                ImGui::TextColored(ImVec4(0.62f, 0.72f, 1.0f, 1), "Lua script");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Runs a Lua enable chunk when switched on and a disable chunk when\n"
                                      "switched off, through the injected runtime (HexForge Studio).");
            } else if (c.kind == 4) {
                ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.3f, 1),
                                   c.advanced ? "raw detour" : "raw (unacknowledged)");
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Unproven author code injected at an AOB-resolved site.\n"
                                      "Not certified. Enable requires the acknowledgement in the 'i' popup.");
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
            } else if (c.kind == 5) {
                ImGui::TextColored(ImVec4(0.62f, 0.72f, 1.0f, 1), "lua");
            } else if (c.kind == 1) {
                ImGui::TextColored(ImVec4(0.3f, 0.66f, 1.0f, 1), "patch");
            } else {
                ImGui::SetNextItemWidth(-1);
                ImGui::Combo("##t", &c.type, types, 6);
            }
            ImGui::TableSetColumnIndex(3);
            if (hx::is_code_cheat(c))
                ImGui::TextColored(c.rtRecoveryPending ? ImVec4(1, 0.71f, 0.33f, 1) :
                                   c.rtApplied ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(0.6f, 0.6f, 0.65f, 1),
                                   c.rtRecoveryPending ? "undo pending" : c.rtApplied ? "ON" : "off");
            else if (c.kind == 5)
                ImGui::TextColored(c.rtLuaPending ? ImVec4(1, 0.71f, 0.33f, 1) :
                                   c.rtLuaOn ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(0.6f, 0.6f, 0.65f, 1),
                                   c.rtLuaPending ? "running" : c.rtLuaOn ? "ON" : "off");
            else
                ImGui::TextUnformatted(attached && valueAddr ? fmtValueAt(app.target, valueAddr, scanTypeOf(c.type)).c_str() : "??");
            if (!c.rtError.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", c.rtError.c_str());
            ImGui::TableSetColumnIndex(4);
            ImGui::SetNextItemWidth(-1);
            if (c.kind == 2) ImGui::TextDisabled("script");
            else if (c.kind == 5) ImGui::TextDisabled("lua");
            else if (c.kind == 4 && !cheat_declares_dynamic_var(c)) ImGui::TextDisabled("author code");
            else ImGui::InputText(c.kind == 1 ? "##noplen" : "##v", c.value, sizeof(c.value));
            ImGui::TableSetColumnIndex(5);
            if (hx::is_code_cheat(c) || c.kind == 5) {
                ImGui::TextDisabled("toggle");
            } else {
                ImGui::SetNextItemWidth(-1);
                ImGui::Combo("##m", &c.mode, modes, 2);
            }
            ImGui::TableSetColumnIndex(6);
            if (c.mode == 1 && hx::is_value_cheat(c)) ImGui::BeginDisabled();
            // An unacknowledged raw detour cannot be switched on at all: the
            // checkbox is disabled rather than being allowed ON for a frame and
            // then reverted, so the gate cannot be mistaken for success.
            const bool ackRequired = hx::cheat_requires_acknowledgement(c);
            if (ackRequired) ImGui::BeginDisabled();
            const bool luaNeedsRuntime = c.kind == 5 && !app.rt.connected();
            if (luaNeedsRuntime) ImGui::BeginDisabled();
            if (c.rtRecoveryPending && hx::is_code_cheat(c)) {
                if (ImGui::SmallButton("Retry")) hx::apply_patch_cheat(app.target, c, false, &c.rtError);
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("Retry exact byte undo. Published caves remain retained until target exit.");
            } else ImGui::Checkbox("##f", &c.freeze);
            if (ackRequired) {
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Tick the acknowledgement in this row's 'i' popup before enabling a raw detour.");
            }
            if (luaNeedsRuntime) {
                ImGui::EndDisabled();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Connect to the injected runtime first; a Lua cheat runs through it.");
            }
            if (c.mode == 1 && hx::is_value_cheat(c)) ImGui::EndDisabled();
            ImGui::TableSetColumnIndex(7);
            int hi = hk_index(c.hotkey);
            int hmod = hx::hk_mods_index(hx::hk_mods_of(c.hotkey));
            ImGui::SetNextItemWidth(-1);
            if (ImGui::Combo("##h", &hi, hks, 22)) {
                c.hotkey = hx::hk_pack(hx::hk_mods_value(hmod), hk_vk(hi));
                app.hotkeysDirty = true;
            }
            // Modifier for the hotkey (Ctrl/Alt/Shift combinations).
            static const char* modLabels[] = { "no mod", "Ctrl", "Alt", "Shift",
                                               "Ctrl+Alt", "Ctrl+Shift", "Alt+Shift", "Ctrl+Alt+Shift" };
            ImGui::SetNextItemWidth(-1);
            if (ImGui::Combo("##hm", &hmod, modLabels, 8)) {
                c.hotkey = hx::hk_pack(hx::hk_mods_value(hmod), hk_vk(hi));
                app.hotkeysDirty = true;
            }
            if (c.hotkey && ImGui::IsItemHovered())
                ImGui::SetTooltip("Bound as: %s", hx::hk_name(c.hotkey).c_str());
            ImGui::TableSetColumnIndex(8);
            if (hx::is_value_cheat(c)) {
                if (ImGui::SmallButton("Set")) set_cheat_value(app, c);
                ImGui::SameLine();
                if (ImGui::SmallButton("Stick?")) {
                    // Writes the user's own Value once (the same write Set does),
                    // waits, and reads back. If the game replaces it, the value is
                    // restored and the log says to use a code patch instead.
                    auto result = hx::test_value_stick(app.target, c, 80);
                    app.addlog(std::string("stick test for '") + c.label + "': " +
                               hx::stick_verdict_name(result.verdict) +
                               (result.detail.empty() ? "" : " - " + result.detail));
                    if (!result.advice.empty()) app.addlog("  " + result.advice);
                    app.toast(std::string("stick test: ") + hx::stick_verdict_name(result.verdict));
                }
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Writes your Value once and reads it back after a moment.\n"
                                      "If the target restores its own number, freezing will not work -\n"
                                      "use Find Writes and a code patch instead.");
                ImGui::SameLine();
            }
            // Kind 4 dynamic value: apply the typed number to the script's variable.
            // Shown as soon as the script declares alloc(NAME,SIZE); enabled once the
            // detour is applied (that is when the variable address exists).
            if (c.kind == 4 && cheat_declares_dynamic_var(c)) {
                if (!c.rtApplied) ImGui::BeginDisabled();
                if (ImGui::SmallButton("Apply##dyn")) {
                    int32_t typed = 0;
                    std::string perr;
                    if (!c.rtApplied) {
                        app.addlog("apply: enable the detour first so its variable exists");
                    } else if (c.rtVars.empty()) {
                        app.addlog("apply: this detour has no allocated variable yet; re-enable it");
                    } else if (!hx::parse_typed_value(hx::ScanType::I32, c.value, &typed, &perr)) {
                        app.addlog("apply refused: '" + std::string(c.value) + "' is not a 32-bit number");
                    } else if (!app.target.write(c.rtVars[0].addr, &typed, sizeof(typed))) {
                        app.addlog("apply failed: could not write the variable in the target");
                    } else {
                        app.addlog(std::string("set '") + c.label + "' = " + c.value +
                                   " (variable " + c.rtVars[0].name + ")");
                    }
                }
                if (!c.rtApplied) ImGui::EndDisabled();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip(c.rtApplied
                        ? "Write this number to the script's variable in the target."
                        : "Enable the detour (Freeze) first; the variable is allocated when it applies.");
                ImGui::SameLine();
            }
            // Note editor: "i" (filled if a note exists) opens a small popup.
            if (ImGui::SmallButton(c.note[0] ? "i*" : "i")) ImGui::OpenPopup("note");
            if (ImGui::IsItemHovered() && c.note[0]) ImGui::SetTooltip("%s", c.note);
            if (ImGui::BeginPopup("note")) {
                ImGui::TextDisabled("Tip shown in the trainer (e.g. the target caps this at 60):");
                ImGui::SetNextItemWidth(340);
                ImGui::InputText("##note", c.note, sizeof(c.note));
                if (c.kind == 2) {
                    ImGui::TextDisabled("Auto-assembler script cheat (%zu chars).", c.script.size());
                    ImGui::TextDisabled("Re-applied from source each session, so it survives restarts.");
                    if (ImGui::Button("Open in Auto Asm")) {
                        std::string_view name;
                        if (!ui_buffer_text(c.label, sizeof(c.label), name)) app.addlog("script open failed: unterminated cheat label");
                        else if (import_aa_editor(app, c.script, name)) app.pendingTab = "Auto Asm";
                    }
                    ImGui::SameLine();
                    if (ImGui::Button("Replace from Auto Asm")) {
                        std::string_view source;
                        std::string error;
                        if (!ui_buffer_text(app.aaCode, sizeof(app.aaCode), source) || !replace_cheat_source(c, source, &error))
                            app.addlog("script replace failed: " + (error.empty() ? "unterminated editor source" : error));
                        else {
                            app.addlog("script updated from Auto Asm: " + std::string(c.label));
                            app.toast("script updated from the Auto Asm tab");
                        }
                    }
                } else if (c.kind == 5) {
                    ImGui::TextDisabled("Lua script cheat: the ON chunk runs when you switch the cheat on;");
                    ImGui::TextDisabled("the OFF chunk runs when you switch it off. Runs in the injected runtime.");
                    static char luaOnBuf[hx::kMaxAsmSource];
                    static char luaOffBuf[hx::kMaxAsmSource];
                    snprintf(luaOnBuf, sizeof(luaOnBuf), "%s", c.script.c_str());
                    snprintf(luaOffBuf, sizeof(luaOffBuf), "%s", c.scriptOff.c_str());
                    ImGui::TextUnformatted("ENABLE (required):");
                    if (ImGui::InputTextMultiline("##luaon", luaOnBuf, sizeof(luaOnBuf), ImVec2(360, 80)))
                        c.script.assign(luaOnBuf);
                    ImGui::TextUnformatted("DISABLE (optional):");
                    if (ImGui::InputTextMultiline("##luaoff", luaOffBuf, sizeof(luaOffBuf), ImVec2(360, 60)))
                        c.scriptOff.assign(luaOffBuf);
                    if (c.script.empty())
                        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1),
                                           "An enable chunk is required before this cheat can be enabled.");
                    ImGui::TextDisabled("Tip: use umf.on_frame(...) in ENABLE and umf.off_frame(id) in DISABLE.");
                } else if (c.kind == 4) {
                    // Raw detour: author code + AOB location + acknowledgement.
                    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.55f, 0.3f, 1));
                    ImGui::TextWrapped("Unproven / author's responsibility. This injects your own logic "
                                       "at a pattern-resolved site. It cannot be mathematically certified; "
                                       "a mistake can corrupt the target.");
                    ImGui::PopStyleColor();
                    ImGui::SetNextItemWidth(340);
                    ImGui::InputTextWithHint("##raob", "location pattern, e.g. 89 41 20 48 8B 7C 24 40",
                                             c.aob, sizeof(c.aob));
                    ImGui::SetNextItemWidth(340);
                    ImGui::InputTextWithHint("##rmod", "module to scan (empty = whole process)", c.module,
                                             sizeof(c.module));
                    static char rawBuf[hx::kMaxAsmSource];
                    snprintf(rawBuf, sizeof(rawBuf), "%s", c.script.c_str());
                    if (ImGui::InputTextMultiline("##rcode2", rawBuf, sizeof(rawBuf), ImVec2(340, 60))) {
                        c.script.assign(rawBuf);
                    }
                    ImGui::TextDisabled("Your code replaces the instruction(s) at the match, then jumps back.");
                    bool ack = c.advanced;
                    if (ImGui::Checkbox("I understand this injects custom logic and cannot be certified", &ack))
                        c.advanced = ack;
                    if (!c.advanced)
                        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1),
                                           "Enable is refused until this box is ticked.");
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
    if (removeIdx >= 0 && (size_t)removeIdx < app.cheats.size()) {
        auto& c = app.cheats[removeIdx];
        std::string error;
        if (hx::code_cheat_owns_memory(c) && !hx::apply_patch_cheat(app.target, c, false, &error))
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
    item("Wizard", "Start here. A guided 4-step flow: choose Health/Money/Ammo/Speed/Other, enter the in-target number, change it and say up/down/same, then click 'Make cheat' to drop it straight into the Trainer. No scanner knowledge needed.");
    item("Scanner", "Find a value. Set type (int32 first; HP is often float; money often double), type the number, First Scan. Change it in-game, pick increased/decreased, Next Scan. Repeat to a few results. int32 and float scans use an AVX2 fast path when your CPU has it. Results are paged (500 per page) - use the page buttons to see them all. Right-click a result -> Add to Trainer / Watch / Hex / Disasm. 'First Scan (unknown)' when you don't know the number. Switch 'search' to AOB pattern (byte signature, survives updates) or Text string.");
    item("Trainer", "Saved value, AOB NOP, cave-script and pointer-chain cheats. Pointer cheats re-resolve the path before each write; if the path is broken, writes pause rather than reuse an old address. Toggle mode flips Freeze; Set once writes on the hotkey. Locked/floor/cap freezes and F1-F12 hotkeys work in-game. Save/Load preserves paths in .hexforge, and Export Trainer embeds them in a shareable executable that waits for the game.");
    item("Pointer Scan", "Search for module+offset paths to an address using the background scan, progress and Cancel. Save map, restart the game, Load map, then Revalidate. Green means the path currently reaches readable memory, not proof it is the right object; compare it to the value you found again. Choose a cheat type and click Add to Trainer to save a resolving path as a restart-tolerant value cheat.");
    item("Find Writes", "Becomes the target's debugger and arms a CPU hardware breakpoint to catch the exact instructions that write/read an address. This is how you find shared code (e.g. the ammo-decrement that hits every weapon) to NOP in Disasm. Click Stop to detach cleanly. KNOWN LIMITATION: this is the only feature that uses Windows hardware breakpoints; in the debug-detach window under heavy thread churn Windows can deliver a breakpoint exception after detach and terminate the target (STATUS_SINGLE_STEP). Documented Windows debug-API limitation (LLVM PR #115712, GDB windows-nat.c), not a HexForge defect; HexForge fails closed but the target can die. Measured 1/40 idle, 5/40 under contention. Opt-in only.");
    item("Disasm", "CPU instructions at an address (Zydis). Auto-updates when you jump here from elsewhere. Double-click (or right-click Follow) a jump/call to navigate, '< Back' returns. Right-click to NOP/patch (with Revert), Copy as AOB, Show in Hex, Watch who writes, or 'Create code cave here' to build an Auto Asm script for that instruction.");
    item("Auto Asm", "The pro feature: a Cheat-Engine-style auto assembler. It allocates a code cave in the target (near the patch site so a 5-byte jmp reaches it), assembles your instructions into it, and redirects the target's code there - so one patch covers EVERY weapon/entity instead of freezing one value. 'Check' validates the whole script (caves, labels, encodings) without writing anything; 'Enable' applies it through a stopped/debugger barrier with entry and cave readback; 'Disable' restores original bytes and retains published caves until target exit. Easiest start: Find Writes -> Disasm -> right-click -> Create code cave here.");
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
        std::string text, error;
        for (const auto& line : app.log) { text += line; text += '\n'; }
        if (hx::save_file(path, text, &error)) app.addlog("log saved to hexforge-log.txt");
        else app.addlog("log save failed: " + error);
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
    char text[1024];
    int count = snprintf(text, sizeof(text),
        "accent=%d\nwritableOnly=%d\nluaRunOnConnect=%d\nexpertMode=%d\nluaScriptPath=%s\n",
        app.accent, app.writableOnly ? 1 : 0, app.luaRunOnConnect ? 1 : 0,
        app.expertMode ? 1 : 0, app.luaScriptPath);
    std::string error;
    if (count < 0 || (size_t)count >= sizeof(text) ||
        !hx::save_file(path, std::string_view(text, (size_t)count), &error))
        app.addlog("settings save failed: " + (error.empty() ? "could not serialize settings" : error));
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
        else if (k == "luaRunOnConnect") app.luaRunOnConnect = atoi(v.c_str()) != 0;
        else if (k == "expertMode") app.expertMode = atoi(v.c_str()) != 0;
        else if (k == "luaScriptPath") snprintf(app.luaScriptPath, sizeof(app.luaScriptPath), "%s", v.c_str());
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
    ImGui::TextDisabled("Writable-only is faster and finds values; untick to also scan read-only/code.");

    ImGui::Separator();
    ImGui::TextUnformatted("Expert mode");
    bool expert = app.expertMode;
    if (ImGui::Checkbox("Expert mode (advanced features pre-acknowledged)", &expert)) {
        if (expert) app.expertPromptOpen = true;   // confirm before enabling
        else { app.expertMode = false; save_settings(app); app.toast("expert mode off"); }
    }
    ImGui::TextDisabled("When on, dangerous features (raw detours, unchecked code replacement) are\n"
                        "allowed after a single acceptance instead of being blocked per item. You can still\n"
                        "be prompted per item. Turning it off does not disarm anything already applied.");
    if (app.expertMode)
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.3f, 1), "Expert mode is ON - the target may be corrupted by your own patches.");
    if (app.expertPromptOpen) {
        ImGui::OpenPopup("Confirm expert mode");
        app.expertPromptOpen = false;
    }
    if (ImGui::BeginPopupModal("Confirm expert mode", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.3f, 1),
                           "Advanced Feature: this may crash or corrupt the target.");
        ImGui::TextWrapped("Expert mode removes per-item acknowledgement blockers for dangerous "
                           "features. You accept responsibility for any damage. Nothing here is "
                           "certified for arbitrary code.");
        ImGui::Separator();
        if (ImGui::Button("I understand the risk", ImVec2(200, 0))) {
            app.expertMode = true;
            save_settings(app);
            app.addlog("expert mode ON (risk acknowledged)");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(90, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Speedhack (experimental clock scaling)");
    static float speedRate = 1.0f;
    ImGui::SetNextItemWidth(220);
    ImGui::SliderFloat("##speed", &speedRate, 0.25f, 4.0f, "%.2fx");
    ImGui::SameLine();
    if (!app.rt.connected() || !app.expertMode) ImGui::BeginDisabled();
    if (ImGui::Button("Apply speed")) {
        char code[128];
        snprintf(code, sizeof(code), "umf.speed(%.3f)", (double)speedRate);
        lua_submit(app, code, false);
        app.addlog("speedhack: requesting " + std::to_string(speedRate).substr(0, 4) + "x (experimental)");
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset clock")) {
        lua_submit(app, "umf.speed_off()", false);
        app.addlog("speedhack: clock restored");
    }
    if (!app.rt.connected() || !app.expertMode) ImGui::EndDisabled();
    if (!app.expertMode)
        ImGui::TextColored(ImVec4(1, 0.71f, 0.33f, 1), "Enable Expert mode above to unlock the speedhack.");
    ImGui::TextDisabled("Hooks QueryPerformanceCounter/GetTickCount64/GetTickCount. Audio and physics can\n"
                        "desync. Requires the injected runtime; rate is clamped to 0.25x..4x.");

    ImGui::Separator();
    ImGui::TextUnformatted("Rights");
    ImGui::TextColored(hx::is_elevated() ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(1, 0.71f, 0.33f, 1),
                       hx::is_elevated() ? "Running elevated (full access)" : "Not elevated - some targets need admin");

    ImGui::Separator();
    ImGui::TextUnformatted("About");
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "%s v%s", hx::kBrandName, hx::kVersion);
    ImGui::TextDisabled("Native memory scanner, Zydis auto-assembler + trampoline hooks, hardware");
    ImGui::TextDisabled("Find Writes, struct dissector, DX11 in-game overlay, and an async Lua engine.");
    ImGui::TextDisabled("By %s - actively developed; issues and pull requests welcome.", hx::kAuthor);
    ImGui::Separator();

    // Community / support: real, clickable links so the repo is discoverable from
    // inside the tool. ShellExecute avoids any dependency on the host framework.
    auto open_url = [](const char* url) {
        if (!url || !url[0]) return;
        int n = MultiByteToWideChar(CP_UTF8, 0, url, -1, nullptr, 0);
        std::wstring w(n, 0);
        MultiByteToWideChar(CP_UTF8, 0, url, -1, w.data(), n);
        if (!w.empty() && w.back() == L'\0') w.pop_back();
        ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    };
    if (ImGui::Button("GitHub repository", ImVec2(180, 0))) open_url(hx::kRepoUrl);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", hx::kRepoUrl);
    if (hx::kDiscordUrl[0]) {
        ImGui::SameLine();
        if (ImGui::Button("Discord community", ImVec2(180, 0))) open_url(hx::kDiscordUrl);
    } else {
        ImGui::SameLine();
        ImGui::TextDisabled("Discord community: coming soon");
    }
    ImGui::TextDisabled("Report bugs and track the roadmap on GitHub. HexForge keeps evolving:");
    ImGui::TextDisabled("found a problem? open an issue; have a fix? send a pull request.");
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

static void tick_trainer(App& app) {
    if (!app.target.attached()) return;
    if (hx::debugger_process_reserved(app.target.pid())) return;
    std::string mismatch;
    bool matches = trainer_target_matches(app, &mismatch);
    for (size_t ci = 0; ci < app.cheats.size(); ++ci) {
        Cheat& c = app.cheats[ci];
        // Lua cheats run through the injected runtime, not the external debugger,
        // so they are not gated by target-module identity or debugger reservation.
        if (hx::is_lua_cheat(c)) {
            if (!app.rt.connected() || app.luaPending) continue;
            if (c.rtLuaPending) continue;   // a chunk for this cheat is in flight
            if (c.freeze && !c.rtLuaOn) {
                if (c.script.empty()) { c.freeze = false; c.rtError = "no enable script"; continue; }
                lua_submit(app, c.script, false, (int)ci, /*enable=*/true);
            } else if (!c.freeze && c.rtLuaOn) {
                if (!c.scriptOff.empty()) lua_submit(app, c.scriptOff, false, (int)ci, /*enable=*/false);
                else { c.rtLuaOn = false; c.rtError.clear(); }
            }
            continue;
        }
        if (!matches) {
            c.rtError = mismatch;
            if (c.kind == 3) c.rtAddr = 0;
            continue;
        }
        if (hx::is_code_cheat(c)) {
            if (c.rtRecoveryPending) { c.freeze = false; continue; }
            // An unacknowledged raw detour is never enabled, even if freeze was set
            // programmatically. Clear it silently (the checkbox is also disabled).
            if (hx::cheat_requires_acknowledgement(c)) { c.freeze = false; continue; }
            if (c.freeze && !c.rtApplied) {
                std::vector<hx::ActiveScript> busy = code_patch_owners(app);
                std::string perr;
                if (!hx::apply_patch_cheat(app.target, c, true, &perr, &busy)) {
                    c.freeze = false;
                    app.addlog("code cheat '" + std::string(c.label) + "' refused: " + perr);
                    app.toast("code cheat refused - see Log");
                }
            } else if (!c.freeze && hx::code_cheat_owns_memory(c)) {
                hx::apply_patch_cheat(app.target, c, false, &c.rtError);
            }
        } else if (hx::is_value_cheat(c) && c.mode == 0 && c.freeze) {
            apply_freeze(app, c);
        } else if (c.kind == 3) {
            hx::resolve_value_address(app.target, c);
        }
    }
}

static void drawUI(App& app) {
    if (app.rt.connected()) app.rt.pump();
    poll_lua_pending(app);
    maybe_autorun_lua(app);
    if (app.editAddr && (!app.target.attached() || app.editPid != app.target.pid())) cancel_scalar_edit(app);
    if (app.structEdit >= 0 && (!app.target.attached() || app.structEditPid != app.target.pid())) cancel_struct_edit(app);

    // Tab-switch requests are consumed at the START of a frame, not the end.
    // A request raised by a tab that sits *after* its target in the tab bar
    // (e.g. Modules -> Disasm/Hex, Memory Map -> Hex) is set only after that
    // target's BeginTabItem has already run, so it has to survive to the next
    // frame. Clearing it at frame end destroyed exactly those requests.
    const char* pendingThisFrame = app.pendingTab;
    app.pendingTab = nullptr;

    if (app.target.attached() && !hx::debugger_process_reserved(app.target.pid())) {
        tick_trainer(app);
        for (auto& w : app.watches)
            if (w.freeze) apply_freeze(app, w);
    }
    // Overlay sync: the injected runtime auto-arms the overlay, so as soon as we
    // are connected to it we push rows without requiring the operator to press a
    // button. Apply in-game toggles here, and re-push periodically so the overlay
    // never drifts from the roster.
    if (app.rt.connected()) {
        if (!app.overlayArmed) {
            app.overlayArmed = true;
            app.overlayNextSync = 0.0;
            app.addlog("overlay: connected to the injected runtime; cheating rows will appear over the target");
        }
        overlay_poll_toggles(app);
        const double now = (double)GetTickCount64() / 1000.0;
        if (now >= app.overlayNextSync) {
            overlay_push_rows(app);
            app.overlayNextSync = now + 1.0;
        }
    }
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    // The window itself never scrolls: the header and tab bar stay pinned, and
    // each tab page scrolls inside its own child. Previously the whole window
    // scrolled, so scrolling pushed the tab bar off-screen.
    ImGui::Begin("Hexforge##main", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    // header
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.49f, 0.36f, 1.0f, 1.0f));
    ImGui::SetWindowFontScale(1.4f);
    ImGui::TextUnformatted("HEXFORGE");
    ImGui::SetWindowFontScale(1.0f);
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::TextDisabled("%s  |  by %s", hx::kTagline, hx::kAuthor);
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 240);
    ImGui::TextColored(hx::is_elevated() ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(1, 0.71f, 0.33f, 1),
                       hx::is_elevated() ? "ADMIN" : "not elevated");
    if (app.expertMode) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1, 0.45f, 0.3f, 1), "| EXPERT");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Expert mode: dangerous features are pre-acknowledged.");
    }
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

    auto debugger = app.target.debugger_status();
    if (debugger.phase == hx::DebugPhase::RecoveryPending || debugger.phase == hx::DebugPhase::Stopped) {
        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f),
                           "Debugger recovery %llu: %zu suspensions, %zu register restores, %zu queued watch events%s%s",
                           (unsigned long long)debugger.recoveryID, debugger.ownedSuspensions,
                           debugger.registerRestores, debugger.queuedWatchEvents,
                           debugger.watchDrainPending ? ", event drain pending" : "",
                           debugger.byteRecoveryPending ? ", byte rollback pending" : "");
        ImGui::SameLine();
        if (ImGui::SmallButton("Retry debugger cleanup")) {
            std::string error;
            if (app.target.retry_debugger_cleanup(&error)) app.addlog("debugger ownership recovered");
            else app.addlog("debugger retry retained ownership: " + error);
        }
    }
    for (const auto& recovery : hx::orphaned_debugger_recoveries()) {
        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "Retained debugger recovery %llu (pid %u)",
                           (unsigned long long)recovery.recoveryID, recovery.pid);
        ImGui::SameLine();
        char recoveryKey[48];
        snprintf(recoveryKey, sizeof(recoveryKey), "debugger-%llu", (unsigned long long)recovery.recoveryID);
        ImGui::PushID(recoveryKey);
        if (ImGui::SmallButton("Retry retained debugger")) {
            std::string error;
            if (hx::retry_orphaned_debugger_recovery(recovery.recoveryID, &error)) app.addlog("retained debugger recovery completed");
            else app.addlog("retained debugger recovery refused: " + error);
        }
        ImGui::PopID();
    }
    for (const auto& activity : hx::process_activity_recoveries()) {
        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "Remote execution recovery %llu (pid %u)%s",
                           (unsigned long long)activity.recoveryID, activity.pid,
                           activity.countsKnown ? "" : " - initial operation still running");
        if (activity.countsKnown) {
            ImGui::SameLine();
            ImGui::TextDisabled("%zu owned handles/load references, %zu argument allocations", activity.ownedHandles, activity.remoteAllocations);
        }
        ImGui::SameLine();
        char activityKey[48];
        snprintf(activityKey, sizeof(activityKey), "activity-%llu", (unsigned long long)activity.recoveryID);
        ImGui::PushID(activityKey);
        ImGui::BeginDisabled(activity.phase == hx::DebugPhase::Starting);
        if (ImGui::SmallButton("Retry remote execution cleanup")) {
            std::string error;
            if (hx::retry_process_activity(activity.recoveryID, &error)) app.addlog("remote execution ownership recovered; injection was not replayed");
            else app.addlog("remote execution still owns its arguments/handles: " + error);
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    auto cleanup = app.target.write_cleanup_status();
    if (cleanup.pending()) {
        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "Memory cleanup pending: %zu protection ranges%s",
                           cleanup.protectionRanges.size(), cleanup.cachePending ? " and instruction cache" : "");
        ImGui::SameLine();
        if (ImGui::SmallButton("Retry memory cleanup")) {
            std::string error;
            if (app.target.retry_write_cleanup(&error)) app.addlog("memory write cleanup recovered");
            else app.addlog("memory cleanup retry refused: " + error);
        }
    }
    for (const auto& recovery : hx::orphaned_target_recoveries()) {
        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "Retained target recovery %llu (pid %u)",
                           (unsigned long long)recovery.recoveryID, recovery.pid);
        ImGui::SameLine();
        char recoveryKey[32];
        snprintf(recoveryKey, sizeof(recoveryKey), "%llu", (unsigned long long)recovery.recoveryID);
        ImGui::PushID(recoveryKey);
        if (ImGui::SmallButton("Retry retained target")) {
            std::string error;
            if (hx::retry_orphaned_target_recovery(recovery.recoveryID, &error)) app.addlog("retained target recovery completed");
            else app.addlog("retained target recovery refused: " + error);
        }
        ImGui::PopID();
    }

    drawTargets(app);
    ImGui::SameLine();

    ImGui::BeginChild("right", ImVec2(0, 0), false);
    if (ImGui::BeginTabBar("tabs", ImGuiTabBarFlags_FittingPolicyScroll)) {
        auto tabFlags = [&](const char* name) -> ImGuiTabItemFlags {
            return (pendingThisFrame && strcmp(pendingThisFrame, name) == 0) ? ImGuiTabItemFlags_SetSelected : 0;
        };
        // Each page owns a scrollable child so the tab bar itself stays pinned and
        // a long page never clips the controls at the top.
        auto page = [&](const char* name, ImGuiTabItemFlags flags, void (*draw)(App&)) {
            if (ImGui::BeginTabItem(name, nullptr, flags)) {
                ImGui::BeginChild(name, ImVec2(0, 0), false);
                draw(app);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        };
        page("Wizard", 0, drawWizard);
        page("Scanner", 0, drawScanner);
        {
            ImGuiTabItemFlags trFlags = app.gotoTrainer ? ImGuiTabItemFlags_SetSelected : tabFlags("Trainer");
            page("Trainer", trFlags, drawTrainer);
            app.gotoTrainer = false;
        }
        page("Watch", 0, drawWatch);
        page("Pointer Scan", tabFlags("Pointer Scan"), drawPointerScan);
        page("Find Writes", tabFlags("Find Writes"), drawFindWrites);
        page("Disasm", tabFlags("Disasm"), drawDisasm);
        page("Auto Asm", tabFlags("Auto Asm"), drawAutoAsm);
        page("Hex", tabFlags("Hex"), drawHex);
        page("Struct", 0, drawStruct);
        page("Memory Map", 0, drawMemoryMap);
        page("Modules", 0, drawModules);
        page("Runtime", 0, drawRuntime);
        page("Settings", 0, drawSettings);
        page("Help", 0, drawHelp);
        page("Log", 0, drawLog);
        ImGui::EndTabBar();
    }
    ImGui::EndChild();

    drawToasts(app);
    ImGui::End();
}

// ── headless self-test (hexforge_tool.exe --selftest) ────────────────────────
// Exercises the auto-assembler end to end against this very process: allocate a
// scratch "code site", detour it into a cave, verify the emitted bytes, then
// Disable and verify the original bytes came back while published caves remain
// executable and immutable. External child tests verify exact-exit retirement.
// Results go to hexforge-selftest.txt next to the exe; exit code = failures.
static int run_selftest() {
    int fails = 0, checks = 0;
    HANDLE report = CreateFileW((exe_dir() + L"hexforge-selftest.txt").c_str(), GENERIC_WRITE,
                                FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (report == INVALID_HANDLE_VALUE) return 1;
    bool reportFailed = false;
    auto record = [&](const std::string& text) {
        DWORD written = 0;
        if (!WriteFile(report, text.data(), (DWORD)text.size(), &written, nullptr) || written != text.size())
            reportFailed = true;
    };
    auto check = [&](bool ok, const std::string& what) {
        std::string line = (ok ? "[ ok ] " : "[FAIL] ") + what + "\n";
        record(line); // a crash must not leave an old successful report behind
        ++checks;
        if (!ok) fails++;
    };

    hx::Target t;
    std::string err;
    if (!t.attach(GetCurrentProcessId(), err)) {
        check(false, "attach to self: " + err);
    } else {
        check(true, "attached to self");
    test_trainer(t, exe_dir(), check);
    test_backend(check);
    test_debug_controller(check);
    test_debugger_native(check);

        // A scratch page stands in for game code, so nothing real is patched.
        uintptr_t site = (uintptr_t)VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        check(site != 0, "fixture-owned native scratch site");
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
                bool caveKnown = !act.allocs.empty() && cave == act.allocs[0].addr;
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

                check(hx::asm_disable(t, act), "Disable transfers published cave ownership after byte undo");
                uint8_t after[6] = {};
                check(t.read(site, after, sizeof(after)), "read site after Disable");
                check(memcmp(after, orig, 6) == 0, "Disable restored the original bytes exactly");

                MEMORY_BASIC_INFORMATION mbi{};
                SIZE_T q = VirtualQuery((LPCVOID)cave, &mbi, sizeof(mbi));
                uint8_t retained[32] = {};
                check(q != 0 && mbi.State == MEM_COMMIT && mbi.Protect == PAGE_EXECUTE_READWRITE &&
                      t.read(cave, retained, sizeof(retained)) && memcmp(retained, cb, sizeof(cb)) == 0 &&
                      !t.free_exec(cave) && !t.write(cave, orig, sizeof(orig)),
                      "Disable retains immutable executable cave bytes until exact target exit");
            }
            VirtualFree((void*)site, 0, MEM_RELEASE);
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
            uintptr_t site = (uintptr_t)VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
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
                        std::vector<hx::ActiveScript> busy = hx::armed_code_patches(t, back.cheats);
                        std::string derr;
                        bool dok = hx::apply_patch_cheat(t, dup, true, &derr, &busy);
                        check(!dok && derr.find("already patched") != std::string::npos,
                              "a second cheat on the same site is refused");
                        if (dok) hx::apply_patch_cheat(t, dup, false);

                        App trainerOwner;
                        trainerOwner.cheats = back.cheats;
                        auto uiBusy = code_patch_owners(trainerOwner);
                        hx::ActiveScript aa;
                        hx::AsmResult ar;
                        check(!hx::asm_enable(t, script, "overlap", aa, ar, false, &uiBusy) &&
                              ar.error.find("already patched") != std::string::npos && aa.allocs.empty(),
                              "Auto Asm uses trainer-script ownership and refuses overlap");
                        bool caveRefused = false;
                        if (!back.cheats[0].rtScript.allocs.empty()) {
                            const auto& allocation = back.cheats[0].rtScript.allocs[0];
                            char caveScript[128];
                            snprintf(caveScript, sizeof(caveScript), "0x%llX:\nnop\n",
                                     (unsigned long long)(allocation.addr + allocation.span - 1));
                            caveRefused = !hx::asm_enable(t, caveScript, "cave overlap", aa, ar, false, &uiBusy) &&
                                          ar.error.find("allocated") != std::string::npos;
                        }
                        check(caveRefused, "another script cannot patch an owner's page-rounded cave padding");

                        App asmOwner;
                        asmOwner.aaActive = {back.cheats[0].rtScript};
                        uiBusy = code_patch_owners(asmOwner);
                        dup = back.cheats[0];
                        dup.rtApplied = false;
                        dup.rtScript = hx::ActiveScript{};
                        check(!hx::apply_patch_cheat(t, dup, true, &derr, &uiBusy) && !dup.rtApplied,
                              "trainer scripts also refuse overlap with Auto Asm owners");

                        hx::apply_patch_cheat(t, back.cheats[0], false);
                        uint8_t after[8] = {};
                        t.read(site, after, sizeof(after));
                        check(memcmp(after, seed, sizeof(seed)) == 0,
                              "kind=2 cheat disarm restored the original bytes");
                        check(!back.cheats[0].rtApplied, "kind=2 cheat clears its applied state");
                    }
                }
                VirtualFree((void*)site, 0, MEM_RELEASE);
            }
        }
    }

    // Static transaction validation must fail before touching any scratch-site
    // bytes. All addresses below are local allocations, never a live game.
    {
        uintptr_t site = (uintptr_t)VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        check(site != 0, "transaction tests allocate a scratch site");
        if (site) {
            const uint8_t seed[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
            check(t.write(site, seed, sizeof(seed)), "transaction tests seed the original bytes");
            auto address = [](uintptr_t at) {
                char b[32];
                snprintf(b, sizeof(b), "0x%llX", (unsigned long long)at);
                return std::string(b);
            };
            const std::string origin = address(site) + ":\n";
            auto unchanged = [&] {
                uint8_t after[8] = {};
                return t.read(site, after, sizeof(after)) && memcmp(after, seed, sizeof(seed)) == 0;
            };
            auto reject = [&](const std::string& source, const std::string& what) {
                hx::ActiveScript act;
                hx::AsmResult res;
                bool ok = hx::asm_enable(t, source, what, act, res);
                check(!ok && !res.ok && !res.error.empty() && act.restore.empty() && act.allocs.empty() && unchanged(),
                      what + " (no target writes or lost ownership)");
                if (!act.restore.empty() || !act.allocs.empty()) hx::asm_disable(t, act);
            };

            char wrapped[48];
            snprintf(wrapped, sizeof(wrapped), "0x1%016llX", (unsigned long long)site);
            reject(origin + "db 90\n" + wrapped + ":\ndb CC\n", "overflowing origin literal is refused");
            reject("0xFFFFFFFFFFFFFFFF+" + address(site) + ":\nnop\n", "address addition overflow is refused");
            reject(address(site) + "-" + address(site) + "-1+" + address(site) + ":\nnop\n",
                   "intermediate address subtraction underflow is refused");
            reject("define(limit, 0xFFFFFFFFFFFFFFFF*2)\n" + origin + "dq limit\n",
                   "expression multiplication overflow is refused");
            reject("define(limit, 10/0)\n" + origin + "dq limit\n", "division by zero is refused");
            reject(origin + "mov rax, 0xFFFFFFFFFFFFFFFF+1\n", "immediate expression overflow is refused");
            reject(origin + "mov eax, 1++2\n", "empty arithmetic terms are refused");
            reject(origin + "mov rax, \"hexforge-no-such-module.dll\"+1\n",
                   "missing instruction modules never substitute address zero");
            reject("alloc(newmem, 18446744073709551617)\n" + origin + "nop\n",
                   "overflowing allocation sizes cannot wrap to one byte");
            reject("alloc(newmem, -18446744073709551615)\n" + origin + "nop\n",
                   "negative allocation sizes cannot wrap to one byte");
            reject("alloc(newmem, 1)\ndefine(newmem, 1)\n" + origin + "nop\n",
                   "a constant cannot replace an owned allocation symbol");
            reject("alloc(newmem, 1) trailing\n" + origin + "nop\n",
                   "directive parsing never discards trailing text");

            const std::string cave = "alloc(newmem, 1, " + address(site) + ")\n";
            reject(cave + origin + "jmp newmem\nnewmem:\ndb 90 C3\n",
                   "oversized cave bodies cannot be reclassified as patches");
            reject(cave + "newmem:\nnop\nnop\n" + origin + "jmp newmem\n",
                   "a cave cursor cannot run past its declared end");
            reject(cave + "newmem+1:\nnop\n" + origin + "jmp newmem\n",
                   "an origin at the cave's logical end is refused");
            reject(cave + "newmem+100:\nnop\n" + origin + "jmp newmem\n",
                   "writes in page-rounded allocation slack are refused");
            reject(cave + "newmem-1:\ndb 90 C3\n" + origin + "jmp newmem\n",
                   "a patch crossing into a cave is refused");
            reject(cave + "newmem:\nnop\nnewmem:\nret\n" + origin + "jmp newmem\n",
                   "re-entering a cave cannot overwrite its earlier body");

            reject(origin + "db 90 C3\n" + origin + "db CC\n", "duplicate patch origins are refused");
            reject(origin + "db 90 C3 CC\n" + address(site + 1) + ":\ndb 90 90 CC\n",
                   "partially overlapping patch ranges are refused");
            reject(origin + "db 90 C3 CC 90\n" + address(site + 1) + ":\ndb CC\n",
                   "contained patch ranges are refused");
            reject(address(site + 1) + ":\ndb 90 CC\n" + origin + "db 90 C3\n",
                   "reverse-ordered overlaps are refused");
            reject(cave + "newmem:\nret\n" + origin + "jmp newmem\n0x1:\nnop\n",
                   "unreadable later originals are discovered before the first detour");
            reject("0xFFFFFFFFFFFFFFFF:\nnop\n", "instruction address advancement cannot wrap");

            std::string nul = cave + origin + "nop\n";
            nul.push_back('\0');
            nul += "junk\n";
            reject(nul, "embedded NUL cannot hide a script suffix");
            reject(origin + "mov eax, 1" + std::string(210, ' ') + "junk\n",
                   "an overlong operand cannot apply its valid prefix");

            hx::ActiveScript act;
            hx::AsmResult res;
            std::string exact = origin + "nop\n//";
            exact.resize(hx::kMaxAsmSource, 'x');
            check(hx::asm_enable(t, exact, "source boundary", act, res, true) && res.ok &&
                  act.allocs.empty() && act.restore.empty() && unchanged(),
                  "the exact 1 MiB source boundary passes Check without writes");
            reject(exact + 'x', "the source budget plus one is refused");
            std::string lineBoundary = "alloc(newmem, 65536)\nnewmem:\n";
            for (size_t i = 0; i < hx::kMaxAsmLines - 2; ++i) lineBoundary += "nop\n";
            check(hx::asm_enable(t, lineBoundary, "line boundary", act, res, true) && act.allocs.empty() && unchanged(),
                  "the exact line budget accepts a final newline and cleans up");
            reject(lineBoundary + "nop\n", "the physical line budget plus one is refused");
            std::string expanded = cave + "newmem:\n";
            for (size_t i = 0; i < hx::kMaxAsmLines / 15 + 1; ++i) expanded += "pushad\n";
            reject(expanded, "macro expansion is bounded before allocating caves");

            std::string reserved;
            for (int i = 0; i < 4; ++i) reserved += "alloc(mem" + std::to_string(i) + ", 16777216)\n";
            check(hx::asm_enable(t, reserved + origin + "nop\n", "reservation boundary", act, res, true) &&
                  act.allocs.empty() && unchanged(), "the exact 64 MiB reservation budget passes Check and cleans up");
            reject(reserved + "alloc(excess, 1)\n" + origin + "nop\n",
                   "page-rounded aggregate cave reservations cannot exceed the budget");

            bool ok = hx::asm_enable(t, cave + origin + "jmp newmem\nnewmem:\nret\n", "exact cave", act, res);
            check(ok && act.allocs.size() == 1 && act.allocs[0].size == 1 && act.allocs[0].span >= 0x1000,
                  "an exact-fit cave retains declared and page-rounded ownership");
            if (ok) {
                uint8_t byte = 0;
                check(!act.allocs.empty() && t.read(act.allocs[0].addr, &byte, 1) && byte == 0xC3,
                      "exact-fit cave is initialized before its detour is published");
                check(hx::asm_disable(t, act) && unchanged(), "exact-fit cave Disable restores the original site");
            }

            ok = hx::asm_enable(t, origin + "db 90 C3\n" + address(site + 2) + ":\ndb CC 90\n",
                                "adjacent patches", act, res);
            check(ok && act.restore.size() == 1, "adjacent patches merge without false overlap");
            if (ok) check(hx::asm_disable(t, act) && unchanged(), "merged adjacent patches restore exactly");

            ok = hx::asm_enable(t, address(site + 2) + ":\ndb CC 90\n" + origin + "db 90 C3\n",
                                "reverse adjacent", act, res);
            check(ok && act.restore.size() == 2, "reverse-ordered adjacent patches remain valid");
            if (ok) check(hx::asm_disable(t, act) && unchanged(), "reverse-ordered patches restore exactly");

            std::string signedScript = "define(NEG, -1)\ndefine(MIN, -0x8000000000000000)\n" + origin +
                                       "mov rax, NEG\nret\n" + address(site + 0x20) + ":\ndq MIN, FFFFFFFFFFFFFFFF\n";
            ok = hx::asm_enable(t, signedScript, "signed constants", act, res);
            check(ok, "negative constants remain distinct from unsigned addresses");
            if (ok) {
                uint64_t values[2] = {};
                check(((int64_t (*)(void))site)() == -1 && t.read(site + 0x20, values, sizeof(values)) &&
                      values[0] == (uint64_t)INT64_MIN && values[1] == UINT64_MAX,
                      "signed definitions execute and preserve exact qword bit patterns");
                check(hx::asm_disable(t, act) && unchanged(), "signed-constant script restores all original bytes");
            }
            ok = hx::asm_enable(t, origin + "mov eax, 1-2\nret\n", "signed arithmetic", act, res);
            check(ok && ((int (*)(void))site)() == -1, "negative immediate arithmetic still executes correctly");
            if (ok) hx::asm_disable(t, act);

            alignas(8) uint8_t object[64] = {};
            int32_t before = 17, after = 42;
            memcpy(object + 0x10, &before, sizeof(before));
            memcpy(object + 0x30, &after, sizeof(after));
            std::string signs = "define(OFF, -0x10)\n" + origin + "mov eax, [rcx-OFF]\nret\n" +
                                address(site + 0x20) + ":\nDQ 0x10 + 1\n" +
                                address(site + 0x30) + ":\nDB -1 90\n";
            ok = hx::asm_enable(t, signs, "signed symbol operators", act, res);
            check(ok && ((int (*)(void*))site)(object + 0x20) == 42,
                  "subtracting a negative symbol reads the positive memory offset");
            if (ok) {
                uint64_t qword = 0;
                uint8_t bytes[2] = {};
                check(t.read(site + 0x20, &qword, sizeof(qword)) && qword == 0x11 &&
                      t.read(site + 0x30, bytes, sizeof(bytes)) && bytes[0] == 0xFF && bytes[1] == 0x90,
                      "spaced data arithmetic and uppercase signed byte lists remain valid");
                hx::asm_disable(t, act);
            }
            ok = hx::asm_enable(t, "define(OFF, -0x10)\n" + origin + "mov eax, 5+OFF\nret\n",
                                "negative symbol addition", act, res);
            check(ok && ((int (*)(void))site)() == -11, "adding a negative symbol preserves immediate arithmetic");
            if (ok) hx::asm_disable(t, act);
            ok = hx::asm_enable(t, "define(OFF, -0x10)\n" + origin + "mov eax, 2*OFF\nret\n",
                                "negative symbol multiplication", act, res);
            check(ok && ((int (*)(void))site)() == -32, "multiplying a negative symbol preserves its sign");
            if (ok) hx::asm_disable(t, act);

            hx::ActiveScript owned;
            owned.pid = t.pid();
            owned.sessionID = t.pin_session().identity();
            owned.name = "existing owner";
            owned.restore.push_back({site, std::vector<uint8_t>(seed, seed + sizeof(seed))});
            check(!hx::asm_enable(t, origin + "nop\n", "replacement", owned, res) &&
                  owned.name == "existing owner" && owned.restore.size() == 1 && unchanged(),
                  "Enable cannot overwrite an output record that still owns undo state");
            hx::asm_disable(t, owned);

            uintptr_t allocation = t.alloc_exec(site, 0x1000);
            check(allocation != 0, "failed-release test allocates a cave");
            if (allocation) {
                // An unaligned address can round down and release successfully.
                // A null release base is deterministically refused by Target.
                owned.allocs = {{0, 0x1000, 0x1000}};
                std::string error;
                check(!hx::asm_disable(t, owned, &error) && owned.allocs.size() == 1 && !error.empty(),
                      "a refused release retains its allocation record");
                if (owned.allocs.size() == 1) {
                    owned.allocs[0].addr = allocation;
                    check(hx::asm_disable(t, owned, &error) && owned.allocs.empty(),
                          "allocation cleanup can be retried after correcting the release base");
                } else {
                    check(false, "allocation ownership was unexpectedly discarded");
                    t.free_exec(allocation);
                }
            }
            check(t.alloc_exec(UINTPTR_MAX, 1) == 0, "invalid near-allocation preferences cannot wrap");
            VirtualFree((void*)site, 0, MEM_RELEASE);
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
        applied.rtPid = t.pid();
        applied.rtSessionID = t.pin_session().identity();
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
        uintptr_t site = (uintptr_t)VirtualAlloc(nullptr, page * 2, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        uintptr_t cave = t.alloc_exec(site, page);
        check(site && cave, "restore-failure test allocates its scratch pages");
        if (site && cave) {
            hx::ActiveScript act;
            act.pid = t.pid();
            act.sessionID = t.pin_session().identity();
            act.allocs = { {cave, page, page} };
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
            if (!act.allocs.empty()) hx::asm_disable(t, act);
        } else if (cave) t.free_exec(cave);
        if (site) VirtualFree((void*)site, 0, MEM_RELEASE);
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

    // Scanner launch validation must precede worker joins and UI publication.
    {
        auto fixture = std::make_unique<App>();
        App& ui = *fixture;
        ui.target.first_scan_unknown(hx::ScanType::I64, false); // detached: metadata only, no process scan
        ui.scanType = 4;
        ui.scanCompare = 3;
        copy_ui_text(ui.scanValue, "19");
        ui.scanStatus = "kept scan status";
        ui.scanPage = 7;
        ui.scanCancel = true;
        ui.scanProgress = 0.375f;
        ui.hasScanned = true;
        ui.wizStep = 1;
        ui.scanThread = std::thread([] {});
        const auto worker = ui.scanThread.get_id();
        auto unchanged_scan = [&] {
            return !ui.scanning.load() && ui.scanThread.joinable() && ui.scanThread.get_id() == worker &&
                   ui.scanType == 4 && ui.scanCompare == 3 && std::string(ui.scanValue) == "19" &&
                   ui.scanStatus == "kept scan status" && ui.scanPage == 7 && ui.scanCancel.load() &&
                   ui.scanProgress.load() == 0.375f && ui.hasScanned && ui.wizStep == 1 &&
                   ui.target.scan_type() == hx::ScanType::I64 && ui.target.result_count() == 0;
        };
        for (const char* input : {"", "12junk", "1.5", "9007199254740993.0", "9223372036854775808",
                                  "-9223372036854775809", "0x8000000000000000"}) {
            bool started = start_first_scan(ui, false, 3, input);
            if (started && ui.scanThread.joinable()) ui.scanThread.join();
            check(!started && unchanged_scan(),
                  "Scanner/wizard invalid First Scan input leaves type, text, worker, page and cancel state unchanged");
            started = start_next_scan(ui, 0, input);
            if (started && ui.scanThread.joinable()) ui.scanThread.join();
            check(!started && unchanged_scan(),
                  "Scanner/wizard invalid Exact Next Scan uses recorded int64 type, not the changed float selector");
        }
        const std::string oversized = std::string(80, '0') + "1";
        bool first = start_first_scan(ui, false, 3, oversized.c_str());
        if (first && ui.scanThread.joinable()) ui.scanThread.join();
        bool next = start_next_scan(ui, 0, oversized.c_str());
        if (next && ui.scanThread.joinable()) ui.scanThread.join();
        check(!first && !next && unchanged_scan(), "Scanner refuses oversized input before any UI field truncation or worker reset");
        SYSTEM_INFO native{};
        GetSystemInfo(&native);
        const size_t page = native.dwPageSize;
        auto release = [](void* memory) noexcept { VirtualFree(memory, 0, MEM_RELEASE); };
        std::unique_ptr<void, decltype(release)> guarded(
            page >= sizeof(ui.scanValue) ? VirtualAlloc(nullptr, page * 2, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) : nullptr,
            release);
        check(guarded != nullptr, "Scanner unterminated-input fixture owns two native pages");
        if (guarded) {
            DWORD old = 0;
            bool protectedTail = VirtualProtect((uint8_t*)guarded.get() + page, page, PAGE_NOACCESS, &old) != FALSE;
            check(protectedTail, "Scanner input boundary is followed by an inaccessible native page");
            if (protectedTail) {
                char* token = (char*)guarded.get() + page - sizeof(ui.scanValue);
                memset(token, '7', sizeof(ui.scanValue));
                check(!start_first_scan(ui, false, 3, token) && !start_next_scan(ui, 0, token) && unchanged_scan(),
                      "Scanner unterminated First/Next input is bounded before parsing, joining or state mutation");
            }
        }
        check(!start_first_scan(ui, true, 99) && !start_next_scan(ui, 99) && unchanged_scan(),
              "Scanner invalid type/comparison indices are refused before publishing launch state");
        if (ui.scanThread.joinable()) ui.scanThread.join();
        for (int compare : {1, 2, 3, 4}) {
            bool started = start_next_scan(ui, compare, "ignored malformed value");
            if (ui.scanThread.joinable()) ui.scanThread.join();
            check(started && !ui.scanning.load() && ui.scanCompare == compare && std::string(ui.scanValue) == "19",
                  "Scanner Changed/Unchanged/Increased/Decreased do not parse the unused exact-value field");
        }
        bool started = start_first_scan(ui, true, 3, "ignored malformed value");
        if (ui.scanThread.joinable()) ui.scanThread.join();
        check(started && !ui.scanning.load() && ui.scanType == 3 && std::string(ui.scanValue) == "19" && ui.hasScanned,
              "Scanner Unknown First Scan does not require or publish an exact-value token");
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

            bool okPtr = !tmp.structFields.empty() && valid_field_type(tmp.structFields[0].type) && tmp.structFields[0].offset == 0 &&
                         strcmp(kFieldTypes[tmp.structFields[0].type].name, "pointer") == 0;
            check(okPtr, "struct analyze: a real pointer is typed as pointer");

            bool okFloat = false, okInt = false;
            for (const auto& f : tmp.structFields) {
                if (!valid_field_type(f.type)) continue;
                if (f.offset == 8) okFloat = strcmp(kFieldTypes[f.type].name, "float") == 0;
                if (f.offset == 12) okInt = strcmp(kFieldTypes[f.type].name, "int32") == 0;
            }
            check(okFloat, "struct analyze: a float is typed as float");
            check(okInt, "struct analyze: a small integer stays int32");

            // live value read-back through the field formatter
            size_t fi = tmp.structFields.size();
            for (size_t k = 0; k < tmp.structFields.size(); ++k)
                if (tmp.structFields[k].offset == 8) fi = k;
            std::string shown = fi < tmp.structFields.size()
                ? struct_field_text(tmp, (uintptr_t)&obj, 8, tmp.structFields[fi].type) : "??";
            check(shown.rfind("1.5", 0) == 0, "struct field formatter reads the live float");

            // write-back
            struct_write_field(tmp, (uintptr_t)&obj, 12, field_type_by_name("int32"), "777");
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
                      valid_field_type(back2.structFields[0].type) &&
                      strcmp(kFieldTypes[back2.structFields[0].type].name, "float") == 0 &&
                      strcmp(back2.structFields[0].name, "health") == 0,
                  "struct layout round-trips offset, type name and field name");
            check(back2.structClass == "Player", "struct layout round-trips the class name");
        }
        DeleteFileA(path.c_str());
    }

    // App-specific input regressions reuse one heap fixture, not another huge App stack frame.
    {
        auto fixture = std::make_unique<App>();
        App& ui = *fixture;
        std::string error;
        bool attached = ui.target.attach(GetCurrentProcessId(), error);
        check(attached, "UI input fixture attaches to self");
        check(process_name_equal("\xC3\x89" "APP.EXE", "\xC3\xA9" "app.exe") &&
              !process_name_equal(std::string("\xC3", 1), "valid.exe"),
              "trainer target comparison preserves Windows Unicode case folding and refuses malformed UTF-8");
        alignas(8) uint8_t storage[96] = {};
        uintptr_t base = (uintptr_t)storage;

        auto same_chains = [](const std::vector<hx::PtrChain>& a, const std::vector<hx::PtrChain>& b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (a[i].module != b[i].module || a[i].module_offset != b[i].module_offset || a[i].offsets != b[i].offsets) return false;
            return true;
        };
        auto same_fields = [](const std::vector<StructField>& a, const std::vector<StructField>& b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (a[i].offset != b[i].offset || a[i].type != b[i].type || memcmp(a[i].name, b[i].name, sizeof(a[i].name))) return false;
            return true;
        };

        hx::PtrChain kept;
        kept.module = L"kept.dll";
        kept.module_offset = 0x20;
        kept.offsets = {-0x10};
        ui.ptrChains = {kept};
        ui.ptrResolved = {0x123456};
        ui.ptrScanTarget = 0x34567;
        copy_ui_text(ui.ptrAddr, "00034567");
        ui.ptrStatus = "kept cache status";
        StructField keptField;
        keptField.offset = 4;
        keptField.type = field_type_by_name("int32");
        copy_ui_text(keptField.name, "kept field");
        ui.structFields = {keptField};
        ui.structClass = "KeptClass";
        ui.structStatus = "kept layout status";
        ui.structEdit = 0;
        ui.structEditBase = base;
        ui.structEditAddr = base + 4;
        ui.structEditOffset = 4;
        ui.structEditType = keptField.type;
        ui.structEditPid = ui.target.pid();
        copy_ui_text(ui.structEditBuf, "kept editor text");
        ui.editAddr = base + 16;
        ui.editType = hx::ScanType::I64;
        ui.editPid = ui.target.pid();
        copy_ui_text(ui.editBuf, "kept scalar text");
        auto unchanged_inputs = [&] {
            return same_chains(ui.ptrChains, std::vector<hx::PtrChain>{kept}) &&
                ui.ptrResolved == std::vector<uintptr_t>{0x123456} && ui.ptrScanTarget == 0x34567 &&
                std::string(ui.ptrAddr) == "00034567" && ui.ptrStatus == "kept cache status" &&
                same_fields(ui.structFields, std::vector<StructField>{keptField}) && ui.structClass == "KeptClass" &&
                ui.structStatus == "kept layout status" && ui.structEdit == 0 && ui.structEditBase == base &&
                ui.structEditAddr == base + 4 && ui.structEditOffset == 4 && ui.structEditType == keptField.type &&
                ui.structEditPid == ui.target.pid() && std::string(ui.structEditBuf) == "kept editor text" &&
                ui.editAddr == base + 16 && ui.editType == hx::ScanType::I64 && ui.editPid == ui.target.pid() &&
                std::string(ui.editBuf) == "kept scalar text";
        };

        const std::string mapPrefix = "HEXPTR1\n#TARGET=ABCDEF\nnew.dll|10|8\n";
        std::vector<std::string> badMaps = {
            "", "\n# comment\n", "#TARGET=123\n", "HEXPTR2\nnew.dll|0|0\n",
            mapPrefix + "broken row\n", mapPrefix + "m.dll|GG|0\n", mapPrefix + "m.dll|-1|0\n",
            mapPrefix + "m.dll|10000000000000000|0\n", mapPrefix + "m.dll|0|\n",
            mapPrefix + "m.dll|0|8,,4\n", mapPrefix + "m.dll|0|,4\n", mapPrefix + "m.dll|0|4,\n",
            mapPrefix + "m.dll|0|-40\n", mapPrefix + "m.dll|0|10000000000000000\n",
            mapPrefix + "m.dll|0|8trailing\n", mapPrefix + "m.dll|0|0|extra\n",
            mapPrefix + "|0|0\n", mapPrefix + "a|b.dll|0|0\n",
            mapPrefix + std::string("\xC3", 1) + "|0|0\n",
            mapPrefix + std::string("\xED\xA0\x80", 3) + "|0|0\n",
            mapPrefix + std::string(kMaxPtrModuleBytes + 1, 'm') + "|0|0\n",
            mapPrefix + "#TARGET=123trailing\n", mapPrefix + "#TARGET=10000000000000000\n",
            mapPrefix + "HEXPTR1\n", mapPrefix + std::string(1, '\0') + "hidden suffix\n",
            mapPrefix + "#" + std::string(kMaxMapRowBytes, 'x') + "\n"
        };
        for (size_t i = 0; i < badMaps.size(); ++i) {
            PtrMapText parsed;
            parsed.chains = {kept}; parsed.target = 0x34567; parsed.hasTarget = true;
            error.clear();
            bool refused = !parse_ptrmap_text(badMaps[i], parsed, &error);
            check(refused && !error.empty() && same_chains(parsed.chains, std::vector<hx::PtrChain>{kept}) &&
                  parsed.hasTarget && parsed.target == 0x34567, "ptrmap pure parse refuses malformed input without publishing (" + std::to_string(i) + ")");
            check(!load_ptrmap_text(ui, badMaps[i], &error) && unchanged_inputs(),
                  "ptrmap failed load keeps map/cache/target/layout/edit context (" + std::to_string(i) + ")");
        }
        PtrMapText bits;
        bool bitsOk = parse_ptrmap_text("m.dll|0|8000000000000000,FFFFFFFFFFFFFFFF,7FFFFFFFFFFFFFFF", bits);
        check(bitsOk && bits.chains.size() == 1 && bits.chains[0].offsets == std::vector<int64_t>{INT64_MIN, -1, INT64_MAX},
              "ptrmap decodes signed hop minima/maxima as exact two's-complement bits");
        std::string sixteen = "m.dll|0|0";
        for (int i = 1; i < 16; ++i) sixteen += ",0";
        PtrMapText hops;
        check(parse_ptrmap_text(sixteen, hops) && hops.chains.size() == 1 && hops.chains[0].offsets.size() == 16,
              "ptrmap accepts exactly sixteen nonempty hexadecimal hops");
        check(!parse_ptrmap_text(sixteen + ",0", hops) && hops.chains.size() == 1 && hops.chains[0].offsets.size() == 16,
              "ptrmap rejects a seventeenth hop without replacing the old parse output");
        std::string moduleBoundary = std::string(kMaxPtrModuleBytes - 3, 'm') + "\xE2\x82\xAC";
        PtrMapText module;
        check(parse_ptrmap_text(moduleBoundary + "|0|0", module) && module.chains.size() == 1 &&
              w2u(module.chains[0].module) == moduleBoundary, "ptrmap accepts 4096 complete UTF-8 module bytes without truncation");
        PtrMapText empty;
        check(parse_ptrmap_text("HEXPTR1\r\n", empty) && empty.chains.empty() && !empty.hasTarget,
              "ptrmap header-only is a valid explicit empty map");
        check(parse_ptrmap_text("#" + std::string(kMaxMapRowBytes - 1, 'x') + "\nHEXPTR1", empty),
              "ptrmap accepts the exact 8192-byte physical row without fgets splitting");
        check(kMaxPtrMapText >= (128u << 20) && kMaxPtrMapRows >= 100000,
              "ptrmap budgets support the current 50000-result scan UI");
        {
            std::string rows = "HEXPTR1\n#TARGET=10\n";
            for (size_t i = 0; i < kMaxPtrMapRows; ++i) rows += "m.dll|0|0\n";
            PtrMapText many;
            check(parse_ptrmap_text(rows, many) && many.chains.size() == kMaxPtrMapRows,
                  "ptrmap accepts the full 100000-row budget with header and target metadata");
            check(!parse_ptrmap_text(rows + "m.dll|0|0\n", many) && many.chains.size() == kMaxPtrMapRows,
                  "ptrmap rejects row budget plus one transactionally");
        }
        std::string savedText = "unchanged serialization";
        hx::PtrChain invalidChain = kept;
        invalidChain.offsets.clear();
        check(!serialize_ptrmap_text({invalidChain}, 0, savedText, &error) && savedText == "unchanged serialization",
              "ptrmap serialization refuses empty hops before saving");
        invalidChain = kept; invalidChain.module.assign(1, (wchar_t)0xD800);
        check(!serialize_ptrmap_text({invalidChain}, 0, savedText, &error) && savedText == "unchanged serialization",
              "ptrmap serialization refuses incomplete UTF-16 rather than replacing module bytes");
        check(serialize_ptrmap_text(bits.chains, 0x10, savedText, &error) &&
              savedText.find("8000000000000000,FFFFFFFFFFFFFFFF,7FFFFFFFFFFFFFFF") != std::string::npos,
              "ptrmap serialization preserves two's-complement minima and negative hops");

        const std::string layoutPrefix = "HEXSTRUCT1\n#CLASS=NewClass\n8|float|new field\n";
        std::vector<std::string> badLayouts = {
            "", "\n# comment\n", "#CLASS=MetadataOnly\n", "HEXSTRUCT2\n0|int32|x\n",
            layoutPrefix + "broken row\n", layoutPrefix + "GG|int32|x\n", layoutPrefix + "-1|int32|x\n",
            layoutPrefix + "80000000|int32|x\n", layoutPrefix + "10000000000000000|int32|x\n",
            layoutPrefix + "|int32|x\n", layoutPrefix + "0||x\n", layoutPrefix + "0|integer32|x\n",
            layoutPrefix + "0|2|x\n", layoutPrefix + "0|float|" + std::string(48, 'n') + "\n",
            layoutPrefix + "#CLASS=" + std::string(kMaxStructClassBytes + 1, 'c') + "\n",
            layoutPrefix + "HEXSTRUCT1\n", layoutPrefix + std::string(1, '\0') + "hidden suffix\n"
        };
        for (size_t i = 0; i < badLayouts.size(); ++i) {
            StructLayoutText parsed;
            parsed.fields = {keptField}; parsed.className = "KeptClass";
            error.clear();
            check(!parse_struct_layout_text(badLayouts[i], parsed, &error) && !error.empty() &&
                  same_fields(parsed.fields, std::vector<StructField>{keptField}) && parsed.className == "KeptClass",
                  "hxs pure parse refuses malformed input without publishing (" + std::to_string(i) + ")");
            check(!load_struct_layout_text(ui, badLayouts[i], &error) && unchanged_inputs(),
                  "hxs failed load keeps layout/class/cache/target/edit context (" + std::to_string(i) + ")");
        }
        StructLayoutText legacy;
        check(parse_struct_layout_text("20|FlOaT| name|with|bars \n20|int32|\n0|uint8", legacy) && legacy.fields.size() == 3 &&
              legacy.fields[0].type == field_type_by_name("float") && std::string(legacy.fields[0].name) == " name|with|bars " &&
              legacy.fields[0].offset == 0x20 && legacy.fields[1].offset == 0x20 && legacy.fields[2].offset == 0 &&
              !legacy.fields[1].name[0], "hxs legacy rows preserve case-insensitive named types, name remainder, order and overlap");
        StructLayoutText nameBoundary;
        check(parse_struct_layout_text("7FFFFFFF|int32|" + std::string(47, 'n'), nameBoundary) && nameBoundary.fields.size() == 1 &&
              nameBoundary.fields[0].offset == INT_MAX && std::string(nameBoundary.fields[0].name).size() == 47,
              "hxs accepts exact INT_MAX offsets and 47-byte field names");
        StructLayoutText classBoundary;
        check(parse_struct_layout_text("HEXSTRUCT1\n#CLASS=" + std::string(kMaxStructClassBytes, 'c'), classBoundary) &&
              classBoundary.className.size() == kMaxStructClassBytes, "hxs accepts the exact 4096-byte class boundary");
        check(parse_struct_layout_text("HEXSTRUCT1\r\n", legacy) && legacy.fields.empty() && legacy.className.empty(),
              "hxs header-only is a valid explicit empty layout");
        {
            std::string rows = "HEXSTRUCT1\n#CLASS=Budget\n";
            for (size_t i = 0; i < kMaxStructFields; ++i) rows += "0|int32|\n";
            StructLayoutText many;
            check(parse_struct_layout_text(rows, many) && many.fields.size() == kMaxStructFields,
                  "hxs accepts the exact 16384-field budget");
            check(!parse_struct_layout_text(rows + "0|int32|\n", many) && many.fields.size() == kMaxStructFields,
                  "hxs rejects field budget plus one transactionally");
            check(!parse_struct_layout_text(std::string(kMaxStructText + 1, 'x'), many) && many.fields.size() == kMaxStructFields,
                  "hxs rejects text budget plus one before interpreting any prefix");
        }
        savedText = "unchanged serialization";
        StructField invalidField = keptField;
        invalidField.type = kFieldTypeCount;
        check(!serialize_struct_layout_text({invalidField}, "Class", savedText, &error) && savedText == "unchanged serialization",
              "hxs serialization guards invalid type indices before lookup");
        invalidField = keptField; invalidField.offset = -1;
        check(!serialize_struct_layout_text({invalidField}, "Class", savedText, &error) && savedText == "unchanged serialization",
              "hxs serialization rejects negative offsets");
        invalidField = keptField; memset(invalidField.name, 'n', sizeof(invalidField.name));
        check(!serialize_struct_layout_text({invalidField}, "Class", savedText, &error) && savedText == "unchanged serialization",
              "hxs serialization rejects unterminated names without reading beyond the destination");
        check(load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|counter") && ui.structEdit == -1 && !ui.structEditBuf[0],
              "successful hxs load cancels a previous value edit and clears its buffer");
        check(load_ptrmap_text(ui, "new.dll|0|0") && ui.ptrChains.size() == 1 && ui.ptrResolved.size() == 1 &&
              ui.ptrResolved[0] == 0 && ui.ptrScanTarget == 0x34567 && std::string(ui.ptrAddr) == "00034567",
              "successful legacy ptrmap load stages a fresh cache but preserves an absent target and its edit text");
        check(load_ptrmap_text(ui, "HEXPTR1\n#TARGET=10\n#TARGET=20\n") && ui.ptrChains.empty() && ui.ptrResolved.empty() &&
              ui.ptrScanTarget == 0x20 && std::string(ui.ptrAddr) == "20", "ptrmap explicit empty loads stage optional metadata with legacy last-wins semantics");
        PtrMapText commaModule;
        std::string commaText;
        check(parse_ptrmap_text("mod,one.dll|0|0", commaModule, &error) && commaModule.chains.size() == 1 &&
              commaModule.chains[0].module == L"mod,one.dll", "ptrmap module names may contain commas outside the hop field");
        PtrMapText commaRoundtrip;
        check(serialize_ptrmap_text(commaModule.chains, 0, commaText, &error) &&
              parse_ptrmap_text(commaText, commaRoundtrip, &error) && commaRoundtrip.chains.size() == 1 &&
              commaRoundtrip.chains[0].module == L"mod,one.dll", "ptrmap comma-containing modules serialize without a format regression");

        std::string editorBoundary(65535, 'x'), editorName(63, 'n');
        check(import_aa_editor(ui, editorBoundary, editorName, &error) && std::string(ui.aaCode) == editorBoundary &&
              std::string(ui.aaName) == editorName, "AA editor imports the exact 65535-byte source and 63-byte name boundaries");
        auto editor_unchanged = [&] { return std::string(ui.aaCode) == editorBoundary && std::string(ui.aaName) == editorName; };
        check(!import_aa_editor(ui, editorBoundary + 'x', "new name", &error) && editor_unchanged(),
              "AA editor refuses 65536 source bytes without truncating or changing the old name");
        check(!import_aa_editor(ui, std::string("prefix\0suffix", 13), "new name", &error) && editor_unchanged(),
              "AA editor refuses an embedded NUL and preserves both old destinations");
        check(!import_aa_editor(ui, "new source", std::string(64, 'n'), &error) && editor_unchanged(),
              "AA editor refuses a 64-byte name before publishing the source");
        check(!import_aa_editor(ui, "new source", std::string("ok\0hidden", 9), &error) && editor_unchanged(),
              "AA editor refuses a NUL-containing name before publishing the source");
        check(import_aa_editor(ui, std::string_view(ui.aaCode), std::string_view(ui.aaName), &error) && editor_unchanged(),
              "AA editor safely stages imports that alias its current source and name");
        hx::Cheat script;
        script.kind = 2;
        script.script = "owned original source";
        script.rtApplied = true;
        script.rtAddr = 0x10000;
        script.rtScript.name = "owned script";
        script.rtScript.restore = {{0x10000, {0x90}}};
        script.rtScript.allocs = {{0x20000, 256, 4096}};
        check(!replace_cheat_source(script, "replacement source", &error) && !error.empty() && script.rtApplied &&
              script.script == "owned original source" && script.rtAddr == 0x10000 && script.rtScript.name == "owned script" &&
               script.rtScript.restore.size() == 1 && script.rtScript.restore[0].first == 0x10000 &&
              script.rtScript.allocs.size() == 1 && script.rtScript.allocs[0].addr == 0x20000,
              "active script source replacement refuses without losing source or runtime ownership");
        script.rtApplied = false;
        script.rtRecoveryPending = true;
        check(!replace_cheat_source(script, "replacement source", &error) && script.rtRecoveryPending &&
              script.rtScript.restore.size() == 1 && script.rtScript.allocs.size() == 1,
              "recovery-pending script source cannot be replaced merely because rtApplied is false");
        script.rtRecoveryPending = false;
        check(!replace_cheat_source(script, "replacement source", &error) && hx::code_cheat_owns_memory(script),
              "source replacement cannot hide owned originals or allocations by clearing UI flags");
        script.rtScript = hx::ActiveScript{}; // synthetic fixture records never referenced target memory
        std::string sharedBoundary(hx::kMaxAsmSource, 's');
        check(replace_cheat_source(script, sharedBoundary, &error) && script.script == sharedBoundary && hx::kMaxAsmSource == (1u << 20),
              "inactive script replacement preserves the shared 1 MiB limit, not the editor's smaller limit");
        check(!import_aa_editor(ui, script.script, "large shared script", &error) && editor_unchanged() && script.script == sharedBoundary,
              "opening an oversized shared script refuses without truncating its source or the existing editor");
        check(!replace_cheat_source(script, sharedBoundary + 'x', &error) && script.script == sharedBoundary,
              "replacement source over the shared script budget remains unchanged");
        check(!replace_cheat_source(script, std::string("safe\0hidden", 11), &error) && script.script == sharedBoundary,
              "NUL-containing replacement source cannot discard an inactive cheat's full source");

        auto expect_value = [&](const char* name, std::string_view text, const void* expected, size_t size) {
            int type = field_type_by_name(name);
            bool sizeOk = valid_field_type(type) && (size_t)kFieldTypes[type].size == size && size <= 32;
            uint8_t parsed[32];
            memset(parsed, 0xA5, sizeof(parsed));
            bool prepared = parse_struct_value(type, text, parsed, &error);
            check(sizeOk && prepared && memcmp(parsed, expected, size) == 0 &&
                  std::all_of(parsed + size, parsed + sizeof(parsed), [](uint8_t b) { return b == 0; }),
                  std::string("Struct exact prepared bytes: ") + name + " = " + std::string(text));
            if (attached && sizeOk && prepared) {
                memset(storage, 0xA5, sizeof(storage));
                uint8_t after[96] = {};
                check(struct_write_field(ui, base, 16, type, text, &error) && ui.target.read(base, after, sizeof(after)) &&
                      memcmp(after + 16, expected, size) == 0 &&
                      std::all_of(after, after + 16, [](uint8_t b) { return b == 0xA5; }) &&
                      std::all_of(after + 16 + size, after + sizeof(after), [](uint8_t b) { return b == 0xA5; }),
                      std::string("Struct writes the full exact extent, with intact guard bytes: ") + name);
            }
        };
        int8_t i8 = INT8_MIN; int16_t i16 = INT16_MIN; int32_t i32 = INT32_MIN; int64_t i64 = INT64_MIN;
        expect_value("int8", "-128", &i8, sizeof(i8));
        expect_value("int16", "-32768", &i16, sizeof(i16));
        expect_value("int32", "-2147483648", &i32, sizeof(i32));
        expect_value("int64", "-9223372036854775808", &i64, sizeof(i64));
        i64 = INT64_MAX - 1;
        expect_value("int64", "9223372036854775806", &i64, sizeof(i64));
        uint8_t u8 = UINT8_MAX; uint16_t u16 = UINT16_MAX; uint32_t u32 = UINT32_MAX;
        expect_value("uint8", "255", &u8, sizeof(u8));
        expect_value("uint16", "65535", &u16, sizeof(u16));
        expect_value("uint32", "4294967295", &u32, sizeof(u32));
        expect_value("uint32", "0xFFFFFFFF", &u32, sizeof(u32));
        u16 = 16;
        expect_value("uint16", "00016", &u16, sizeof(u16));
        float f = 1.25f; double d = -2.5;
        expect_value("float", "1.25", &f, sizeof(f));
        expect_value("double", "-2.5", &d, sizeof(d));
        uint8_t boolean = 1;
        expect_value("bool", "TrUe", &boolean, sizeof(boolean));
        expect_value("bool", "1", &boolean, sizeof(boolean));
        boolean = 0;
        expect_value("bool", "FALSE", &boolean, sizeof(boolean));
        expect_value("bool", "0", &boolean, sizeof(boolean));
        uint64_t pointer = 0x10;
        expect_value("pointer", "0000000000000010", &pointer, sizeof(pointer));
        expect_value("pointer", "0x10", &pointer, sizeof(pointer));
        uint64_t hex = UINT64_MAX;
        expect_value("hex64", "FFFFFFFFFFFFFFFF", &hex, sizeof(hex));
        float vector[3] = {1.25f, -2.5f, 3.75f};
        expect_value("vec3", "1.25, -2.5, 3.75", vector, sizeof(vector));
        uint8_t stringBytes[32] = {};
        memcpy(stringBytes, "hello", 5);
        expect_value("string", "hello", stringBytes, sizeof(stringBytes));
        memset(stringBytes, 's', 31); stringBytes[31] = 0;
        expect_value("string", std::string(31, 's'), stringBytes, sizeof(stringBytes));
        memset(stringBytes, 0, sizeof(stringBytes));
        expect_value("string", "", stringBytes, sizeof(stringBytes));
        std::string spacedPayload = " \thello\t ";
        memcpy(stringBytes, spacedPayload.data(), spacedPayload.size());
        expect_value("string", spacedPayload, stringBytes, sizeof(stringBytes));

        struct BadValue { const char* name; std::string text; };
        const std::vector<BadValue> badValues = {
            {"int8", "128"}, {"int8", "-129"}, {"int16", "32768"}, {"int32", "2147483648"},
            {"int64", "9223372036854775808"}, {"int32", "12trailing"}, {"int64", std::string("1\0junk", 6)},
            {"uint8", "256"}, {"uint16", "65536"}, {"uint32", "4294967296"}, {"uint32", "-1"}, {"uint16", "FF"},
            {"bool", "2"}, {"bool", "-1"}, {"bool", "01"}, {"bool", "truejunk"}, {"bool", "yes"},
            {"pointer", "-1"}, {"pointer", "10000000000000000"}, {"pointer", "10 -> module.dll"}, {"hex64", "GG"},
            {"float", "nan"}, {"double", "inf"}, {"float", "1e999"}, {"float", "0x-1"},
            {"vec3", "1,2"}, {"vec3", "1,2,3,4"}, {"vec3", "1,2,3 trailing"}, {"vec3", "1,,3"},
            {"vec3", "1,2,nan"}, {"vec3", "1,2,inf"}, {"vec3", "1,2,1e50"}, {"vec3", "1 2 3"},
            {"string", std::string(32, 's')}, {"string", std::string("ab\0cd", 5)}
        };
        for (size_t i = 0; i < badValues.size(); ++i) {
            int type = field_type_by_name(badValues[i].name);
            uint8_t parsed[32]; memset(parsed, 0x6B, sizeof(parsed));
            error.clear();
            check(!parse_struct_value(type, badValues[i].text, parsed, &error) && !error.empty() &&
                  std::all_of(parsed, parsed + sizeof(parsed), [](uint8_t b) { return b == 0x6B; }),
                  "Struct invalid input leaves all prepared bytes unchanged (" + std::to_string(i) + ")");
            if (attached) {
                memset(storage, 0xA5, sizeof(storage));
                uint8_t after[96] = {};
                check(!struct_write_field(ui, base, 16, type, badValues[i].text, &error) &&
                      ui.target.read(base, after, sizeof(after)) &&
                      std::all_of(after, after + sizeof(after), [](uint8_t b) { return b == 0xA5; }),
                      "Struct invalid write leaves target bytes unchanged (" + std::to_string(i) + ")");
            }
        }
        uint8_t guarded[32]; memset(guarded, 0x6B, sizeof(guarded));
        check(!parse_struct_value(-1, "1", guarded) && !parse_struct_value(kFieldTypeCount, "1", guarded) &&
              std::all_of(guarded, guarded + sizeof(guarded), [](uint8_t b) { return b == 0x6B; }),
              "Struct value preparation guards both invalid type index bounds");
        uintptr_t span = 0x55;
        int intType = field_type_by_name("int32");
        check(!struct_field_span(base, -1, intType, span) && !struct_field_span(base, 0, -1, span) &&
              !struct_field_span(base, 0, kFieldTypeCount, span) && !struct_field_span(UINTPTR_MAX - 3, 0, intType, span) &&
              !struct_field_span(UINTPTR_MAX - 8, 16, intType, span) && span == 0x55,
              "Struct spans reject negative offsets, invalid types, extent overflow and address addition overflow");
        check(struct_field_span(UINTPTR_MAX - 4, 0, intType, span) && span == UINTPTR_MAX - 4,
              "Struct checked spans accept the exact one-past-end boundary");
        check(!read_struct_field(ui, base, -1, intType, guarded) &&
              !read_struct_field(ui, UINTPTR_MAX - 3, 0, intType, guarded) &&
              std::all_of(guarded, guarded + sizeof(guarded), [](uint8_t b) { return b == 0x6B; }),
              "Struct refused read spans leave the caller's buffer unchanged");
        check(!struct_write_field(ui, base, -1, intType, "1") &&
              !struct_write_field(ui, UINTPTR_MAX - 3, 0, intType, "1") &&
              !struct_write_field(ui, base, 0, kFieldTypeCount, "1"), "Struct invalid write spans and type indices are refused before IO");

        if (attached) {
            size_t successes = 0, failures = 0;
            memset(storage, 0xA5, sizeof(storage));
            std::vector<uintptr_t> addresses = {base + 16, 0, UINTPTR_MAX - 3};
            check(write_scalar_batch(ui.target, addresses, hx::ScanType::I64, "9223372036854775806", successes, failures, &error) &&
                  successes == 1 && failures == 2 && unpack_value<int64_t>(storage + 16) == INT64_MAX - 1,
                  "scalar bulk writes preserve exact text and report actual partial successes/failures");
            std::string before((const char*)storage, sizeof(storage));
            check(!write_scalar_batch(ui.target, addresses, hx::ScanType::I64, "12 trailing", successes, failures, &error) &&
                  !successes && !failures && memcmp(storage, before.data(), sizeof(storage)) == 0,
                  "scalar bulk parse failure occurs before any target write");
            open_scalar_edit(ui, base + 16, hx::ScanType::I64);
            ui.scanType = 4;
            check(ui.editType == hx::ScanType::I64 && ui.editAddr == base + 16 && std::string(ui.editBuf) == "9223372036854775806",
                  "scalar popup captures its original type/address and exact int64 text independently of scanType changes");
            copy_ui_text(ui.editBuf, "invalid");
            check(!write_scalar_edit(ui) && ui.wantEditPopup && std::string(ui.editBuf) == "invalid" &&
                  unpack_value<int64_t>(storage + 16) == INT64_MAX - 1, "scalar popup failed write preserves bytes and keeps the edit pending");
            copy_ui_text(ui.editBuf, "9223372036854775805");
            check(write_scalar_edit(ui) && !ui.editAddr && !ui.editBuf[0] && !ui.wantEditPopup &&
                  unpack_value<int64_t>(storage + 16) == INT64_MAX - 2, "scalar popup writes with the captured type, never a double intermediary");
            open_scalar_edit(ui, base + 16, hx::ScanType::I64);
            ui.editPid ^= 1;
            check(!write_scalar_edit(ui) && !ui.editAddr && !ui.editBuf[0] &&
                  unpack_value<int64_t>(storage + 16) == INT64_MAX - 2, "scalar popup stale target PID cannot write through a newly attached target");
        }

        if (attached) {
            auto editable_roundtrip = [&](const char* name, const void* value, size_t size) {
                int type = field_type_by_name(name);
                if (!valid_field_type(type) || size > 32) { check(false, "invalid editable round-trip fixture"); return; }
                memcpy(storage + 16, value, size);
                std::string text = struct_field_text(ui, base, 16, type, true);
                uint8_t parsed[32] = {};
                check(parse_struct_value(type, text, parsed, &error) && memcmp(parsed, value, size) == 0,
                      std::string("Struct raw editor text round-trips meaningful bits: ") + name);
            };
            uint32_t floatBits = 0x3F9E0652;
            uint64_t doubleBits = 0x3FF3C0CA428C59FBULL;
            uint32_t vectorBits[3] = {0x3F9E0652, 0xBF9E0652, 0x00800001};
            editable_roundtrip("float", &floatBits, sizeof(floatBits));
            editable_roundtrip("double", &doubleBits, sizeof(doubleBits));
            editable_roundtrip("vec3", vectorBits, sizeof(vectorBits));
            pointer = 0x10;
            memcpy(storage + 16, &pointer, sizeof(pointer));
            ui.modules = {{L"annotation.dll", 0x10, 0x100}};
            int pointerType = field_type_by_name("pointer");
            check(struct_field_text(ui, base, 16, pointerType).find(" -> ") != std::string::npos &&
                  struct_field_text(ui, base, 16, pointerType, true) == "0000000000000010",
                  "Struct pointer display retains annotations but the editable text is raw hexadecimal");
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n10|pointer|pointer") && begin_struct_edit(ui, 0, base) &&
                  std::string(ui.structEditBuf) == "0000000000000010",
                  "Struct pointer edit opening never copies display annotations");
            std::string payload(31, 'p');
            memset(storage + 16, 0, 32); memcpy(storage + 16, payload.data(), payload.size());
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n10|string|text") && begin_struct_edit(ui, 0, base) &&
                  std::string(ui.structEditBuf) == payload, "Struct string editor preserves all 31 payload bytes");

            check(load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|counter\n8|float|rate") && begin_struct_edit(ui, 0, base) &&
                  struct_edit_context_valid(ui, base) && ui.structEditAddr == base + 4 &&
                  ui.structEditType == field_type_by_name("uint32"), "Struct edits capture field address/type/base/target context");
            std::string before((const char*)storage, sizeof(storage));
            copy_ui_text(ui.structEditBuf, "4294967296");
            check(!commit_struct_edit(ui, base) && ui.structEdit == 0 && std::string(ui.structEditBuf) == "4294967296" &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0, "Struct parse failure preserves the open editor and target bytes");
            copy_ui_text(ui.structEditBuf, "4294967295");
            check(commit_struct_edit(ui, base) && ui.structEdit == -1 && !ui.structEditBuf[0] &&
                  unpack_value<uint32_t>(storage + 4) == UINT32_MAX, "successful Struct edit writes exact bytes then cancels and clears the editor");
            check(begin_struct_edit(ui, 0, base), "Struct stale-base fixture opens an edit");
            before.assign((const char*)storage, sizeof(storage));
            check(!commit_struct_edit(ui, base + 8) && ui.structEdit == -1 && !ui.structEditBuf[0] &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0, "Struct base change cancels a captured edit without writing a different address");
            check(begin_struct_edit(ui, 0, base), "Struct stale-target fixture opens an edit");
            ui.structEditPid ^= 1;
            check(!commit_struct_edit(ui, base) && ui.structEdit == -1 && !ui.structEditBuf[0] &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0, "Struct stale target PID cancels a captured edit without writing");
            check(begin_struct_edit(ui, 0, base), "Struct stale-type fixture opens an edit");
            if (!ui.structFields.empty()) ui.structFields[0].type = field_type_by_name("float");
            check(!struct_edit_context_valid(ui, base) && !commit_struct_edit(ui, base) && ui.structEdit == -1 &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0, "Struct type change cannot reinterpret previously entered text");
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|counter") && begin_struct_edit(ui, 0, base),
                  "Struct stale-offset fixture opens an edit");
            if (!ui.structFields.empty()) ui.structFields[0].offset = 8;
            check(!commit_struct_edit(ui, base) && ui.structEdit == -1 && !ui.structEditBuf[0] &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0, "Struct offset changes cannot redirect a previously captured edit");
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|counter") && begin_struct_edit(ui, 0, base) &&
                  load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|replacement") && ui.structEdit == -1 && !ui.structEditBuf[0],
                  "even an identical-address/type layout replacement cancels an old Struct edit");
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n0|int32|first\n4|uint32|second") && begin_struct_edit(ui, 1, base) &&
                  struct_remove_field(ui, 0) && ui.structFields.size() == 1 && ui.structEdit == -1 && !ui.structEditBuf[0],
                  "removing another Struct row cannot leave a shifted stale edit index");
            check(begin_struct_edit(ui, 0, base) && !struct_remove_field(ui, ui.structFields.size()) &&
                  struct_edit_context_valid(ui, base), "out-of-range Struct removal is guarded and leaves a valid edit intact");
            clear_struct_layout(ui);
            check(ui.structFields.empty() && ui.structEdit == -1 && !ui.structEditBuf[0] && !begin_struct_edit(ui, 0, base),
                  "Struct Clear cancels the edit and stale edit indices cannot index an empty layout");
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n0|pointer|owner") && begin_struct_edit(ui, 0, base),
                  "Struct Analyze fixture opens an edit");
            ui.structRows = 1;
            struct_analyze(ui, base);
            check(ui.structEdit == -1 && !ui.structEditBuf[0], "Struct Analyze cancels an old edit before replacing its layout");
            pointer = base + 64;
            memcpy(storage, &pointer, sizeof(pointer)); memset(storage + 64, 0, 8);
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n0|pointer|owner\n4|int32|overlap") && begin_struct_edit(ui, 0, base),
                  "Struct Follow fixture opens an edit on an overlapping interpretation");
            bool followed = follow_struct_field(ui, base, 0);
            if (!followed) struct_remove_field(ui, 1); // Matches the deferred UI action policy.
            check(followed && ui.structEdit == -1 && !ui.structEditBuf[0] && ui.structFields.size() == 2 &&
                  !ui.structBack.empty() && ui.structBack.back() == base && ui.structFields[0].offset == 0,
                  "Struct Follow cancels edits and never applies an old removal index to the replacement layout");
            check(!follow_struct_field(ui, base, ui.structFields.size()), "Struct Follow guards a stale field index");
            SYSTEM_INFO system{};
            GetSystemInfo(&system);
            size_t pageSize = system.dwPageSize;
            uintptr_t cell = (uintptr_t)VirtualAlloc(nullptr, pageSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            check(cell != 0, "Struct IO-failure fixture allocates a scratch page");
            if (cell) {
                bool opened = load_struct_layout_text(ui, "HEXSTRUCT1\n0|int32|cell") && begin_struct_edit(ui, 0, cell);
                check(opened, "Struct IO-failure fixture opens a captured editor");
                copy_ui_text(ui.structEditBuf, "17");
                bool decommitted = VirtualFree((void*)cell, pageSize, MEM_DECOMMIT) != FALSE;
                check(decommitted, "Struct IO-failure fixture decommits its scratch page");
                if (opened && decommitted) {
                    uint8_t bytes[32]; memset(bytes, 0x6B, sizeof(bytes));
                    check(!read_struct_field(ui, cell, 0, intType, bytes) &&
                          std::all_of(bytes, bytes + sizeof(bytes), [](uint8_t b) { return b == 0x6B; }),
                          "Struct failed complete read never publishes a partial buffer");
                    check(!commit_struct_edit(ui, cell) && ui.structEdit == 0 && std::string(ui.structEditBuf) == "17",
                          "Struct IO write failure reports refusal and leaves the captured editor open for retry");
                    bool recommitted = VirtualAlloc((void*)cell, pageSize, MEM_COMMIT, PAGE_READWRITE) != nullptr;
                    check(recommitted, "Struct IO-failure fixture recommits its scratch page");
                    if (recommitted) {
                        int32_t value = 0;
                        check(commit_struct_edit(ui, cell) && ui.structEdit == -1 && !ui.structEditBuf[0] &&
                              ui.target.read(cell, &value, sizeof(value)) && value == 17,
                              "Struct retained editor can retry the same complete value after an IO failure");
                    }
                }
                cancel_struct_edit(ui);
                check(VirtualFree((void*)cell, 0, MEM_RELEASE) != FALSE, "Struct IO-failure fixture releases its scratch reservation");
            }
        }

        StructField last;
        last.type = intType; last.offset = INT_MAX;
        ui.structFields = {last};
        check(!struct_add_field(ui) && same_fields(ui.structFields, std::vector<StructField>{last}),
              "Struct +field refuses signed offset plus type-size overflow");
        last.offset = INT_MAX - 4; ui.structFields = {last};
        check(struct_add_field(ui) && ui.structFields.size() == 2 && ui.structFields.back().offset == INT_MAX &&
              !struct_add_field(ui) && ui.structFields.size() == 2, "Struct +field checks the exact signed offset boundary on every append");
        last.offset = -1; ui.structFields = {last};
        check(!struct_add_field(ui) && ui.structFields.size() == 1, "Struct +field refuses a negative predecessor offset");
        last.offset = 0; last.type = kFieldTypeCount; ui.structFields = {last};
        check(!struct_add_field(ui) && ui.structFields.size() == 1, "Struct +field checks an invalid predecessor type before indexing");
        for (int i = 0; i < 6; ++i) {
            int mapped = -1;
            check(struct_trainer_type(field_type_by_name(hx::scan_type_name(i)), mapped, &error) && mapped == i,
                  std::string("Struct Trainer mapping is exact for ") + hx::scan_type_name(i));
        }
        for (const char* name : {"uint8", "uint16", "uint32", "bool", "pointer", "hex64", "vec3", "string"}) {
            int mapped = 99;
            error.clear();
            check(!struct_trainer_type(field_type_by_name(name), mapped, &error) && mapped == 99 && !error.empty(),
                  std::string("unsupported Struct Trainer conversion refuses without an int32 fallback: ") + name);
        }
        int mapped = 99;
        check(!struct_trainer_type(-1, mapped, &error) && !struct_trainer_type(kFieldTypeCount, mapped, &error) && mapped == 99,
              "Struct Trainer conversion guards invalid type indices");

        ui.cheats = {hx::Cheat{}};
        if (!ui.cheats.empty()) copy_ui_text(ui.cheats[0].label, "kept cheat");
        copy_ui_text(ui.trainerTitle, "kept title"); copy_ui_text(ui.trainerGithub, "kept github");
        copy_ui_text(ui.trainerDiscord, "kept discord"); copy_ui_text(ui.trainerAuthor, "kept author");
        copy_ui_text(ui.trainerVersion, "kept version"); ui.attachedName = attached ? "loaded.exe" : ""; ui.hotkeysDirty = false;
        hx::TrainerDoc incoming;
        incoming.title = "incoming title"; incoming.github = "incoming github"; incoming.discord = "incoming discord";
        incoming.author = "incoming author"; incoming.version = "2.0"; incoming.target = "loaded.exe";
        hx::Cheat incomingCheat;
        copy_ui_text(incomingCheat.label, "incoming cheat"); incoming.cheats = {incomingCheat};
        auto trainer_unchanged = [&] {
            return ui.cheats.size() == 1 && std::string(ui.cheats[0].label) == "kept cheat" &&
                std::string(ui.trainerTitle) == "kept title" && std::string(ui.trainerGithub) == "kept github" &&
                std::string(ui.trainerDiscord) == "kept discord" && std::string(ui.trainerAuthor) == "kept author" &&
                std::string(ui.trainerVersion) == "kept version" && ui.attachedName == (attached ? "loaded.exe" : "") &&
                ui.trainerTarget.empty() && !ui.hotkeysDirty;
        };
        struct UiMetadata { std::string hx::TrainerDoc::* member; size_t capacity; const char* name; };
        const UiMetadata destinations[] = {
            {&hx::TrainerDoc::title, sizeof(ui.trainerTitle), "title"}, {&hx::TrainerDoc::github, sizeof(ui.trainerGithub), "github"},
            {&hx::TrainerDoc::discord, sizeof(ui.trainerDiscord), "discord"}, {&hx::TrainerDoc::author, sizeof(ui.trainerAuthor), "author"},
            {&hx::TrainerDoc::version, sizeof(ui.trainerVersion), "version"}
        };
        for (const auto& destination : destinations) {
            hx::TrainerDoc oversized = incoming;
            oversized.*(destination.member) = std::string(destination.capacity, 'x');
            std::string text = hx::serialize_trainer(oversized);
            check(!text.empty() && !load_trainer_text(ui, text, &error) && trainer_unchanged(),
                  std::string("trainer UI validates all metadata before publishing a table: oversized ") + destination.name);
        }
        std::string malformedTrainer = hx::serialize_trainer(incoming) + "malformed trailing row\n";
        check(!load_trainer_text(ui, malformedTrainer, &error) && trainer_unchanged(),
              "trainer UI malformed suffix leaves cheats, metadata, target and hotkey state unchanged");
        for (const auto& destination : destinations) incoming.*(destination.member) = std::string(destination.capacity - 1, 'x');
        std::string incomingText = hx::serialize_trainer(incoming);
        check(!incomingText.empty() && load_trainer_text(ui, incomingText, &error) && ui.cheats.size() == 1 &&
              std::string(ui.cheats[0].label) == "incoming cheat" && std::string(ui.trainerTitle).size() == 63 &&
              std::string(ui.trainerGithub).size() == 159 && std::string(ui.trainerDiscord).size() == 159 &&
              std::string(ui.trainerAuthor).size() == 63 && std::string(ui.trainerVersion).size() == 23 &&
              ui.trainerTarget == "loaded.exe" && ui.attachedName == (attached ? "loaded.exe" : "") && ui.hotkeysDirty,
              "trainer UI publishes exact destination-size boundaries without truncating metadata");
        if (attached) {
            hx::TrainerDoc wrongTarget = incoming;
            wrongTarget.target = "other.exe";
            if (!wrongTarget.cheats.empty()) {
                wrongTarget.cheats[0].addr = base + 4;
                wrongTarget.cheats[0].freeze = true;
                copy_ui_text(wrongTarget.cheats[0].value, "777");
            }
            std::string before((const char*)storage, sizeof(storage));
            check(!load_trainer_text(ui, hx::serialize_trainer(wrongTarget), &error) && ui.cheats.size() == 1 &&
                  !ui.cheats[0].freeze && ui.attachedName == "loaded.exe" && memcmp(storage, before.data(), sizeof(storage)) == 0 &&
                  error.find("does not match") != std::string::npos, "trainer UI refuses an explicitly mismatched target before publishing persisted freezes");
            hx::TrainerDoc matchingCase = incoming;
            matchingCase.target = "LOADED.EXE";
            check(load_trainer_text(ui, hx::serialize_trainer(matchingCase), &error) && ui.attachedName == "loaded.exe",
                  "trainer target checks remain case-insensitive without retargeting an attached process");
        }
        if (!ui.cheats.empty()) {
            ui.cheats[0].kind = 2; ui.cheats[0].script = "armed source"; ui.cheats[0].rtApplied = true;
            ui.cheats[0].rtScript.restore = {{0x10000, {0x90}}};
        }
        check(!load_trainer_text(ui, incomingText, &error) && ui.cheats.size() == 1 && ui.cheats[0].rtApplied &&
              ui.cheats[0].script == "armed source" && ui.cheats[0].rtScript.restore.size() == 1 &&
              error.find("disable active") != std::string::npos, "trainer UI refuses active table replacement and preserves runtime ownership");

        std::wstring savePath = exe_dir() + L"hexforge-selftest-ui-save.hexforge";
        const std::string sentinel = "existing destination bytes\n";
        bool seeded = hx::save_file(savePath, sentinel, &error);
        check(seeded, "UI save-refusal fixture creates an existing destination");
        if (seeded) {
            copy_ui_text(ui.trainerFile, "hexforge-selftest-ui-save.hexforge");
            ui.cheats = {hx::Cheat{}};
            if (!ui.cheats.empty()) ui.cheats[0].type = 6;
            save_trainer(ui);
            std::string bytes;
            check(hx::read_file(savePath, 128, bytes, &error) && bytes == sentinel,
                  "trainer save refuses empty invalid serialization without replacing an existing destination");
            ui.structFields = {invalidField};
            check(!save_struct_layout(ui, w2u(savePath)) && hx::read_file(savePath, 128, bytes, &error) && bytes == sentinel,
                  "hxs save refuses an unterminated generated name without truncating or replacing the destination");
            invalidChain = kept; invalidChain.offsets.clear(); ui.ptrChains = {invalidChain};
            check(!save_ptrmap(ui, w2u(savePath)) && hx::read_file(savePath, 128, bytes, &error) && bytes == sentinel,
                  "ptrmap save refuses invalid generated data before atomically replacing any destination");
            ui.ptrChains = {kept}; ui.ptrResolved = {0x55}; ui.ptrScanTarget = 0x77;
            copy_ui_text(ui.ptrAddr, "00077"); ui.ptrStatus = "IO preserved cache";
            load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|io field");
            if (attached) begin_struct_edit(ui, 0, base);
            copy_ui_text(ui.structEditBuf, "17"); ui.structClass = "IOClass"; ui.structStatus = "IO preserved layout";
            check(hx::save_file(savePath, mapPrefix + "malformed suffix\n", &error) && !load_ptrmap(ui, w2u(savePath)) &&
                  same_chains(ui.ptrChains, std::vector<hx::PtrChain>{kept}) && ui.ptrResolved == std::vector<uintptr_t>{0x55} &&
                  ui.ptrScanTarget == 0x77 && std::string(ui.ptrAddr) == "00077" && ui.ptrStatus == "IO preserved cache" &&
                  std::string(ui.structEditBuf) == "17", "ptrmap file Load reads a complete snapshot and refuses a malformed suffix without publishing");
            check(hx::save_file(savePath, layoutPrefix + "0|unknown|bad\n", &error) && !load_struct_layout(ui, w2u(savePath)) &&
                  ui.structFields.size() == 1 && ui.structClass == "IOClass" && ui.structStatus == "IO preserved layout" &&
                  std::string(ui.structEditBuf) == "17" && (!attached || struct_edit_context_valid(ui, base)),
                  "hxs file Load refuses a malformed suffix without changing the layout or captured editor");
        }
        DeleteFileW(savePath.c_str());
        if (attached) {
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|counter") && begin_struct_edit(ui, 0, base),
                  "target-detach fixture opens a captured Struct edit");
            open_scalar_edit(ui, base + 16, hx::ScanType::I64);
            std::string before((const char*)storage, sizeof(storage));
            ui.target.detach();
            check(!write_scalar_edit(ui) && !ui.editAddr && !ui.editBuf[0] && !ui.wantEditPopup,
                  "detached target cancels a scalar editor without reusing its address");
            check(!commit_struct_edit(ui, base) && ui.structEdit == -1 && !ui.structEditBuf[0] &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0, "detached target cancels a Struct editor without writing or indexing stale state");
        }
        ui.cheats.clear();
        hx::TrainerDoc offlineA;
        offlineA.target = "first.exe"; offlineA.title = "first trainer"; offlineA.github = "old link";
        offlineA.discord = "old discord"; offlineA.author = "old author"; offlineA.version = "old version";
        offlineA.cheats.emplace_back();
        check(load_trainer_text(ui, hx::serialize_trainer(offlineA), &error) && ui.trainerTarget == "first.exe" &&
              ui.attachedName.empty(), "offline trainer target is retained separately from the runtime attachment");
        hx::TrainerDoc offlineB;
        offlineB.target = "second.exe"; offlineB.title = "second trainer";
        offlineB.cheats.emplace_back();
        offlineB.cheats[0].addr = base + 4; offlineB.cheats[0].freeze = true;
        copy_ui_text(offlineB.cheats[0].value, "777");
        check(load_trainer_text(ui, hx::serialize_trainer(offlineB), &error) && ui.trainerTarget == "second.exe" &&
              std::string(ui.trainerTitle) == "second trainer" && !ui.trainerGithub[0] && !ui.trainerDiscord[0] &&
              !ui.trainerAuthor[0] && !ui.trainerVersion[0], "loading another offline trainer replaces target and clears empty incoming branding");
        hx::TrainerDoc offlineExport;
        check(trainer_doc(ui, offlineExport, &error) && offlineExport.target == "second.exe",
              "offline export uses the loaded table's target rather than the previous table or selection");
        bool reattached = ui.target.attach(GetCurrentProcessId(), error);
        check(reattached, "table target-binding fixture reattaches to its controlled test process");
        if (reattached && ui.cheats.size() == 1) {
            ui.attachedName = "different.exe";
            std::string before((const char*)storage, sizeof(storage));
            tick_trainer(ui);
            check(ui.cheats[0].freeze && !ui.cheats[0].rtError.empty() &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0,
                  "load-before-attach value freezes stay paused on a mismatched target without clearing saved settings");
            check(!set_cheat_value(ui, ui.cheats[0]) && memcmp(storage, before.data(), sizeof(storage)) == 0,
                  "manual and hotkey Set also respect the retained table target");
            ui.cheats[0].kind = 2; ui.cheats[0].script = "not executable code";
            tick_trainer(ui);
            check(ui.cheats[0].freeze && !ui.cheats[0].rtApplied && ui.cheats[0].rtScript.allocs.empty(),
                  "mismatched-target code activation is paused before assembly or allocation");
            ui.cheats[0].kind = 0;
            ui.attachedName = "SECOND.EXE";
            tick_trainer(ui);
            int32_t value = 0;
            check(ui.target.read(base + 4, &value, sizeof(value)) && value == 777 && ui.cheats[0].freeze,
                  "retained freezes resume on a case-insensitively matching target");
            copy_ui_text(ui.cheats[0].value, "778");
            check(set_cheat_value(ui, ui.cheats[0]) && ui.target.read(base + 4, &value, sizeof(value)) && value == 778,
                  "matching-target manual Set still writes exact typed bytes");
            check(trainer_doc(ui, offlineExport, &error) && offlineExport.target == "second.exe",
                  "a later attachment never retargets the loaded trainer during save or export");
        }
    }

    // Close retries independent byte owners instead of silently dropping them.
    // These fixture-owned data pages do not claim executable patch admission.
    {
        App closing;
        std::string error;
        SYSTEM_INFO info{};
        GetSystemInfo(&info);
        size_t page = info.dwPageSize;
        uintptr_t site = (uintptr_t)VirtualAlloc(nullptr, page * 3, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        bool attached = closing.target.attach(GetCurrentProcessId(), error);
        check(site && attached, "close fixture owns independent data pages and a held self-process attachment");
        if (site && attached) {
            const uint8_t originals[] = {0xA1, 0xB2, 0xC3};
            for (size_t i = 0; i < 3; ++i) *(uint8_t*)(site + i * page) = originals[i];
            const uint64_t identity = closing.target.pin_session().identity();
            hx::Cheat nop;
            nop.kind = 1;
            nop.freeze = true;
            nop.rtApplied = true;
            nop.rtPid = closing.target.pid();
            nop.rtSessionID = identity;
            nop.rtAddr = site + 2 * page;
            nop.rtOrigLen = 1;
            nop.rtOrig[0] = originals[2];
            closing.cheats.push_back(std::move(nop));
            hx::ActiveScript script;
            script.pid = closing.target.pid();
            script.sessionID = identity;
            script.restore = {{site + page, {originals[1]}}};
            closing.aaActive.push_back(std::move(script));
            closing.patches.push_back({site, {originals[0]}, "close retry fixture"});
            const uint8_t patch = 0xCC;
            bool changed = true;
            for (size_t i = 0; i < 3; ++i) changed = closing.target.write(site + i * page, &patch, 1) && changed;
            check(changed, "close fixture records and changes all three independently owned byte ranges");
            bool decommitted = VirtualFree((void*)site, page, MEM_DECOMMIT) != FALSE;
            check(decommitted, "close refusal fixture makes one independent restore temporarily inaccessible");
            struct AppScope {
                App* previous;
                explicit AppScope(App& current) : previous(g_app) { g_app = &current; }
                ~AppScope() { g_app = previous; }
            } active(closing);
            check(!prepare_app_close() && closing.target.attached() && closing.patches.size() == 1 &&
                  closing.aaActive.empty() && !closing.cheats[0].freeze &&
                  !hx::code_cheat_owns_memory(closing.cheats[0]) &&
                  *(uint8_t*)(site + page) == originals[1] && *(uint8_t*)(site + 2 * page) == originals[2],
                  "close failure retains its failed owner and held handle while other undo succeeds and Freeze stays off");
            bool recommitted = VirtualAlloc((void*)site, page, MEM_COMMIT, PAGE_READWRITE) != nullptr;
            check(recommitted, "close retry fixture restores complete access to the retained original-byte range");
            check(recommitted && prepare_app_close() && !closing.target.attached() && closing.patches.empty() &&
                  closing.aaActive.empty() && *(uint8_t*)site == originals[0],
                  "explicit close retry restores remaining originals before closing the exact held target handle");
        }
        if (site) VirtualFree((void*)site, 0, MEM_RELEASE);
    }

    char tail[128];
    snprintf(tail, sizeof(tail), "\n%d checks, %d failed\n", checks, fails);
    record(tail);
    if (!CloseHandle(report)) reportFailed = true;
    return fails + (reportFailed ? 1 : 0);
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
            if (msg.message == WM_QUIT && prepare_app_close()) running = false;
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
        // Every BeginDisabled must be matched by one EndDisabled. An unbalanced
        // stack is what produced the "Calling EndDisabled() too many times!"
        // assertion. Catching it here, one frame after the imbalance, names the
        // exact frame instead of crashing later in an unrelated widget.
#if !defined(NDEBUG)
        if (ImGuiContext* frameCtx = ImGui::GetCurrentContext()) {
            if (frameCtx->DisabledStackSize != 0) {
                std::fprintf(stderr,
                             "[ui] unbalanced ImGui disabled stack: %d Begin/End pair(s) not closed\n",
                             (int)frameCtx->DisabledStackSize);
                assert(frameCtx->DisabledStackSize == 0 && "BeginDisabled/EndDisabled mismatch");
            }
        }
#endif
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
    app.ptrRevalCancel = true;
    if (app.ptrRevalThread.joinable()) app.ptrRevalThread.join();
    app.aaCancel = true;
    if (app.aaThread.joinable()) app.aaThread.join();
    for (int i = 0; i < 64; ++i) UnregisterHotKey(g_hwnd, HK_BASE + i);

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, hInst);
    return 0;
}
