/*
 * umf_init.c — Framework lifecycle + shared runtime state
 *
 * Owns the two process-global objects the rest of the runtime shares:
 *   - g_trampoline_pool : proximity trampoline allocator
 *   - g_mitigations     : detected process security mitigations
 *
 * umf_init() runs the mandatory pre-flight checks (Windows floor,
 * anti-cheat refusal), detects mitigations, and brings up the hook
 * subsystems. It does NOT initialise logging — the host/proxy owns the
 * log destination and must call umf_log_init() first.
 */

#include "umf/umf.h"
#include "core/hooks/umf_veh_watch.h"
#include <tlhelp32.h>

/* ── Shared runtime state (declared extern in umf.h) ── */
UmfTrampolinePool   g_trampoline_pool;
UmfMitigationStatus g_mitigations;

static bool g_umf_initialized = false;

bool umf_init(void) {
    if (g_umf_initialized) {
        UMF_WARN("umf_init() called twice — ignoring");
        return true;
    }

    UMF_INFO("UMF v%s initializing...", UMF_VERSION_STRING);

    /* 1. Windows version floor (§14) */
    if (!umf_check_minimum_version()) {
        UMF_ERROR("Windows version below minimum — aborting init");
        return false;
    }

    /* 2. Anti-cheat refusal (§13) — never inject into protected processes */
    if (umf_check_anticheat()) {
        UMF_ERROR("Anti-cheat detected — refusing to initialize");
        return false;
    }

    /* 3. Detect active mitigations (§7, §9) — drives strategy selection */
    umf_detect_all_mitigations(&g_mitigations);

    /* 4. Bring up hook subsystems */
    umf_trampoline_pool_init(&g_trampoline_pool);
    umf_hook_registry_init();

    /* 5. Watch for module unloads so hooks never jump into freed code */
    umf_dll_watchdog_start();

    /* 6. Start the Studio IPC server (named pipe) */
    umf_ipc_start();

    g_umf_initialized = true;
    UMF_INFO("UMF initialized successfully");
    return true;
}

void umf_shutdown(void) {
    if (!g_umf_initialized) return;

    UMF_INFO("UMF shutting down...");
    umf_ipc_stop();
    umf_dll_watchdog_stop();
    umf_trampoline_pool_destroy(&g_trampoline_pool);
    g_umf_initialized = false;
    UMF_INFO("UMF shutdown complete");
}

/* Minimal DLL entry — the framework is initialised explicitly via
 * umf_init(), not from the loader lock. We only opt out of per-thread
 * attach/detach callbacks we do not use. */
BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID reserved) {
    (void)reserved;
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
    }
    return TRUE;
}

/* Exported bootstrap for injection. The external tool runs this in a remote
 * thread (CreateRemoteThread) right after LoadLibrary, so an injected runtime
 * initialises itself — logging + IPC pipe server — with no dedicated host.
 * Signature matches LPTHREAD_START_ROUTINE so it can be a thread entry point. */
UMF_API DWORD WINAPI umf_runtime_start(LPVOID param) {
    (void)param;
    umf_log_init(NULL);   /* default log dir (next to this module) */
    umf_init();           /* pre-flight + start the IPC pipe server */
    if (!umf_ipc_is_running()) umf_ipc_start();
    umf_overlay_dx11_auto_init();
    return 0;
}

/* ── Fail-closed runtime deactivate & verified unload (ADR-052) ──────────── */

bool umf_runtime_veh_ever_registered(void) {
    return umf_veh_watch_ever_registered();
}

int umf_runtime_armed_summary(char* out_reason, size_t out_size) {
    UmfHookInfo hooks[128];
    int reg_count = umf_hook_list(hooks, 128);
    int installed_hooks = 0;
    for (int i = 0; i < reg_count; i++) {
        if (hooks[i].installed) installed_hooks++;
    }
    char lua_detail[160] = {0};
    int lua_armed = umf_lua_armed_count(lua_detail, sizeof(lua_detail));
    int trace_armed = umf_trace_active() ? 1 : 0;
    int hwbp_armed = umf_hwbp_active_count();
    int veh_armed = umf_veh_watch_active() ? 1 : 0;
    int total = installed_hooks + lua_armed + trace_armed + hwbp_armed + veh_armed;
    if (out_reason && out_size > 0) {
        if (total == 0) {
            out_reason[0] = '\0';
        } else {
            snprintf(out_reason, out_size,
                     "%d armed (%d registry hook(s), %d trace, %d hwbp, %d veh-watch%s%s)",
                     total, installed_hooks, trace_armed, hwbp_armed, veh_armed,
                     lua_detail[0] ? ", " : "", lua_detail);
        }
    }
    return total;
}

static bool any_other_thread_rip_in_module(uintptr_t mod_base, size_t mod_size) {
    DWORD self_pid = GetCurrentProcessId();
    DWORD self_tid = GetCurrentThreadId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return true; /* fail closed */

    bool inside = false;
    THREADENTRY32 te;
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID != self_pid || te.th32ThreadID == self_tid)
                continue;
            HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
            if (!th) continue;
            if (SuspendThread(th) != (DWORD)-1) {
                CONTEXT ctx;
                memset(&ctx, 0, sizeof(ctx));
                ctx.ContextFlags = CONTEXT_CONTROL;
                if (GetThreadContext(th, &ctx)) {
#if defined(_M_X64) || defined(__x86_64__)
                    uintptr_t rip = (uintptr_t)ctx.Rip;
#else
                    uintptr_t rip = (uintptr_t)ctx.Eip;
#endif
                    if (rip >= mod_base && rip - mod_base < mod_size) {
                        inside = true;
                    }
                }
                ResumeThread(th);
            }
            CloseHandle(th);
        } while (!inside && Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return inside;
}

static volatile LONG g_unload_in_progress = 0;

static DWORD WINAPI runtime_deactivate_worker(LPVOID param) {
    bool allow_stage_b = (param != NULL);

    /* Let the JSON-RPC response drain to Studio before closing the pipe. */
    Sleep(40);

    /* Stage A (always safe): stop IPC, shut down Lua, quiesce overlay, stop watchdog. */
    umf_ipc_stop();
    umf_lua_shutdown();
    bool overlay_drained = umf_overlay_dx11_quiesce(500);
    umf_overlay_model_clear();
    umf_dll_watchdog_stop();

    /* Reclaim any PENDING_FREE trampoline slots (ADR-011 1s grace + RIP check)
     * before deciding whether Stage B unload is provably safe. */
    if (allow_stage_b && umf_trampoline_pool_has_live_slots(&g_trampoline_pool)) {
        for (int gc_try = 0; gc_try < 12; ++gc_try) {
            umf_trampoline_gc(&g_trampoline_pool);
            if (!umf_trampoline_pool_has_live_slots(&g_trampoline_pool)) break;
            Sleep(110);
        }
    }

    if (!allow_stage_b || !overlay_drained || umf_runtime_veh_ever_registered() ||
        umf_runtime_armed_summary(NULL, 0) > 0 ||
        umf_trampoline_pool_has_live_slots(&g_trampoline_pool)) {
        UMF_INFO("Runtime deactivated (Stage A complete; DLL remains mapped until process exit)");
        InterlockedExchange(&g_unload_in_progress, 0);
        return 0;
    }

    /* Stage B (verified unload): verify no live thread RIP is inside our image. */
    HMODULE hMod = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                            (LPCWSTR)(const void*)&umf_runtime_start, &hMod) || !hMod) {
        InterlockedExchange(&g_unload_in_progress, 0);
        return 0;
    }

    /* Read SizeOfImage from our own PE header. */
    uintptr_t mod_base = (uintptr_t)hMod;
    size_t mod_size = 0;
    const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)mod_base;
    if (dos->e_magic == IMAGE_DOS_SIGNATURE && dos->e_lfanew > 0 && dos->e_lfanew < 4096) {
        const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(mod_base + (size_t)dos->e_lfanew);
        if (nt->Signature == IMAGE_NT_SIGNATURE) mod_size = nt->OptionalHeader.SizeOfImage;
    }

    if (!mod_size || any_other_thread_rip_in_module(mod_base, mod_size)) {
        UMF_WARN("Runtime Stage B unload deferred: another thread RIP is inside module image");
        FreeLibrary(hMod); /* balance GetModuleHandleExW */
        InterlockedExchange(&g_unload_in_progress, 0);
        return 0;
    }

    umf_trampoline_pool_destroy(&g_trampoline_pool);
    g_umf_initialized = false;
    UMF_INFO("Runtime Stage B verified unload executing FreeLibraryAndExitThread");

    /* Drop the extra ref from GetModuleHandleExW (refcount 2 -> 1), then
     * atomically drop the final ref (1 -> 0) and exit this thread. */
    FreeLibrary(hMod);
    FreeLibraryAndExitThread(hMod, 0);
    return 0;
}

void umf_runtime_begin_deactivate_and_unload(bool allow_stage_b) {
    if (InterlockedCompareExchange(&g_unload_in_progress, 1, 0) != 0) return;
    HANDLE th = CreateThread(NULL, 0, runtime_deactivate_worker,
                             allow_stage_b ? (LPVOID)(uintptr_t)1 : NULL, 0, NULL);
    if (th) {
        CloseHandle(th);
    } else {
        InterlockedExchange(&g_unload_in_progress, 0);
    }
}
