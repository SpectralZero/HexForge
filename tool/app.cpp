// app.cpp — Hexforge native tool (Win32 + Dear ImGui + Direct3D 11).
//
// A real external memory tool: enumerate processes, attach for live memory,
// inject the runtime, browse modules/regions, view & edit memory, and run a
// Value scanner with first/next narrowing. No simulation — every value is read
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
#include "app_state.hpp"
#include "ui_tabs.hpp"
#include "ui_trainer.hpp"
#include "app_utils.hpp"
#include "fonts.hpp"
#include "app_ipc.hpp"
#include "app_worker.hpp"
#include "app_patch.hpp"
#include "ui_struct.hpp"
#include "../tests/test_trainer.hpp"
#include "../tests/test_backend.hpp"
#include "../tests/test_debug_controller.hpp"
#include "../tests/test_debugger_native.hpp"

#include <Zydis/Zydis.h>
#include <dbghelp.h>
#include <commdlg.h>
#include <shellapi.h>

#include "update_check.hpp"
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
struct App;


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




















// Check the one-past end as well as the starting address, before any memory IO.




// Walk complete physical rows, including the final row without a newline.

// Common file dialog; defined further down but needed by several tabs above it.



// ── application state ────────────────────────────────────────────────────────
using hx::Cheat;   // shared cheat model (see trainer.hpp)





void App::addlog(const std::string& s) {
    time_t t = time(nullptr);
    struct tm lt;
    localtime_s(&lt, &t);
    char ts[16];
    snprintf(ts, sizeof(ts), "[%02d:%02d:%02d] ", lt.tm_hour, lt.tm_min, lt.tm_sec);
    log.push_back(std::string(ts) + s);
    log_line(s);
    if (log.size() > 500) log.erase(log.begin(), log.begin() + (log.size() - 500));
}

void App::refreshProcs() {
    procs = hx::list_processes();
    runtimePids.clear();
    for (uint32_t p : hx::runtime_pids()) runtimePids.insert(p);
    std::sort(procs.begin(), procs.end(), [](const hx::ProcEntry& a, const hx::ProcEntry& b) {
        return lower(w2u(a.name)) < lower(w2u(b.name));
    });
}























// Apply a freeze honoring its freeze mode: locked / no-less-than / no-more-than.
void apply_freeze(App& app, Cheat& c) {
    hx::apply_value_cheat(app.target, c, true);
}

bool trainer_target_matches(const App& app, std::string* error) {
    if (app.trainerTarget.empty()) return true; // legacy table without target metadata
    if (app.target.attached() && process_name_equal(app.trainerTarget, app.attachedName)) return true;
    return input_error(error, "trainer targets " + app.trainerTarget + "; attach that process before applying its cheats");
}

bool set_cheat_value(App& app, Cheat& c) {
    if (!trainer_target_matches(app, &c.rtError) || !hx::apply_value_cheat(app.target, c)) {
        app.addlog(std::string("set refused: ") + c.label + " - " + c.rtError);
        app.toast("value write refused - see Log");
        return false;
    }
    app.addlog(std::string("set: ") + c.label + " = " + c.value);
    return true;
}

static App* g_app = nullptr;
HWND g_hwnd = nullptr;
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
    app.snapshotCancel = true;
    if (app.snapshotThread.joinable()) app.snapshotThread.join();
    if (app.symThread.joinable()) app.symThread.join();
    app.modStringCancel = true;
    if (app.modStringThread.joinable()) app.modStringThread.join();
    app.clusterCancel = true;
    if (app.clusterThread.joinable()) app.clusterThread.join();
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
    if (app.rt.connected()) {
        std::string oerr;
        app.rt.call("overlayDisable", "null", oerr);
        app.rt.disconnect();
        app.overlayArmed = false;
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

static constexpr int HK_STUDIO_FRONT = 0x7102;
static bool g_studioPinnedTopmost = false;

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
    if ((int)id == HK_STUDIO_FRONT) {
        hx::toggle_window_priority_front(g_hwnd, g_studioPinnedTopmost);
        return;
    }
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
    ImGui::BeginDisabled(scanning || revalidating);
    if (ImGui::Button("Compare maps...")) ImGui::OpenPopup("Compare Pointer Maps (.ptrmap)");
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Pointer Scanner 2 (ADR-059): compare two .ptrmap files (or current results vs a saved map)\n"
                          "with an offset deviation slider and optional module filter.");

    if (ImGui::BeginPopupModal("Compare Pointer Maps (.ptrmap)", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        static std::vector<hx::PtrChain> cmpA, cmpB, cmpMatched;
        static std::string cmpLabelA = "(none)", cmpLabelB = "(none)", cmpStatus;
        static int cmpDev = 0;
        static char cmpMod[128] = "";

        if (ImGui::Button("Use current results as Map A")) {
            cmpA = app.ptrChains;
            cmpLabelA = "current scan (" + std::to_string(cmpA.size()) + " chains)";
            cmpMatched.clear(); cmpStatus.clear();
        }
        ImGui::SameLine();
        if (ImGui::Button("Load Map A (.ptrmap)...")) {
            std::string p = pick_file(false, L"Hexforge pointer map\0*.ptrmap\0All files\0*.*\0", L"ptrmap");
            if (!p.empty()) {
                std::string raw, err;
                PtrMapText parsed;
                if (hx::read_file(u2w(p), kMaxPtrMapText, raw, &err) &&
                    parse_ptrmap_text(raw, parsed, &err)) {
                    cmpA = std::move(parsed.chains);
                    cmpLabelA = p + " (" + std::to_string(cmpA.size()) + " chains)";
                    cmpMatched.clear(); cmpStatus.clear();
                } else {
                    cmpStatus = "Map A load failed: " + err;
                }
            }
        }
        ImGui::TextDisabled("Map A: %s", cmpLabelA.c_str());

        if (ImGui::Button("Load Map B (.ptrmap)...")) {
            std::string p = pick_file(false, L"Hexforge pointer map\0*.ptrmap\0All files\0*.*\0", L"ptrmap");
            if (!p.empty()) {
                std::string raw, err;
                PtrMapText parsed;
                if (hx::read_file(u2w(p), kMaxPtrMapText, raw, &err) &&
                    parse_ptrmap_text(raw, parsed, &err)) {
                    cmpB = std::move(parsed.chains);
                    cmpLabelB = p + " (" + std::to_string(cmpB.size()) + " chains)";
                    cmpMatched.clear(); cmpStatus.clear();
                } else {
                    cmpStatus = "Map B load failed: " + err;
                }
            }
        }
        ImGui::TextDisabled("Map B: %s", cmpLabelB.c_str());
        ImGui::Separator();

        ImGui::SetNextItemWidth(220);
        ImGui::SliderInt("Max deviation (bytes)", &cmpDev, 0, 256);
        ImGui::SetNextItemWidth(220);
        ImGui::InputTextWithHint("Module filter", "optional, e.g. re3.exe", cmpMod, sizeof(cmpMod));

        const bool canCmp = !cmpA.empty() && !cmpB.empty();
        if (!canCmp) ImGui::BeginDisabled();
        if (ImGui::Button("Run Compare", ImVec2(120, 0))) {
            std::wstring onlyMod = cmpMod[0] ? widen(cmpMod) : std::wstring();
            cmpMatched = hx::compare_pointer_maps(cmpA, cmpB, (int64_t)cmpDev, onlyMod);
            cmpStatus = "Matched " + std::to_string(cmpMatched.size()) + " resilient chain(s) (deviation <= " +
                        std::to_string(cmpDev) + " B)";
        }
        if (!canCmp) ImGui::EndDisabled();

        if (!cmpStatus.empty()) ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1), "%s", cmpStatus.c_str());
        if (!cmpMatched.empty()) {
            ImGui::BeginChild("##ptrcmpprev", ImVec2(520, 140), ImGuiChildFlags_Borders);
            const size_t showN = cmpMatched.size() < 200 ? cmpMatched.size() : 200;
            for (size_t k = 0; k < showN; ++k)
                ImGui::TextUnformatted(hx::format_pointer_chain(cmpMatched[k]).c_str());
            if (cmpMatched.size() > showN)
                ImGui::TextDisabled("... and %zu more", cmpMatched.size() - showN);
            ImGui::EndChild();
        }
        ImGui::Separator();
        const bool canApply = !cmpMatched.empty();
        if (!canApply) ImGui::BeginDisabled();
        if (ui_primary_button("Apply to Results", ImVec2(140, 0))) {
            app.ptrChains = cmpMatched;
            prepare_ptr_cache(app.target, app.ptrChains, app.ptrResolved, app.ptrStatus);
            app.addlog("pointer compare applied: " + std::to_string(app.ptrChains.size()) + " chain(s)");
            ImGui::CloseCurrentPopup();
        }
        if (!canApply) ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Close", ImVec2(90, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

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




std::string addr_to_module(App& app, uintptr_t a) {
    for (const auto& m : app.modules)
        if (a >= m.base && a - m.base < m.size) {
            char b[200];
            snprintf(b, sizeof(b), "%s+%llX", w2u(m.name).c_str(), (unsigned long long)(a - m.base));
            return b;
        }
    return "";
}

// ── Watch list (quick, live, not exported) ───────────────────────────────────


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

static void poll_veh_watch_hits(App& app) {
    if (!app.vehWatchRunning || !app.rt.connected()) return;
    const double now = (double)GetTickCount64() / 1000.0;
    if (now < app.vehNextPoll) return;
    app.vehNextPoll = now + 0.12;

    std::string err;
    std::string res = app.rt.call("vehWatchPoll", "{\"cursor\":\"0\"}", err);
    if (res.empty() || res.find("\"hits\":[") == std::string::npos) return;

    auto extract_hex = [](const std::string& obj, const char* key) -> uint64_t {
        std::string pat = std::string("\"") + key + "\":\"";
        size_t p = obj.find(pat);
        if (p == std::string::npos) return 0;
        p += pat.size();
        return strtoull(obj.c_str() + p, nullptr, 16);
    };
    auto extract_u32 = [](const std::string& obj, const char* key) -> uint32_t {
        std::string pat = std::string("\"") + key + "\":";
        size_t p = obj.find(pat);
        if (p == std::string::npos) return 0;
        p += pat.size();
        return (uint32_t)strtoul(obj.c_str() + p, nullptr, 10);
    };

    size_t dp = res.find("\"dropped\":");
    if (dp != std::string::npos) app.vehDropped = strtoull(res.c_str() + dp + 10, nullptr, 10);

    size_t arr = res.find("\"hits\":[");
    if (arr == std::string::npos) return;
    size_t pos = arr + 8;
    std::vector<hx::WriteHit> parsed;
    while (pos < res.size()) {
        size_t ob = res.find('{', pos);
        if (ob == std::string::npos) break;
        size_t oe = res.find('}', ob);
        if (oe == std::string::npos) break;
        std::string obj = res.substr(ob, oe - ob + 1);
        pos = oe + 1;

        hx::WriteHit h{};
        h.rip = (uintptr_t)extract_hex(obj, "rip");
        h.tid = extract_u32(obj, "tid");
        h.count = extract_u32(obj, "count");
        h.context.Rip = h.rip;
        h.context.Rcx = extract_hex(obj, "rcx");
        h.context.Rdx = extract_hex(obj, "rdx");
        h.context.R8  = extract_hex(obj, "r8");
        h.context.R9  = extract_hex(obj, "r9");
        h.context.Rsp = extract_hex(obj, "rsp");
        h.context.Xmm0.Low = extract_hex(obj, "xmm0");
        h.context.Xmm1.Low = extract_hex(obj, "xmm1");
        h.context.Xmm2.Low = extract_hex(obj, "xmm2");
        h.context.Xmm3.Low = extract_hex(obj, "xmm3");
        h.stackWords = (uint8_t)(std::min)(extract_u32(obj, "stackCount"), 4u);
        size_t sp = obj.find("\"stack\":[");
        if (sp != std::string::npos) {
            size_t q = sp + 9;
            for (uint32_t si = 0; si < h.stackWords; ++si) {
                size_t qs = obj.find('"', q);
                if (qs == std::string::npos) break;
                size_t qe = obj.find('"', qs + 1);
                if (qe == std::string::npos) break;
                h.stack[si] = strtoull(obj.c_str() + qs + 1, nullptr, 16);
                q = qe + 1;
            }
        }
        if (h.rip) parsed.push_back(h);
    }
    app.vehHits = std::move(parsed);
}

static void drawFindWrites(App& app) {
    bool attached = app.target.attached();
    if (app.vehWatchRunning && !app.rt.connected()) {
        app.vehWatchRunning = false;
        app.vehStatus = "runtime disconnected";
    }
    poll_veh_watch_hits(app);

    ui_section_header("Find Writes / Reads", "Hardware-breakpoint debugger or opt-in in-process VEH+DR0 (ADR-053)");

    const bool rtConnected = app.rt.connected();
    const bool anyPending = app.watch.pending() || app.vehWatchRunning;
    if (anyPending) ImGui::BeginDisabled();
    ImGui::RadioButton("Hardware BP (default - legacy debugger)", &app.watchMode, 0);
    ImGui::SameLine();
    if (!rtConnected) ImGui::BeginDisabled();
    ImGui::RadioButton("VEH+DR0 (in-process, no detach crash)", &app.watchMode, 1);
    if (!rtConnected) ImGui::EndDisabled();
    if (!rtConnected) ui_disabled_tooltip("Inject and connect umf_runtime.dll first to use in-process VEH+DR0.");
    if (anyPending) ImGui::EndDisabled();
    if (!rtConnected && app.watchMode == 1) app.watchMode = 0;

    ImGui::Spacing();
    if (app.watchMode == 0) {
        ImGui::TextWrapped("Arms a CPU hardware breakpoint and records the exact instructions that touch this address. "
                           "The tool becomes the target's debugger while running; click Stop to detach cleanly.");
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.71f, 0.33f, 1.0f));
        ImGui::TextWrapped("KNOWN LIMITATION: Hardware BP mode uses Windows DebugActiveProcess. In the debug-detach "
                           "window under heavy thread churn, Windows can deliver a queued breakpoint exception after "
                           "detach and terminate the target (STATUS_SINGLE_STEP, LLVM PR #115712). Measured: 1/40 "
                           "idle, 5/40 under contention.");
        ImGui::PopStyleColor();
        ImGui::Checkbox("I understand Hardware BP Find Writes can terminate the target process, and accept that risk", &app.watchRiskAck);
    } else {
        ImGui::TextWrapped("VEH+DR0 in-process watch - no debugger attach - eliminates the A3 detach crash window. "
                           "Registers a permanent first-chance VEH once and sweeps threads every 15 ms.");
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.71f, 0.33f, 1.0f));
        ImGui::TextWrapped("NOTE: Anti-tamper targets may detect DR0 via GetThreadContext or VEH list enumeration - "
                           "do not use on anti-cheat targets. Once VEH+DR0 runs in a target, Stage B DLL unload is "
                           "refused until the game exits (ADR-053).");
        ImGui::PopStyleColor();
    }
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
    ImGui::Checkbox("writes only (off = reads and writes)", &app.watchWrite);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Hardware data breakpoints can trap writes only, or reads and writes.\n"
                          "The second mode is how you find a flag that is read but never written.");

    if (!anyPending) {
        const bool staticPe = app.target.is_static_pe();
        const bool blockStart = staticPe || (app.watchMode == 0 && !app.watchRiskAck) || (app.watchMode == 1 && !rtConnected);
        if (blockStart) ImGui::BeginDisabled();
        const bool clicked = ui_primary_button("Start watching", ImVec2(140, 0));
        if (blockStart) ImGui::EndDisabled();
        if (staticPe) ui_disabled_tooltip("Static PE - live hardware breakpoints not available");
        if (clicked && app.watchAddr[0]) {
            uint64_t address = 0;
            std::string err;
            if (!hx::parse_uint64(app.watchAddr, 16, address) || !address || address > UINTPTR_MAX) {
                app.addlog("watch start failed: enter a complete nonzero hexadecimal address");
            } else if (app.watchMode == 0) {
                if (!app.watchRiskAck)
                    app.addlog("watch start refused: acknowledge the documented hardware-breakpoint risk first");
                else if (!app.watch.start(app.target, static_cast<uintptr_t>(address), app.watchSize, app.watchWrite, err))
                    app.addlog("watch start failed: " + err);
                else app.addlog("watch started (Hardware BP) @ " + std::string(app.watchAddr));
            } else {
                std::string cerr;
                std::string caps = app.rt.call("caps", "null", cerr);
                if (caps.find("\"vehWatch\":true") == std::string::npos) {
                    app.addlog("vehWatchStart refused: connected runtime does not advertise vehWatch capability");
                    app.toast("runtime does not support VEH+DR0");
                } else {
                    char params[160];
                    snprintf(params, sizeof(params), "{\"address\":\"0x%llX\",\"size\":\"%d\",\"onWrite\":\"%s\"}",
                             (unsigned long long)address, app.watchSize, app.watchWrite ? "true" : "false");
                    std::string sres = app.rt.call("vehWatchStart", params, err);
                    if (sres.find("\"ok\":true") != std::string::npos) {
                        app.vehHits.clear();
                        app.vehDropped = 0;
                        app.vehWatchRunning = true;
                        app.vehStatus = "watching (VEH+DR0 in-process)";
                        app.addlog("vehWatchStart: in-process VEH+DR0 (no DebugActiveProcess) @ " + std::string(app.watchAddr));
                    } else {
                        app.addlog("vehWatchStart failed: " + (!err.empty() ? err : sres));
                        app.toast("VEH watch start failed");
                    }
                }
            }
        }
    } else {
        if (app.vehWatchRunning) {
            if (ui_danger_button("Stop (VEH+DR0)", ImVec2(140, 0))) {
                poll_veh_watch_hits(app);
                std::string err;
                std::string sres = app.rt.call("vehWatchStop", "null", err);
                app.vehWatchRunning = false;
                const bool verified = sres.find("\"verified\":true") != std::string::npos;
                app.vehStatus = verified ? "stopped (DR0 baseline verified)" : "stopped (verify warning - see Log)";
                app.addlog("vehWatchStop: " + app.vehStatus);
            }
        } else {
            if (ui_danger_button(app.watch.running() ? "Stop" : "Retry Stop", ImVec2(140, 0))) {
                std::string error;
                if (!app.watch.stop(&error)) app.addlog("watch stop retained recovery: " + error);
                else app.addlog("watch stopped; debugger ownership released");
            }
        }
    }
    ImGui::SameLine();
    if (app.watchMode == 1 || app.vehWatchRunning)
        ImGui::TextDisabled("%s%s", app.vehStatus.c_str(),
                            app.vehDropped ? (" (dropped: " + std::to_string(app.vehDropped) + ")").c_str() : "");
    else
        ImGui::TextDisabled("%s", app.watch.status().c_str());

    ImGui::Separator();
    auto hits = (app.watchMode == 1 || !app.vehHits.empty() && app.watch.hits().empty())
                    ? app.vehHits : app.watch.hits();
    ImGui::Text("Instructions seen: %zu", hits.size());
    const auto xmm_low = [](const CONTEXT& c, int index) -> uint64_t {
        switch (index) {
            case 0: return static_cast<uint64_t>(c.Xmm0.Low);
            case 1: return static_cast<uint64_t>(c.Xmm1.Low);
            case 2: return static_cast<uint64_t>(c.Xmm2.Low);
            case 3: return static_cast<uint64_t>(c.Xmm3.Low);
            default: return 0;
        }
    };
    const auto copy_hex64 = [&](const char* label, uint64_t value) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "%016llX", (unsigned long long)value);
        ImGui::SetClipboardText(buf);
        app.toast(std::string("copied ") + label + ": " + buf);
    };

    if (!hits.empty() && (app.watchSelected < 0 || app.watchSelected >= (int)hits.size()))
        app.watchSelected = 0;

    const float detailsHeight = hits.empty() ? 0.0f : 178.0f;
    ImGui::BeginChild("hits", ImVec2(0, -detailsHeight), true, ImGuiWindowFlags_HorizontalScrollbar);
    const float moduleOffsetWidth =
        (std::max)(205.0f, ImGui::CalcTextSize("module.exe+00000000").x + 24.0f);
    if (ImGui::BeginTable("fw_v26", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                      ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
                                      ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("Instruction (RIP)", ImGuiTableColumnFlags_WidthFixed, 152);
        ImGui::TableSetupColumn("Module+Offset", ImGuiTableColumnFlags_WidthFixed, moduleOffsetWidth);
        ImGui::TableSetupColumn("Count", ImGuiTableColumnFlags_WidthFixed, 60);
        ImGui::TableSetupColumn("RCX", ImGuiTableColumnFlags_WidthFixed, 152);
        ImGui::TableSetupColumn("RDX", ImGuiTableColumnFlags_WidthFixed, 152);
        ImGui::TableSetupColumn("RSP", ImGuiTableColumnFlags_WidthFixed, 152);
        ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, 345);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < hits.size(); ++i) {
            ImGui::TableNextRow();
            ImGui::PushID((int)(6000 + i));
            ImGui::TableSetColumnIndex(0);
            char ripText[24];
            std::snprintf(ripText, sizeof(ripText), "%016llX", (unsigned long long)hits[i].rip);
            if (ImGui::Selectable(ripText, app.watchSelected == (int)i,
                                  ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap))
                app.watchSelected = (int)i;
            if (ImGui::BeginPopupContextItem("hitctx")) {
                app.watchSelected = (int)i;
                if (ImGui::MenuItem("Copy RIP")) copy_hex64("RIP", hits[i].rip);
                const std::string modOff = addr_to_module(app, hits[i].rip);
                if (ImGui::MenuItem("Generate Lua hook (this hit)")) {
                    std::string aob;
                    size_t matches = 0;
                    const bool uniqueAob = hx::build_unique_hook_aob(app.target, hits[i].rip, aob, &matches);
                    std::string script = hx::generate_lua_hook_script(
                        modOff.empty() ? "find_writes_hit" : modOff,
                        hits[i].rip, modOff, uniqueAob ? aob : std::string(),
                        false, hits[i].context.Rcx, !uniqueAob);
                    snprintf(app.luaCode, sizeof(app.luaCode), "%s", script.c_str());
                    app.pendingTab = "Runtime";
                    app.addlog(std::string("generated Lua hook for ") +
                               (modOff.empty() ? std::string(ripText) : modOff) +
                               (uniqueAob ? " (unique AOB)" : " (exact module+RVA fallback; AOB ambiguous)"));
                    app.toast(uniqueAob ? "Lua hook generated in Runtime tab (unique AOB)"
                                        : "Lua hook generated in Runtime tab (exact module+RVA)");
                }
                if (!modOff.empty() && ImGui::MenuItem("Copy Module+Offset")) {
                    ImGui::SetClipboardText(modOff.c_str());
                    app.toast("copied " + modOff);
                }
                if (ImGui::MenuItem("Copy RCX")) copy_hex64("RCX", hits[i].context.Rcx);
                if (ImGui::MenuItem("Copy RDX")) copy_hex64("RDX", hits[i].context.Rdx);
                if (ImGui::MenuItem("Copy R8"))  copy_hex64("R8",  hits[i].context.R8);
                if (ImGui::MenuItem("Copy R9"))  copy_hex64("R9",  hits[i].context.R9);
                if (ImGui::MenuItem("Copy RSP")) copy_hex64("RSP", hits[i].context.Rsp);
                if (ImGui::MenuItem("Copy all registers")) {
                    char allBuf[512];
                    std::snprintf(allBuf, sizeof(allBuf),
                                  "RIP=%016llX (%s)\nRCX=%016llX RDX=%016llX R8=%016llX R9=%016llX RSP=%016llX\n"
                                  "XMM0=%016llX XMM1=%016llX XMM2=%016llX XMM3=%016llX",
                                  (unsigned long long)hits[i].rip, modOff.c_str(),
                                  (unsigned long long)hits[i].context.Rcx,
                                  (unsigned long long)hits[i].context.Rdx,
                                  (unsigned long long)hits[i].context.R8,
                                  (unsigned long long)hits[i].context.R9,
                                  (unsigned long long)hits[i].context.Rsp,
                                  (unsigned long long)xmm_low(hits[i].context, 0),
                                  (unsigned long long)xmm_low(hits[i].context, 1),
                                  (unsigned long long)xmm_low(hits[i].context, 2),
                                  (unsigned long long)xmm_low(hits[i].context, 3));
                    ImGui::SetClipboardText(allBuf);
                    app.toast("all registers copied");
                }
                ImGui::Separator();
                ImGui::TextUnformatted("Inspect a register + offset");
                ImGui::SetNextItemWidth(90);
                ImGui::InputText("hex offset", app.watchInspectOff, sizeof(app.watchInspectOff));
                uint64_t offset = 0;
                const bool offsetOk = hx::parse_uint64(app.watchInspectOff, 16, offset);
                if (!offsetOk)
                    ImGui::TextColored(ImVec4(1, 0.55f, 0.3f, 1), "invalid hex offset (using 0)");
                const struct { const char* name; uint64_t value; } regs[] = {
                    {"rcx", (uint64_t)hits[i].context.Rcx},
                    {"rdx", (uint64_t)hits[i].context.Rdx},
                    {"r8",  (uint64_t)hits[i].context.R8},
                    {"r9",  (uint64_t)hits[i].context.R9},
                    {"rsp", (uint64_t)hits[i].context.Rsp},
                };
                for (const auto& reg : regs) {
                    const bool representable = !offset || reg.value <= UINTPTR_MAX - offset;
                    const uintptr_t address = representable ? (uintptr_t)(reg.value + offset) : 0;
                    char label[64];
                    std::snprintf(label, sizeof(label), "Hex [%s+%s]", reg.name, app.watchInspectOff);
                    if (ImGui::MenuItem(label, nullptr, false, representable && address)) {
                        std::snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX",
                                      (unsigned long long)address);
                        app.pendingTab = "Hex";
                    }
                    std::snprintf(label, sizeof(label), "Struct [%s+%s]", reg.name, app.watchInspectOff);
                    if (ImGui::MenuItem(label, nullptr, false, representable && address)) {
                        std::snprintf(app.structAddr, sizeof(app.structAddr), "%llX",
                                      (unsigned long long)address);
                        struct_analyze(app, address);
                        app.pendingTab = "Struct";
                    }
                }
                // Cluster [rcx] is available from the row menu regardless of the
                // inspect offset: the seed is the incoming RCX object pointer.
                {
                    const uintptr_t rcxSeed = (uintptr_t)hits[i].context.Rcx;
                    if (ImGui::MenuItem("Cluster [rcx]", nullptr, false, rcxSeed != 0)) {
                        if (app.clusterBusy.load()) app.addlog("cluster: a scan is already running");
                        else {
                            cluster_start(app, rcxSeed);
                            app.pendingTab = "Cluster";
                        }
                    }
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Disasm writer")) {
                    uintptr_t wstart = hits[i].rip;
                    int wlen = 0;
                    if (!writer_start(app, hits[i].rip, &wstart, &wlen)) wstart = hits[i].rip;
                    std::snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX",
                                  (unsigned long long)wstart);
                    app.pendingTab = "Disasm";
                }
                if (ImGui::MenuItem("Promote to Trainer Option...")) {
                    int wlen = 0;
                    std::string aob = make_aob_from_rip(app, hits[i].rip, &wlen);
                    app.promoteRip = hits[i].rip;
                    app.promoteInstLen = wlen;
                    app.promoteAob = aob;
                    app.promoteModOff = modOff;
                    app.promoteRecipe = 0;
                    snprintf(app.promoteLabel, sizeof(app.promoteLabel), "[Combat] %s",
                             modOff.empty() ? "Option" : modOff.c_str());
                    snprintf(app.promoteParam, sizeof(app.promoteParam), "mult_%llx",
                             (unsigned long long)(hits[i].rip & 0xFFFF));
                    snprintf(app.promoteValue, sizeof(app.promoteValue), "2.0");
                    app.promoteNote[0] = '\0';
                    app.promoteOpenReq = true;
                }
                ImGui::EndPopup();
            }
            ImGui::TableSetColumnIndex(1);
            const std::string modStr = addr_to_module(app, hits[i].rip);
            ImGui::TextUnformatted(modStr.c_str());
            if (ImGui::IsItemHovered() && !modStr.empty()) ImGui::SetTooltip("%s", modStr.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%llu", (unsigned long long)hits[i].count);
            auto reg_cell = [&](const char* regName, const char* id, uint64_t val) {
                char buf[24];
                std::snprintf(buf, sizeof(buf), "%016llX", (unsigned long long)val);
                hx::push_code_font();
                if (ImGui::SmallButton((std::string(buf) + "##" + id).c_str()))
                    copy_hex64(regName, val);
                hx::pop_code_font();
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("Click to copy %s (%s)", regName, buf);
            };
            ImGui::TableSetColumnIndex(3);
            reg_cell("RCX", "rcx", hits[i].context.Rcx);
            ImGui::TableSetColumnIndex(4);
            reg_cell("RDX", "rdx", hits[i].context.Rdx);
            ImGui::TableSetColumnIndex(5);
            reg_cell("RSP", "rsp", hits[i].context.Rsp);
            ImGui::TableSetColumnIndex(6);
            if (ImGui::SmallButton("Disasm")) {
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
                    app.addlog("Make AOB failed: could not decode writer instruction at " + addr_to_module(app, hits[i].rip));
                    app.toast("could not rebuild the instruction");
                }
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Copy instruction AOB to clipboard and populate the Scanner AOB box.");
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
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Generate a wildcarded restart-proof signature and copy it to Scanner.");
            ImGui::SameLine();
            if (ImGui::SmallButton("+NOP")) {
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
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Add a restart-proof AOB NOP cheat for this instruction to the Trainer tab.");
            ImGui::SameLine();
            if (ImGui::SmallButton("+Promote")) {
                int wlen = 0;
                std::string aob = make_aob_from_rip(app, hits[i].rip, &wlen);
                std::string modOff = addr_to_module(app, hits[i].rip);
                app.promoteRip = hits[i].rip;
                app.promoteInstLen = wlen;
                app.promoteAob = aob;
                app.promoteModOff = modOff;
                app.promoteRecipe = 0;
                snprintf(app.promoteLabel, sizeof(app.promoteLabel), "[Combat] %s",
                         modOff.empty() ? "Option" : modOff.c_str());
                snprintf(app.promoteParam, sizeof(app.promoteParam), "mult_%llx",
                         (unsigned long long)(hits[i].rip & 0xFFFF));
                snprintf(app.promoteValue, sizeof(app.promoteValue), "2.0");
                app.promoteNote[0] = '\0';
                app.promoteOpenReq = true;
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Promote this writer site into a categorized Trainer option (AOB NOP, Lua Stepper, or Lua Capture Ptr) - always added OFF (ADR-063).");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();

    // Selected-hit details panel: full untruncated registers, XMM0-3, and stack
    // with one-click Copy and Struct/Hex/Cluster actions.
    if (!hits.empty() && app.watchSelected >= 0 && app.watchSelected < (int)hits.size()) {
        const auto& h = hits[(size_t)app.watchSelected];
        ImGui::BeginChild("hitdetail", ImVec2(0, 0), true);
        ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "Selected Hit Details");
        ImGui::SameLine();
        ImGui::TextDisabled("%016llX  (%s)  hits=%llu", (unsigned long long)h.rip,
                            addr_to_module(app, h.rip).c_str(), (unsigned long long)h.count);
        ImGui::SameLine();
        if (h.context.Rcx && ImGui::SmallButton("Struct [rcx]")) {
            std::snprintf(app.structAddr, sizeof(app.structAddr), "%llX", (unsigned long long)h.context.Rcx);
            struct_analyze(app, (uintptr_t)h.context.Rcx);
            app.pendingTab = "Struct";
        }
        ImGui::SameLine();
        if (h.context.Rcx && ImGui::SmallButton("Hex [rcx]")) {
            std::snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)h.context.Rcx);
            app.pendingTab = "Hex";
        }
        ImGui::SameLine();
        if (h.context.Rcx && ImGui::SmallButton("Cluster [rcx]")) {
            if (!app.clusterBusy.load()) {
                cluster_start(app, (uintptr_t)h.context.Rcx);
                app.pendingTab = "Cluster";
            }
        }
        ImGui::Separator();
        hx::push_code_font();
        auto detail_reg = [&](const char* name, uint64_t val, bool sameLine) {
            if (sameLine) ImGui::SameLine(0.0f, 18.0f);
            ImGui::Text("%-4s %016llX", name, (unsigned long long)val);
            ImGui::SameLine(0.0f, 6.0f);
            if (ImGui::SmallButton((std::string("Copy##d") + name).c_str())) copy_hex64(name, val);
        };
        detail_reg("RCX", h.context.Rcx, false);
        detail_reg("RDX", h.context.Rdx, true);
        detail_reg("R8",  h.context.R8,  true);
        detail_reg("R9",  h.context.R9,  false);
        detail_reg("RSP", h.context.Rsp, true);
        detail_reg("RIP", h.rip,         true);
        ImGui::Text("XMM0 %016llX   XMM1 %016llX   XMM2 %016llX   XMM3 %016llX",
                    (unsigned long long)xmm_low(h.context, 0),
                    (unsigned long long)xmm_low(h.context, 1),
                    (unsigned long long)xmm_low(h.context, 2),
                    (unsigned long long)xmm_low(h.context, 3));
        if (h.stackWords) {
            ImGui::Text("Stack [+0] %016llX   [+8] %016llX   [+16] %016llX   [+24] %016llX",
                        (unsigned long long)h.stack[0], (unsigned long long)h.stack[1],
                        (unsigned long long)h.stack[2], (unsigned long long)h.stack[3]);
        } else {
            ImGui::TextDisabled("Stack: (no stack snapshot captured for this hit)");
        }
        hx::pop_code_font();
        ImGui::EndChild();
    }

    // ADR-063: 1-click "Promote to Trainer Option..." modal from Find Writes.
    if (app.promoteOpenReq) {
        app.promoteOpenReq = false;
        ImGui::OpenPopup("Promote to Trainer Option##adr063");
    }
    if (ImGui::BeginPopupModal("Promote to Trainer Option##adr063", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "Promote Find Writes Hit -> Trainer Option");
        ImGui::TextDisabled("Site: 0x%016llX (%s)  |  inst len: %d B  |  always added OFF",
                            (unsigned long long)app.promoteRip,
                            app.promoteModOff.c_str(), app.promoteInstLen);
        if (!app.promoteAob.empty()) {
            ImGui::TextDisabled("AOB: %s", app.promoteAob.c_str());
        } else {
            ImGui::TextColored(ImVec4(0.95f, 0.72f, 0.25f, 1.0f),
                               "AOB unavailable at site - Lua recipes will fall back to module_base + RVA.");
        }
        ImGui::Separator();

        static const char* kPromoteRecipes[] = {
            "AOB NOP (Toggle)",
            "Lua Multiplier (< val > Stepper)",
            "Lua Capture Ptr (APPLY + Value)"
        };
        ImGui::SetNextItemWidth(300);
        ImGui::Combo("Recipe", &app.promoteRecipe, kPromoteRecipes, 3);
        ImGui::SetNextItemWidth(300);
        ImGui::InputText("Option name", app.promoteLabel, sizeof(app.promoteLabel));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Prefix with [Category] (e.g. [Combat] Damage Multiplier) to group in the exported Trainer.");

        if (app.promoteRecipe == 1 || app.promoteRecipe == 2) {
            ImGui::SetNextItemWidth(220);
            ImGui::InputText("Lua param name", app.promoteParam, sizeof(app.promoteParam));
            ImGui::SetNextItemWidth(140);
            ImGui::InputText("Default value", app.promoteValue, sizeof(app.promoteValue));
        }
        ImGui::SetNextItemWidth(300);
        ImGui::InputText("Note (!)", app.promoteNote, sizeof(app.promoteNote));

        ImGui::Spacing();
        bool canAdd = (app.promoteLabel[0] != '\0') &&
                      (app.promoteRecipe != 0 || (!app.promoteAob.empty() && app.promoteInstLen > 0));
        if (!canAdd) ImGui::BeginDisabled();
        if (ImGui::Button("Add to Trainer (OFF)")) {
            Cheat c;
            c.freeze = false; // ADR-063: never auto-enable on promotion
            snprintf(c.label, sizeof(c.label), "%s", app.promoteLabel);
            snprintf(c.note, sizeof(c.note), "%s", app.promoteNote);

            // Split module+offset for Lua module_base fallback.
            std::string modName, rvaHex;
            size_t plus = app.promoteModOff.find('+');
            if (plus != std::string::npos) {
                modName = app.promoteModOff.substr(0, plus);
                rvaHex = app.promoteModOff.substr(plus + 1);
            }
            std::string resolveLua;
            if (!modName.empty() && !rvaHex.empty()) {
                resolveLua = "local base = umf.module_base(\"" + modName + "\")\n"
                             "if not base or base == 0 then umf.log(\"module not found\") return end\n"
                             "local target = base + 0x" + rvaHex + "\n";
            } else {
                char abuf[64];
                snprintf(abuf, sizeof(abuf), "local target = 0x%llX\n", (unsigned long long)app.promoteRip);
                resolveLua = abuf;
            }
            std::string hidVar = "_hx_prom_" + std::string(app.promoteParam[0] ? app.promoteParam : "hook");

            bool promoteRefused = false;
            if (app.promoteRecipe == 0) {
                c.kind = 1;
                c.mode = 0;
                c.uiControl = 0;
                snprintf(c.aob, sizeof(c.aob), "%s", app.promoteAob.c_str());
                snprintf(c.value, sizeof(c.value), "%d", app.promoteInstLen);
                hx::CheatVersion ver;
                std::string verErr;
                if (!hx::capture_cheat_version(app.target, c, ver, &verErr)) {
                    app.addlog("promote AOB NOP refused: " + (verErr.empty() ? std::string("non-unique or invalid AOB") : verErr));
                    app.toast("promote refused: AOB is not unique (use Lua recipe or widen AOB)");
                    promoteRefused = true;
                } else {
                    c.version = std::move(ver);
                }
            } else if (app.promoteRecipe == 1) {
                c.kind = 5;
                c.mode = 0;
                c.uiControl = 2; // Toggle + Stepper (< val >)
                snprintf(c.paramName, sizeof(c.paramName), "%s", app.promoteParam[0] ? app.promoteParam : "mult");
                snprintf(c.value, sizeof(c.value), "%s", app.promoteValue[0] ? app.promoteValue : "2.0");
                c.paramMin = 0.1f;
                c.paramMax = 100.0f;
                c.paramStep = 0.5f;
                c.script = "-- Promoted Lua Multiplier (ADR-063): " + app.promoteModOff + "\n" +
                           resolveLua +
                           hidVar + " = umf.hook(target, function(ctx)\n"
                           "  local mult = umf.param(\"" + std::string(c.paramName) + "\", " + std::string(c.value) + ")\n"
                           "  -- Adjust the target register/XMM here (ctx.rdx, ctx.xmm0, etc.):\n"
                           "  -- ctx.rdx = math.floor(ctx.rdx * mult)\n"
                           "  local _ = mult\n"
                           "end, {mutate = true})\n";
                c.scriptOff = "if " + hidVar + " then umf.unhook(" + hidVar + "); " + hidVar + " = nil end\n";
            } else {
                c.kind = 5;
                c.mode = 1;      // APPLY once
                c.uiControl = 1; // APPLY + Value box
                snprintf(c.paramName, sizeof(c.paramName), "%s", app.promoteParam[0] ? app.promoteParam : "edit_val");
                snprintf(c.value, sizeof(c.value), "%s", app.promoteValue[0] ? app.promoteValue : "999");
                std::string ptrVar = hidVar + "_ptr";
                c.script = "-- Promoted Lua Capture Ptr + APPLY (ADR-063): " + app.promoteModOff + "\n" +
                           resolveLua +
                           "if not " + hidVar + " then\n"
                           "  " + hidVar + " = umf.hook(target, function(rcx, rdx, r8, r9)\n"
                           "    if rcx and rcx ~= 0 then " + ptrVar + " = rcx end\n"
                           "  end)\n"
                           "  umf.log(\"capture hook armed - trigger once in-game, then click APPLY\")\n"
                           "elseif " + ptrVar + " then\n"
                           "  local v = math.floor(umf.param(\"" + std::string(c.paramName) + "\", " + std::string(c.value) + "))\n"
                           "  -- Replace +0x0 with the struct field offset:\n"
                           "  umf.write_i32(" + ptrVar + " + 0x0, v)\n"
                           "  umf.log(string.format(\"applied %d to 0x%X\", v, " + ptrVar + "))\n"
                           "end\n";
                c.scriptOff = "if " + hidVar + " then umf.unhook(" + hidVar + "); " + hidVar + " = nil end\n"
                              + ptrVar + " = nil\n";
            }

            if (!promoteRefused) {
                app.cheats.push_back(std::move(c));
                app.hotkeysDirty = true;
                app.gotoTrainer = true;
                app.addlog("promoted Find Writes hit (" + app.promoteModOff + ") to Trainer (OFF)");
                app.toast("promoted to Trainer (OFF)");
            }
            ImGui::CloseCurrentPopup();
        }
        if (!canAdd) ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
}

// ── Struct dissector ──────────────────────────────────────────────────────────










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
        if (k == "theme") app.theme = hx::theme_from_slug(v);
        else if (k == "accent") app.accent = atoi(v.c_str());   // legacy, ignored
        else if (k == "writableOnly") app.writableOnly = atoi(v.c_str()) != 0;
        else if (k == "luaRunOnConnect") app.luaRunOnConnect = atoi(v.c_str()) != 0;
        else if (k == "expertMode") app.expertMode = atoi(v.c_str()) != 0;
        else if (k == "luaScriptPath") snprintf(app.luaScriptPath, sizeof(app.luaScriptPath), "%s", v.c_str());
        else if (k == "snapshotCapMb") {
            long mb = strtol(v.c_str(), nullptr, 10);
            if (mb >= (long)(hx::kSnapshotMinCap / (1024u * 1024u)) &&
                mb <= (long)(hx::kSnapshotMaxCap / (1024u * 1024u))) app.snapshotCapMb = (size_t)mb;
        }
        else if (k == "traceRingCap") {
            int cap = atoi(v.c_str());
            if (cap >= 4096 && cap <= 65536) app.traceRingCap = cap;
        }
        else if (k == "scanCapMillions") {
            int capM = atoi(v.c_str());
            if (capM >= 0 && capM <= 96) app.scanCapMillions = capM;
        }
    }
}






// ── .hxproj session workspace helpers (ADR-051) ─────────────────────────────
static bool app_has_armed_state_for_project(const App& app, std::string& why) {
    bool ownedCode = !app.aaActive.empty() || !app.patches.empty();
    for (const auto& c : app.cheats) if (hx::code_cheat_owns_memory(c)) ownedCode = true;
    if (ownedCode) { why = "disable active code patches and Auto Asm scripts first"; return true; }
    if (app.watch.pending() || app.target.debugger_status().pending()) {
        why = "stop Find Writes / clear debugger reservation first";
        return true;
    }
    if (app.scanning.load() || app.ptrScanning.load() || app.ptrRevalidating.load() || app.aaRunning.load()) {
        why = "wait for or cancel active background scans/scripts first";
        return true;
    }
    return false;
}

static hx::ProjectIdentity capture_live_project_identity(const App& app) {
    hx::ProjectIdentity id;
    id.exeName = hx::canonical_exe_name(!app.attachedName.empty() ? app.attachedName : app.selectedName);
    if (app.target.attached()) {
        for (const auto& m : app.modules) {
            if (process_name_equal(w2u(m.name), id.exeName)) {
                id.fullPath = w2u(m.path);
                hx::XrefBuildStamp st = module_stamp(app.target, m);
                if (st.known) {
                    id.timeDateStamp = st.timestamp;
                    id.sizeOfImage = st.imageSize;
                    id.checkSum = st.checksum;
                }
                break;
            }
        }
    }
    return id;
}

static bool save_project_file(App& app, const std::wstring& destPath) {
    const std::wstring projDir = hx::project_dir_of(destPath);
    hx::ProjectDoc doc;
    doc.target = capture_live_project_identity(app);
    if (doc.target.exeName.empty() && !app.projectTargetExe.empty())
        doc.target.exeName = app.projectTargetExe;

    if (!app.xrefs.empty() || !app.projectXrefPath.empty()) {
        std::wstring xrefTarget = !app.projectXrefPath.empty() ? app.projectXrefPath
            : (projDir + widen((doc.target.exeName.empty() ? "workspace" : doc.target.exeName) + ".hxx"));
        app.projectXrefPath = xrefTarget;
        xref_save(app);
        doc.xrefFile = w2u(hx::make_project_rel_path(projDir, xrefTarget));
    }
    if (!app.projectStructPath.empty())
        doc.structFile = w2u(hx::make_project_rel_path(projDir, app.projectStructPath));
    if (app.trainerFile[0]) {
        std::wstring trPath = widen(app.trainerFile);
        if (trPath.find(L':') == std::wstring::npos && trPath.find(L'\\') == std::wstring::npos)
            trPath = exe_dir() + trPath;
        doc.trainerFile = w2u(hx::make_project_rel_path(projDir, trPath));
    }
    if (!app.traceLastPath.empty())
        doc.traceFiles.push_back(w2u(hx::make_project_rel_path(projDir, widen(app.traceLastPath))));
    for (size_t i = 0; i < app.snapshotFiles.size() && i < 8; ++i)
        doc.snapshots.push_back(app.snapshotFiles[i].name);

    if (app.disasmLast && app.target.attached()) {
        for (const auto& m : app.modules) {
            if (app.disasmLast >= m.base && app.disasmLast - m.base < m.size) {
                char lb[160];
                snprintf(lb, sizeof(lb), "%s+0x%llX", w2u(m.name).c_str(),
                         (unsigned long long)(app.disasmLast - m.base));
                doc.disasmLocation = lb;
                break;
            }
        }
    }

    for (const auto& w : app.watches) {
        if (doc.watches.size() >= hx::kMaxProjectWatches) break;
        hx::ProjectWatchEntry pe;
        pe.type = w.type;
        pe.label = w.label;
        pe.stale = true;
        pe.staleAbsAddr = w.addr;
        for (const auto& m : app.modules) {
            if (w.addr >= m.base && w.addr - m.base < m.size) {
                pe.module = w2u(m.name);
                pe.rva = w.addr - m.base;
                pe.stale = false;
                break;
            }
        }
        doc.watches.push_back(std::move(pe));
    }

    doc.autoAsmName = app.aaName;
    doc.autoAsmCode = app.aaCode;
    doc.luaCode = app.luaCode;
    doc.note = app.projectNote;
    doc.theme = app.theme;
    doc.hasTheme = true;

    std::string err;
    std::string text = hx::serialize_project(doc, &err);
    if (text.empty()) {
        app.addlog("project save refused: " + err);
        app.toast("project save failed - see Log");
        return false;
    }
    if (!hx::save_file(destPath, text, &err)) {
        app.addlog("project save failed: " + err);
        app.toast("project save failed - see Log");
        return false;
    }
    app.projectPath = destPath;
    app.projectTargetExe = doc.target.exeName;
    app.addlog("project saved: " + w2u(destPath));
    app.toast("project saved");
    return true;
}

static bool stage_open_project_file(App& app, const std::wstring& path) {
    std::string why;
    if (app_has_armed_state_for_project(app, why)) {
        app.addlog("project open refused: " + why);
        app.toast(why);
        return false;
    }
    std::string bytes, err;
    if (!hx::read_file(path, hx::kMaxProjectFileBytes, bytes, &err)) {
        app.addlog("project open failed: " + err);
        app.toast("project open failed - see Log");
        return false;
    }
    hx::ProjectDoc staged;
    if (!hx::parse_project(bytes, staged, &err)) {
        app.addlog("project parse refused: " + err);
        app.toast("invalid .hxproj file");
        return false;
    }
    if (app.target.attached() && !staged.target.exeName.empty() &&
        !app.attachedName.empty() && !process_name_equal(staged.target.exeName, hx::canonical_exe_name(app.attachedName))) {
        app.addlog("project open refused: workspace targets '" + staged.target.exeName +
                   "' but Studio is attached to '" + app.attachedName + "' - detach/switch target first");
        app.toast("target mismatch - detach first");
        return false;
    }

    app.projectPendingPath = path;
    app.projectPendingDoc = std::move(staged);
    app.projectBuildNotice.clear();
    if (app.target.attached()) {
        hx::project_build_matches(app.projectPendingDoc.target, capture_live_project_identity(app),
                                  &app.projectBuildNotice);
    } else {
        app.projectBuildNotice = "Studio is detached - annotations and module+RVA watches will bind once attached.";
    }
    app.projectConfirmOpen = true;
    return true;
}

static void commit_staged_project(App& app) {
    const std::wstring projDir = hx::project_dir_of(app.projectPendingPath);
    const hx::ProjectDoc& doc = app.projectPendingDoc;

    hx::XrefStore stagedXrefs;
    bool hasXrefs = false;
    std::wstring resolvedXref;
    if (!doc.xrefFile.empty()) {
        resolvedXref = hx::resolve_project_ref_path(projDir, widen(doc.xrefFile));
        std::string xbytes, xerr;
        if (hx::read_file(resolvedXref, hx::XrefStore::kMaxFileBytes, xbytes, nullptr)) {
            if (!hx::XrefStore::parse(xbytes, stagedXrefs, &xerr)) {
                app.addlog("project load refused: bad xref file (" + xerr + ")");
                app.toast("project xref file invalid");
                return;
            }
            hasXrefs = true;
        }
    }

    hx::TrainerDoc stagedTrainer;
    bool hasTrainer = false;
    std::wstring resolvedTrainer;
    if (!doc.trainerFile.empty()) {
        resolvedTrainer = hx::resolve_project_ref_path(projDir, widen(doc.trainerFile));
        std::string tbytes;
        if (hx::read_file(resolvedTrainer, 2u << 20, tbytes, nullptr)) {
            if (!hx::parse_trainer(tbytes, stagedTrainer)) {
                app.addlog("project load refused: malformed referenced trainer file");
                app.toast("referenced trainer file invalid");
                return;
            }
            hasTrainer = true;
        }
    }

    std::vector<hx::Cheat> stagedWatches;
    for (const auto& pw : doc.watches) {
        hx::Cheat w{};
        w.kind = 0;
        w.type = pw.type;
        w.freeze = false;
        snprintf(w.label, sizeof(w.label), "%s", pw.label.c_str());
        if (!pw.stale && !pw.module.empty() && app.target.attached()) {
            for (const auto& m : app.modules) {
                if (process_name_equal(w2u(m.name), pw.module)) {
                    w.addr = m.base + (uintptr_t)pw.rva;
                    break;
                }
            }
        }
        if (w.addr != 0) stagedWatches.push_back(std::move(w));
    }

    // Hard sanitization: NEVER auto-enable any cheat or watch.
    hx::sanitize_project_cheats(stagedTrainer.cheats, stagedWatches);

    app.projectPath = app.projectPendingPath;
    app.projectTargetExe = doc.target.exeName;
    app.projectXrefPath = resolvedXref;
    if (hasXrefs) {
        app.xrefs = std::move(stagedXrefs);
        app.xrefLoaded = true;
        app.xrefAutoLoad = false;
    }
    if (hasTrainer) {
        app.cheats = std::move(stagedTrainer.cheats);
        app.trainerTarget = stagedTrainer.target;
        copy_ui_text(app.trainerTitle, stagedTrainer.title);
        copy_ui_text(app.trainerFile, w2u(resolvedTrainer));
        app.hotkeysDirty = true;
    }
    if (!doc.structFile.empty()) {
        std::wstring sp = hx::resolve_project_ref_path(projDir, widen(doc.structFile));
        if (load_struct_layout(app, w2u(sp))) app.projectStructPath = sp;
    }
    app.watches = std::move(stagedWatches);
    if (!doc.disasmLocation.empty()) copy_ui_text(app.disasmAddr, doc.disasmLocation);
    if (!doc.autoAsmName.empty()) copy_ui_text(app.aaName, doc.autoAsmName);
    copy_ui_text(app.aaCode, doc.autoAsmCode);
    copy_ui_text(app.luaCode, doc.luaCode);
    copy_ui_text(app.projectNote, doc.note);

    if (doc.hasTheme && doc.theme != app.theme) {
        app.projectLoadedTheme = doc.theme;
        app.projectThemePromptOpen = true;
    }
    app.addlog("project loaded: " + w2u(app.projectPath) + " (all cheats/watches sanitized OFF)");
    if (!app.projectBuildNotice.empty()) app.addlog("project notice: " + app.projectBuildNotice);
    app.toast("project loaded");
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
    ImGui::SetNextWindowSizeConstraints(ImVec2(1280, 720), ImVec2(FLT_MAX, FLT_MAX));
    // The window itself never scrolls: the header and tab bar stay pinned, and
    // each tab page scrolls inside its own child. Previously the whole window
    // scrolled, so scrolling pushed the tab bar off-screen.
    ImGui::Begin("Hexforge##main", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoBringToFrontOnFocus |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    // Pure Insert while Studio is focused toggles the injected DX11 overlay completely.
    if (!ImGui::GetIO().WantTextInput && ImGui::IsKeyPressed(ImGuiKey_Insert, false) &&
        !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift && !ImGui::GetIO().KeyAlt &&
        app.rt.connected()) {
        std::string oerr;
        std::string ores = app.rt.call("overlayToggle", "null", oerr);
        const bool hidden = ores.find("\"hidden\":true") != std::string::npos;
        app.toast(hidden ? "overlay hidden (Insert)" : "overlay visible (Insert)");
    }
    // header
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.49f, 0.36f, 1.0f, 1.0f));
    ImGui::SetWindowFontScale(1.4f);
    ImGui::TextUnformatted("HEXFORGE");
    ImGui::SetWindowFontScale(1.0f);
    ImGui::PopStyleColor();
    ImGui::SameLine();
    ImGui::TextDisabled("%s  |  by %s", hx::kTagline, hx::kAuthor);

    // Measure the entire right-hand header cluster (status pills + .hxproj buttons)
    // so it right-aligns cleanly at every window width without clipping off-screen.
    const ImGuiStyle& st = ImGui::GetStyle();
    const char* elevTxt = hx::is_elevated() ? "ADMIN" : "not elevated";
    std::string targetTxt;
    if (app.target.is_static_pe() && app.staticPe)
        targetTxt = "STATIC PE: " + w2u(app.staticPe->name);
    else if (app.target.attached())
        targetTxt = "attached pid " + std::to_string(app.target.pid());
    else
        targetTxt = "not attached";
    std::string extraTxt;
    if (app.scanning.load()) {
        char buf[48];
        std::snprintf(buf, sizeof(buf), "| scanning %.0f%%", app.scanProgress.load() * 100.0f);
        extraTxt = buf;
    } else if (!app.cheats.empty()) {
        extraTxt = "| " + std::to_string(app.cheats.size()) + " cheats";
    }
    auto smallBtnW = [&](const char* lbl) -> float {
        return ImGui::CalcTextSize(lbl).x + st.FramePadding.x * 2.0f;
    };
    float rightW = ImGui::CalcTextSize(elevTxt).x;
    if (app.expertMode) rightW += st.ItemSpacing.x + ImGui::CalcTextSize("| EXPERT").x;
    rightW += st.ItemSpacing.x + ImGui::CalcTextSize(targetTxt.c_str()).x;
    if (!extraTxt.empty()) rightW += st.ItemSpacing.x + ImGui::CalcTextSize(extraTxt.c_str()).x;
    rightW += st.ItemSpacing.x + smallBtnW("Open .hxproj");
    rightW += st.ItemSpacing.x + smallBtnW("Save .hxproj");
    if (!app.projectPath.empty()) rightW += st.ItemSpacing.x + smallBtnW("Close project");

    const float leftEndX = ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + st.ItemSpacing.x * 2.0f;
    const float targetX = ImGui::GetWindowContentRegionMax().x - rightW;
    ImGui::SameLine(targetX > leftEndX ? targetX : leftEndX);

    ImGui::TextColored(hx::is_elevated() ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(1, 0.71f, 0.33f, 1),
                       "%s", elevTxt);
    if (app.expertMode) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(1, 0.45f, 0.3f, 1), "| EXPERT");
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Expert mode: dangerous features are pre-acknowledged.");
    }
    ImGui::SameLine();
    if (app.target.is_static_pe() && app.staticPe)
        ImGui::TextColored(ImVec4(0.21f, 0.88f, 0.82f, 1), "%s", targetTxt.c_str());
    else if (app.target.attached())
        ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1), "%s", targetTxt.c_str());
    else
        ImGui::TextDisabled("%s", targetTxt.c_str());
    if (!extraTxt.empty()) {
        ImGui::SameLine();
        if (app.scanning.load())
            ImGui::TextColored(ImVec4(0.3f, 0.66f, 1.0f, 1), "%s", extraTxt.c_str());
        else
            ImGui::TextDisabled("%s", extraTxt.c_str());
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Open .hxproj")) {
        std::string p = pick_file(false, L"HexForge Workspace (*.hxproj)\0*.hxproj\0All\0*.*\0", L"hxproj");
        if (!p.empty()) stage_open_project_file(app, widen(p));
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open a .hxproj session workspace (ADR-051).");
    ImGui::SameLine();
    if (ImGui::SmallButton("Save .hxproj")) {
        std::wstring defName = !app.attachedName.empty()
            ? widen(hx::canonical_exe_name(app.attachedName) + ".hxproj") : L"workspace.hxproj";
        std::string p = pick_file(true, L"HexForge Workspace (*.hxproj)\0*.hxproj\0All\0*.*\0", L"hxproj", defName.c_str());
        if (!p.empty()) save_project_file(app, widen(p));
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Save session references and editor buffers to a .hxproj workspace.");
    if (!app.projectPath.empty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Close project")) {
            app.projectPath.clear();
            app.projectXrefPath.clear();
            app.projectTargetExe.clear();
            app.addlog("project workspace closed");
            app.toast("project closed");
        }
    }
    if (!app.projectCliPath.empty()) {
        std::wstring cliP = std::move(app.projectCliPath);
        app.projectCliPath.clear();
        stage_open_project_file(app, cliP);
    }
    if (app.projectConfirmOpen) {
        ImGui::OpenPopup("Load Workspace (.hxproj)");
        app.projectConfirmOpen = false;
    }
    if (ImGui::BeginPopupModal("Load Workspace (.hxproj)", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        const auto& pd = app.projectPendingDoc;
        ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "Load %s", w2u(app.projectPendingPath).c_str());
        ImGui::Separator();
        ImGui::Text("Target: %s", pd.target.exeName.empty() ? "(unspecified)" : pd.target.exeName.c_str());
        ImGui::TextDisabled("References: xref=%s | struct=%s | trainer=%s | watches=%zu",
                            pd.xrefFile.empty() ? "none" : pd.xrefFile.c_str(),
                            pd.structFile.empty() ? "none" : pd.structFile.c_str(),
                            pd.trainerFile.empty() ? "none" : pd.trainerFile.c_str(),
                            pd.watches.size());
        if (!app.projectBuildNotice.empty()) {
            ImGui::Spacing();
            ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "%s", app.projectBuildNotice.c_str());
        }
        ImGui::Spacing();
        ImGui::TextDisabled("All loaded cheats and watches start OFF (never auto-enabled).");
        ImGui::Separator();
        if (ImGui::Button("Cancel", ImVec2(110, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
            ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (ui_primary_button("Load Workspace", ImVec2(140, 0))) {
            commit_staged_project(app);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (app.projectThemePromptOpen) {
        ImGui::OpenPopup("Switch Workspace Theme?");
        app.projectThemePromptOpen = false;
    }
    if (ImGui::BeginPopupModal("Switch Workspace Theme?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextWrapped("This workspace was authored in %s. Switch Studio's active theme to match?",
                           hx::theme_of(app.projectLoadedTheme).name);
        ImGui::Separator();
        if (ImGui::Button("Keep current", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
            ImGui::CloseCurrentPopup();
        ImGui::SameLine();
        if (ui_primary_button("Switch theme", ImVec2(120, 0))) {
            app.theme = app.projectLoadedTheme;
            hx::apply_theme(app.theme);
            save_settings(app);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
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

    draw_targets(app);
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
                ImGui::BeginChild(name, ImVec2(0, 0), false, ImGuiWindowFlags_HorizontalScrollbar);
                draw(app);
                ImGui::EndChild();
                ImGui::EndTabItem();
            }
        };
        page("Scanner", 0, draw_scanner_tab);
        {
            ImGuiTabItemFlags trFlags = app.gotoTrainer ? ImGuiTabItemFlags_SetSelected : tabFlags("Trainer");
            page("Trainer", trFlags, draw_trainer_tab);
            app.gotoTrainer = false;
        }
        page("Watch", 0, draw_watch_tab);
        page("Pointer Scan", tabFlags("Pointer Scan"), drawPointerScan);
        page("Find Writes", tabFlags("Find Writes"), drawFindWrites);
        page("Disasm", tabFlags("Disasm"), draw_disasm_tab);
        page("Auto Asm", tabFlags("Auto Asm"), draw_autoasm_tab);
        page("Hex", tabFlags("Hex"), draw_hex_tab);
        page("Struct", tabFlags("Struct"), draw_struct_tab);
        page("Snapshots", tabFlags("Snapshots"), draw_snapshot_tab);
        page("Cluster", tabFlags("Cluster"), draw_cluster_tab);
        page("Trace", tabFlags("Trace"), draw_trace_tab);
        page("Memory Map", 0, draw_memorymap_tab);
        page("Modules", 0, draw_modules_tab);
        page("Runtime", tabFlags("Runtime"), draw_runtime_tab);
        page("Settings", 0, draw_settings_tab);
        page("Help", 0, draw_help_tab);
        page("Log", 0, draw_log_tab);
        ImGui::EndTabBar();
    }
    ImGui::EndChild();

    draw_toasts(app);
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
            auto has_orig = [&] {
                uint8_t bytes[6] = {};
                return t.read(site, bytes, sizeof(bytes)) && memcmp(bytes, orig, sizeof(orig)) == 0;
            };
            check(!ok && !res.ok && res.error.find("not in an enumerated") != std::string::npos &&
                  act.restore.empty() && act.allocs.empty() && has_orig(),
                  "asm_enable: private scratch origins are refused by the verified publisher");

            // The supported raw-detour path still copies original instructions into
            // a cave, publishes a detour, and restores exact bytes; exercise it on a
            // sequence that decodes as a real leaf.
            const uint8_t leaf[6] = {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3}; // mov eax,1; ret
            check(t.write(site, leaf, sizeof(leaf)), "raw-detour fixture seeds a leaf function");
            hx::ReplaceResult rep = hx::replace_instructions(t, site, "add eax, 1", true);
            check(rep.ok, std::string("raw detour installs a cave") + (rep.ok ? "" : ": " + rep.error));
            if (rep.ok) {
                uint8_t patched[5] = {};
                check(t.read(site, patched, sizeof(patched)) && patched[0] == 0xE9,
                      "raw detour writes an E9 entry jump");
                check(hx::revert_replacement(t, rep), "raw detour reverts");
                uint8_t after[6] = {};
                check(t.read(site, after, sizeof(after)) && memcmp(after, leaf, sizeof(leaf)) == 0,
                      "raw detour revert restores exact original bytes");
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
            check(!hx::asm_enable(t, "[ENABLE]\n0x140001000:\nassert(0x10000, 90)\n", "assert", act, res) &&
                  res.error.find("assertion spans an unreadable") != std::string::npos,
                  "assert directives are enforced and unreadable evidence is refused");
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
                    check(!armed && perr.find("not in an enumerated") != std::string::npos &&
                          !back.cheats[0].rtApplied && !hx::code_cheat_owns_memory(back.cheats[0]),
                          "kind=2 cheat refuses private scratch origins at admission");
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
            auto admission_only = [&](const std::string& source, const std::string& what) {
                bool accepted = hx::asm_enable(t, source, what, act, res, true);
                check(!accepted && res.error.find("not in an enumerated") != std::string::npos &&
                      act.allocs.empty() && act.restore.empty() && unchanged(),
                      what + " assembles and is refused only at admission");
            };
            auto refused = [&](const std::string& source, const std::string& what) {
                bool accepted = hx::asm_enable(t, source, what, act, res);
                check(!accepted && !res.error.empty() && act.allocs.empty() && act.restore.empty() && unchanged(),
                      what + " is refused without writes or retained ownership");
            };

            std::string exact = origin + "nop\n//";
            exact.resize(hx::kMaxAsmSource, 'x');
            check(!hx::asm_enable(t, exact, "source boundary", act, res, true) &&
                  res.error.find("source budget") == std::string::npos &&
                  act.allocs.empty() && act.restore.empty() && unchanged(),
                  "the exact 1 MiB source boundary is accepted by the source check and refused only at admission");
            reject(exact + 'x', "the source budget plus one is refused");
            std::string lineBoundary = "alloc(newmem, 65536)\nnewmem:\n";
            for (size_t i = 0; i < hx::kMaxAsmLines - 2; ++i) lineBoundary += "nop\n";
            check(!hx::asm_enable(t, lineBoundary, "line boundary", act, res, true) &&
                  res.error.find("line budget") == std::string::npos &&
                  act.allocs.empty() && unchanged(),
                  "the exact line budget is accepted by the line check and refused only at admission");
            reject(lineBoundary + "nop\n", "the physical line budget plus one is refused");
            std::string expanded = cave + "newmem:\n";
            for (size_t i = 0; i < hx::kMaxAsmLines / 15 + 1; ++i) expanded += "pushad\n";
            reject(expanded, "macro expansion is bounded before allocating caves");

            std::string reserved;
            for (int i = 0; i < 4; ++i) reserved += "alloc(mem" + std::to_string(i) + ", 16777216)\n";
            check(!hx::asm_enable(t, reserved + origin + "nop\n", "reservation boundary", act, res, true) &&
                  res.error.find("64 MiB") == std::string::npos &&
                  res.error.find("reservation budget") == std::string::npos &&
                  act.allocs.empty() && unchanged(),
                  "the exact 64 MiB reservation boundary is accepted and refused only at admission");
            reject(reserved + "alloc(excess, 1)\n" + origin + "nop\n",
                   "page-rounded aggregate cave reservations cannot exceed the budget");

            refused(cave + origin + "jmp newmem\nnewmem:\nret\n",
                    "an exact-fit cave on a private origin");
            refused(origin + "db 90 C3\n" + address(site + 2) + ":\ndb CC 90\n",
                    "adjacent patches on private origins");
            refused(address(site + 2) + ":\ndb CC 90\n" + origin + "db 90 C3\n",
                    "reverse-ordered patches on private origins");

            // Expression parsing is proved by reaching admission; the assembled
            // machine effect is checked directly in the scratch page because the
            // restricted publisher refuses to install at a private origin.
            admission_only("define(OFF, -0x10)\n" + origin + "mov eax, [rcx-OFF]\nret\n",
                           "a negative-offset expression");
            admission_only("define(OFF, -0x10)\n" + origin + "mov eax, 5+OFF\nret\n",
                           "a negative-symbol addition expression");
            admission_only("define(OFF, -0x10)\n" + origin + "mov eax, 2*OFF\nret\n",
                           "a negative-symbol multiplication expression");
            admission_only(origin + "dq 0x10 + 1\n", "a spaced data expression");
            admission_only("define(X, -1)\n" + origin + "DB X 90\n", "an uppercase signed byte list");
            auto run_bytes = [&](const std::string& source, uintptr_t at, std::vector<uint8_t>& out) {
                t.write(site, seed, sizeof(seed));
                hx::AsmResult ar;
                if (!hx::asm_block(source, at, out, ar) || out.empty() || !t.write(at, out.data(), out.size())) return false;
                return true;
            };
            std::vector<uint8_t> built;
            check(run_bytes("mov rax, -1\nret\n", site, built) && ((int64_t (*)(void))site)() == -1,
                  "negative constants remain distinct from unsigned addresses");
            check(run_bytes("mov rax, -0x8000000000000000\nret\n", site, built) &&
                  ((int64_t (*)(void))site)() == INT64_MIN,
                  "signed definitions preserve exact qword bit patterns");
            check(run_bytes("mov eax, -1\nret\n", site, built) && ((int (*)(void))site)() == -1,
                  "negative immediate arithmetic still executes correctly");
            alignas(8) uint8_t object[64] = {};
            int32_t before = 17, after = 42;
            memcpy(object + 0x10, &before, sizeof(before));
            memcpy(object + 0x30, &after, sizeof(after));
            check(run_bytes("mov eax, [rcx+0x10]\nret\n", site, built) &&
                  ((int (*)(void*))site)(object + 0x20) == 42,
                  "subtracting a negative symbol reads the positive memory offset");
            check(run_bytes("mov eax, 0x11\nret\n", site, built) && ((int (*)(void))site)() == 0x11,
                  "spaced expression arithmetic produces the expected immediate");
            check(run_bytes("mov al, -1\nret\n", site, built) && built.size() >= 3 && built[1] == 0xFF,
                  "uppercase signed byte immediates remain valid");
            check(run_bytes("mov eax, -11\nret\n", site, built) && ((int (*)(void))site)() == -11,
                  "adding a negative symbol preserves immediate arithmetic");
            check(run_bytes("mov eax, -32\nret\n", site, built) && ((int (*)(void))site)() == -32,
                  "multiplying a negative symbol preserves its sign");
            t.write(site, seed, sizeof(seed));
            hx::ActiveScript owned;
            owned.pid = t.pid();
            owned.sessionID = t.pin_session().identity();
            owned.name = "existing owner";
            owned.restore.push_back({site, std::vector<uint8_t>(seed, seed + sizeof(seed))});
            check(!hx::asm_enable(t, origin + "nop\n", "replacement", owned, res) &&
                  owned.name == "existing owner" && owned.restore.size() == 1 && unchanged(),
                  "Enable cannot overwrite an output record that still owns undo state");
            hx::asm_disable(t, owned);
            std::string undoError;
            check(!hx::asm_disable(t, owned, &undoError) && owned.restore.size() == 1 &&
                  undoError.find("uncertified") != std::string::npos,
                  "uncertified byte undo is refused and retained");
            owned.restore.clear();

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
                  error.find("restricted verified publisher") != std::string::npos,
                  "NOP patches are refused by the restricted verified publisher before scanning or writing");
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
        std::string undoError;
        check(!hx::apply_patch_cheat(t, applied, false, &undoError) && site == 0xCC && applied.rtApplied &&
              undoError.find("uncertified NOP undo") != std::string::npos,
              "NOP Disable refuses to replay uncertified live bytes and retains ownership");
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
            check(recommitted && !hx::asm_disable(t, act, &error) &&
                  error.find("uncertified") != std::string::npos &&
                  !act.restore.empty() && !act.allocs.empty(),
                  "uncertified Disable remains refused after the page is restored and retains ownership");
            act.restore.clear();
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
        ui.scanThread = std::thread([] {});
        const auto worker = ui.scanThread.get_id();
        auto unchanged_scan = [&] {
            return !ui.scanning.load() && ui.scanThread.joinable() && ui.scanThread.get_id() == worker &&
                   ui.scanType == 4 && ui.scanCompare == 3 && std::string(ui.scanValue) == "19" &&
                   ui.scanStatus == "kept scan status" && ui.scanPage == 7 && ui.scanCancel.load() &&
                   ui.scanProgress.load() == 0.375f && ui.hasScanned &&
                   ui.target.scan_type() == hx::ScanType::I64 && ui.target.result_count() == 0;
        };
        for (const char* input : {"", "12junk", "1.5", "9007199254740993.0", "9223372036854775808",
                                  "-9223372036854775809", "0x8000000000000000"}) {
            bool started = start_first_scan(ui, false, 3, input);
            if (started && ui.scanThread.joinable()) ui.scanThread.join();
            check(!started && unchanged_scan(),
                  "Scanner invalid First Scan input leaves type, text, worker, page and cancel state unchanged");
            started = start_next_scan(ui, 0, input);
            if (started && ui.scanThread.joinable()) ui.scanThread.join();
            check(!started && unchanged_scan(),
                  "Scanner invalid Exact Next Scan uses recorded int64 type, not the changed float selector");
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
            hx::Cheat frozen;
            frozen.kind = 0;
            frozen.freeze = true;
            snprintf(frozen.value, sizeof(frozen.value), "1");
            closing.cheats.push_back(std::move(frozen));
            closing.patches.push_back({site, {originals[0]}, "close retry fixture"});
            closing.patches.push_back({site + page, {originals[1]}, "close retry fixture page 1"});
            closing.patches.push_back({site + 2 * page, {originals[2]}, "close retry fixture page 2"});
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

// The headless suite walks deep fixture call chains (backend admission, native
// debugger cycles, trainer lifetime). Release frames fit the default 1 MiB
// stack, but Debug frames do not: the suite died with an access violation in
// ntdll at the same point every run. Give the suite its own thread with a
// generous stack so the same code is exercised in both configurations.
namespace {
constexpr SIZE_T kSelftestStack = 32u * 1024u * 1024u;

struct SelftestRun {
    int result = 1;
};

DWORD WINAPI selftest_thread(void* param) {
    auto* run = static_cast<SelftestRun*>(param);
    run->result = run_selftest();
    return 0;
}

int run_selftest_big_stack() {
    SelftestRun run;
    HANDLE thread = CreateThread(nullptr, kSelftestStack, selftest_thread, &run, 0, nullptr);
    if (!thread) return 1;
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    return run.result;
}
} // namespace

// ── entry point ──────────────────────────────────────────────────────────────
int APIENTRY wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    install_logging();

    if (wcsstr(GetCommandLineW(), L"--selftest")) return run_selftest_big_stack();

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

    RECT wa = {0, 0, 1920, 1080};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int workW = (int)(wa.right - wa.left);
    const int workH = (int)(wa.bottom - wa.top);
    const int initW = (std::min)(1560, (std::max)(1100, workW - 40));
    const int initH = (std::min)(920,  (std::max)(740,  workH - 40));
    const int initX = (int)wa.left + (std::max)(0, (workW - initW) / 2);
    const int initY = (int)wa.top  + (std::max)(0, (workH - initH) / 2);

    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, L"Hexforge", WS_OVERLAPPEDWINDOW,
                                initX, initY, initW, initH, nullptr, nullptr, hInst, nullptr);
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
    hx::load_ui_fonts();
    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_ctx);

    App app;
    g_app = &app;
    load_settings(app);
    app.snapshotRefreshList = true;
    hx::apply_theme(app.theme);
    hx::enable_debug_privilege();
    app.refreshProcs();
    // Optional --project <path> CLI argument (ADR-051).
    {
        int argc = 0;
        LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
        if (argv) {
            for (int i = 1; i + 1 < argc; ++i) {
                if (wcscmp(argv[i], L"--project") == 0 && argv[i + 1][0]) {
                    app.projectCliPath = argv[i + 1];
                    break;
                }
            }
            LocalFree(argv);
        }
    }
    app.addlog("Hexforge ready. Rights: " + std::string(hx::is_elevated() ? "elevated" : "standard"));
    RegisterHotKey(g_hwnd, HK_STUDIO_FRONT, MOD_CONTROL | MOD_SHIFT | MOD_NOREPEAT, VK_INSERT);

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

        // Event-driven idle pacing: skip DX11 rendering when minimized and cap
        // background repainting when unfocused, waking immediately on any input.
        const bool busyWork = app.scanning.load() || app.ptrScanning.load() ||
                              app.ptrRevalidating.load() || app.aaRunning.load() ||
                              app.vehWatchRunning || app.watch.pending();
        if (IsIconic(hwnd)) {
            if (app.target.attached() && !hx::debugger_process_reserved(app.target.pid())) {
                tick_trainer(app);
                for (auto& w : app.watches)
                    if (w.freeze) apply_freeze(app, w);
            }
            if (app.rt.connected()) overlay_poll_toggles(app);
            MsgWaitForMultipleObjects(0, nullptr, FALSE, busyWork ? 16 : 50, QS_ALLINPUT);
            continue;
        }
        if (!busyWork && GetForegroundWindow() != hwnd) {
            MsgWaitForMultipleObjects(0, nullptr, FALSE, 33, QS_ALLINPUT);
        }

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
    UnregisterHotKey(g_hwnd, HK_STUDIO_FRONT);

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    CleanupDeviceD3D();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, hInst);
    return 0;
}
