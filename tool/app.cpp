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
#include "app_selftest.hpp"
#include "ptrmap_io.hpp"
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

bool prepare_app_close() noexcept;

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

App* g_app = nullptr;
HWND g_hwnd = nullptr;
static const int HK_BASE = 0xB000;

bool prepare_app_close() noexcept {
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
    app.ctValCancel = true;
    if (app.ctValThread.joinable()) app.ctValThread.join();
    app.snapshotCancel = true;
    if (app.snapshotThread.joinable()) app.snapshotThread.join();
    if (app.symThread.joinable()) app.symThread.join();
    app.modStringCancel = true;
    if (app.modStringThread.joinable()) app.modStringThread.join();
    app.clusterCancel = true;
    if (app.clusterThread.joinable()) app.clusterThread.join();
    app.ctValCancel = true;
    if (app.ctValThread.joinable()) app.ctValThread.join();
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
void prepare_ptr_cache(const hx::Target& target, const std::vector<hx::PtrChain>& chains,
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
    app.ctValCancel = true;
    if (app.ctValThread.joinable()) app.ctValThread.join();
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
