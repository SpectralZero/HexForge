/*
 * umf_veh_watch.c — Opt-in in-process VEH + DR0 Find Writes (ADR-053).
 *
 * Design invariants:
 *   1. Permanent VEH registered once via AddVectoredExceptionHandler(1, ...);
 *      NEVER removed on vehWatchStop (avoids late kernel-queued #DB crash).
 *      Because the VEH remains registered, Stage B DLL unload refuses cleanly
 *      once a VEH watch has ever been started in this process.
 *   2. Zero locks, zero heap allocations, zero logging, zero CRT calls inside
 *      the VEH handler. Owns ONLY EXCEPTION_SINGLE_STEP with (Dr6 & 1) and
 *      owned DR0 slot; forwards everything else via EXCEPTION_CONTINUE_SEARCH.
 *   3. Dedicated sweep worker (15 ms interval) tracks armed threads by
 *      HANDLE + TID, skips GetCurrentThreadId(), saves each thread's exact
 *      pre-arm Dr0/Dr7 baseline, refuses threads with (Dr7 & 3) != 0, and
 *      holds NO locks while any thread is suspended.
 *   4. Stop restores each thread's exact saved Dr0/Dr7 baseline and clears
 *      Dr6.B0 with readback verification, then enters a bounded draining state
 *      so any late #DB is acknowledged cleanly.
 */

#include "umf_veh_watch.h"
#include "umf/umf.h"
#include "umf/umf_dr_slots.h"

#include <tlhelp32.h>
#include <stdio.h>
#include <string.h>

#define VEH_STATE_IDLE     0
#define VEH_STATE_ARMED    1
#define VEH_STATE_DRAINING 2

#define MAX_ARMED_THREADS  512

typedef struct {
    HANDLE   handle;
    DWORD    tid;
    uint64_t orig_dr0;
    uint64_t orig_dr7;
    bool     used;
} ArmedThread;

/* ── Handler-visible atomics & lock-free hit table ── */
static volatile LONG      g_veh_state           = VEH_STATE_IDLE;
static volatile LONG      g_veh_ever_registered = 0;
static volatile ULONG64   g_watch_addr          = 0;
static volatile ULONG64   g_last_watch_addr     = 0;
static volatile ULONGLONG g_drain_until_tick    = 0;

static UmfVehHit          g_hits[UMF_VEH_WATCH_MAX_HITS];
static volatile LONG      g_hit_count           = 0;
static volatile LONG      g_hit_spin            = 0; /* tiny try-spin only for slot insert, never blocks */
static volatile LONG64    g_dropped             = 0;

/* ── Sweep worker state (owned by start/stop + sweep thread) ── */
static CRITICAL_SECTION   g_ctrl_cs;
static INIT_ONCE          g_ctrl_once           = INIT_ONCE_STATIC_INIT;
static PVOID              g_veh_handle          = NULL;
static HANDLE             g_sweep_thread        = NULL;
static DWORD              g_ctrl_tid            = 0;
static volatile LONG      g_sweep_stop          = 0;
static size_t             g_watch_size          = 4;
static bool               g_watch_on_write      = true;
static ArmedThread        g_armed[MAX_ARMED_THREADS];

static BOOL CALLBACK init_ctrl_cs(PINIT_ONCE o, PVOID p, PVOID* c) {
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&g_ctrl_cs);
    return TRUE;
}

static void ctrl_lock(void) {
    InitOnceExecuteOnce(&g_ctrl_once, init_ctrl_cs, NULL, NULL);
    EnterCriticalSection(&g_ctrl_cs);
}

static void ctrl_unlock(void) {
    LeaveCriticalSection(&g_ctrl_cs);
}

/* SEH-guarded 4-qword stack snapshot on the faulting thread (zero alloc/lock). */
static uint32_t capture_stack_safe(uint64_t rsp, uint64_t out[4]) {
    out[0] = out[1] = out[2] = out[3] = 0;
    if (rsp < 0x10000ULL) return 0;
    uint32_t got = 0;
    __try {
        const uint64_t* sp = (const uint64_t*)(uintptr_t)rsp;
        for (uint32_t i = 0; i < 4; ++i) {
            out[i] = sp[i];
            got = i + 1;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        /* Keep whatever qwords were safely read before the unmapped boundary. */
    }
    return got;
}

/* ── Permanent first-chance VEH handler (zero alloc, zero CRT, zero blocking) ── */
static LONG CALLBACK veh_watch_handler(EXCEPTION_POINTERS* ep) {
    if (!ep || !ep->ExceptionRecord || !ep->ContextRecord)
        return EXCEPTION_CONTINUE_SEARCH;
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP)
        return EXCEPTION_CONTINUE_SEARCH;

    CONTEXT* ctx = ep->ContextRecord;
    /* Own ONLY DR6.B0 (slot 0). Forward TF/BS/BT/BD and DR1-DR3 untouched. */
    if ((ctx->Dr6 & 1ULL) == 0)
        return EXCEPTION_CONTINUE_SEARCH;

    LONG state = InterlockedCompareExchange(&g_veh_state, 0, 0);
    if (state == VEH_STATE_IDLE)
        return EXCEPTION_CONTINUE_SEARCH;

    if (state == VEH_STATE_DRAINING) {
        /* Acknowledge late kernel-queued #DB for our last watched address. */
        if (GetTickCount64() <= (ULONGLONG)InterlockedCompareExchange64((volatile LONG64*)&g_drain_until_tick, 0, 0) &&
            (ctx->Dr0 == g_last_watch_addr || ctx->Dr0 == 0)) {
            ctx->Dr6 &= ~1ULL;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
        return EXCEPTION_CONTINUE_SEARCH;
    }

    /* STATE_ARMED: verify DR0 matches our watched address so we never swallow
     * another component's DR0 breakpoint. */
    ULONG64 want = (ULONG64)InterlockedCompareExchange64((volatile LONG64*)&g_watch_addr, 0, 0);
    if (!want || ctx->Dr0 != want)
        return EXCEPTION_CONTINUE_SEARCH;

    /* Acknowledge DR6.B0 (do NOT set RF for data watchpoints). */
    ctx->Dr6 &= ~1ULL;

#if defined(_M_X64) || defined(__x86_64__)
    uint64_t rip = ctx->Rip;
    DWORD    tid = GetCurrentThreadId();

    /* Bounded non-blocking try-spin so faulting threads never deadlock. */
    bool locked = false;
    for (int spin = 0; spin < 64; ++spin) {
        if (InterlockedCompareExchange(&g_hit_spin, 1, 0) == 0) {
            locked = true;
            break;
        }
        YieldProcessor();
    }
    if (!locked) {
        InterlockedIncrement64(&g_dropped);
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    LONG n = g_hit_count;
    bool coalesced = false;
    for (LONG i = 0; i < n; ++i) {
        if (g_hits[i].rip == rip && g_hits[i].tid == tid) {
            g_hits[i].count++;
            coalesced = true;
            break;
        }
    }
    if (!coalesced) {
        if (n < UMF_VEH_WATCH_MAX_HITS) {
            UmfVehHit* h = &g_hits[n];
            h->rip   = rip;
            h->tid   = tid;
            h->count = 1;
            h->rcx   = ctx->Rcx;
            h->rdx   = ctx->Rdx;
            h->r8    = ctx->R8;
            h->r9    = ctx->R9;
            h->rsp   = ctx->Rsp;
            h->xmm0  = (uint64_t)ctx->Xmm0.Low;
            h->xmm1  = (uint64_t)ctx->Xmm1.Low;
            h->xmm2  = (uint64_t)ctx->Xmm2.Low;
            h->xmm3  = (uint64_t)ctx->Xmm3.Low;
            h->stack_count = capture_stack_safe(ctx->Rsp, h->stack);
            InterlockedExchange(&g_hit_count, n + 1);
        } else {
            InterlockedIncrement64(&g_dropped);
        }
    }
    InterlockedExchange(&g_hit_spin, 0);
#endif
    return EXCEPTION_CONTINUE_EXECUTION;
}

/* ── Sweep worker helpers (runs with NO locks held while threads are suspended) ── */
static void prune_dead_armed_threads(void) {
    for (int i = 0; i < MAX_ARMED_THREADS; ++i) {
        if (!g_armed[i].used) continue;
        if (WaitForSingleObject(g_armed[i].handle, 0) == WAIT_OBJECT_0) {
            CloseHandle(g_armed[i].handle);
            memset(&g_armed[i], 0, sizeof(g_armed[i]));
        }
    }
}

static bool is_tid_tracked(DWORD tid) {
    for (int i = 0; i < MAX_ARMED_THREADS; ++i) {
        if (g_armed[i].used && g_armed[i].tid == tid) return true;
    }
    return false;
}

static void arm_single_thread(DWORD tid, uintptr_t addr, size_t size, bool on_write_only) {
    if (is_tid_tracked(tid)) return;
    int free_idx = -1;
    for (int i = 0; i < MAX_ARMED_THREADS; ++i) {
        if (!g_armed[i].used) { free_idx = i; break; }
    }
    if (free_idx < 0) return;

    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT |
                           THREAD_SET_CONTEXT | SYNCHRONIZE, FALSE, tid);
    if (!th) return;

    bool armed = false;
    uint64_t orig_dr0 = 0, orig_dr7 = 0;
    if (SuspendThread(th) != (DWORD)-1) {
        CONTEXT ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        if (GetThreadContext(th, &ctx)) {
            /* Refuse to clobber a pre-existing DR0 owner (matches DebugController::arm). */
            if ((ctx.Dr7 & 3ULL) == 0) {
                orig_dr0 = ctx.Dr0;
                orig_dr7 = ctx.Dr7;
                ctx.Dr0 = (DWORD64)addr;
                ctx.Dr7 = (DWORD64)umf_dr7_program_data_slot((uint64_t)orig_dr7, 0, on_write_only, size);
                ctx.Dr6 &= ~1ULL;
                if (SetThreadContext(th, &ctx)) armed = true;
            }
        }
        ResumeThread(th);
    }

    if (armed) {
        g_armed[free_idx].handle   = th;
        g_armed[free_idx].tid      = tid;
        g_armed[free_idx].orig_dr0 = orig_dr0;
        g_armed[free_idx].orig_dr7 = orig_dr7;
        g_armed[free_idx].used     = true;
    } else {
        CloseHandle(th);
    }
}

static void sweep_once(uintptr_t addr, size_t size, bool on_write_only) {
    prune_dead_armed_threads();
    DWORD self_pid = GetCurrentProcessId();
    DWORD self_tid = GetCurrentThreadId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return;

    THREADENTRY32 te;
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID != self_pid || te.th32ThreadID == self_tid ||
                (g_ctrl_tid && te.th32ThreadID == g_ctrl_tid))
                continue;
            arm_single_thread(te.th32ThreadID, addr, size, on_write_only);
        } while (Thread32Next(snap, &te));
    }
    CloseHandle(snap);
}

static DWORD WINAPI veh_sweep_worker(LPVOID param) {
    (void)param;
    uintptr_t addr = (uintptr_t)g_watch_addr;
    size_t    sz   = g_watch_size;
    bool      ow   = g_watch_on_write;

    while (InterlockedCompareExchange(&g_sweep_stop, 0, 0) == 0) {
        sweep_once(addr, sz, ow);
        Sleep(15);
    }
    return 0;
}

static bool disarm_all_tracked_threads(void) {
    bool all_verified = true;
    DWORD self_tid = GetCurrentThreadId();
    for (int i = 0; i < MAX_ARMED_THREADS; ++i) {
        if (!g_armed[i].used) continue;
        HANDLE th = g_armed[i].handle;
        if (g_armed[i].tid != self_tid && WaitForSingleObject(th, 0) != WAIT_OBJECT_0) {
            if (SuspendThread(th) != (DWORD)-1) {
                CONTEXT ctx;
                memset(&ctx, 0, sizeof(ctx));
                ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                if (GetThreadContext(th, &ctx)) {
                    ctx.Dr0 = (DWORD64)g_armed[i].orig_dr0;
                    ctx.Dr7 = (DWORD64)((ctx.Dr7 & ~(0xFULL << 16 | 3ULL)) |
                                        (g_armed[i].orig_dr7 & (0xFULL << 16 | 3ULL)));
                    ctx.Dr6 &= ~1ULL;
                    if (!SetThreadContext(th, &ctx)) {
                        all_verified = false;
                    } else {
                        CONTEXT verify;
                        memset(&verify, 0, sizeof(verify));
                        verify.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                        if (!GetThreadContext(th, &verify) ||
                            (verify.Dr7 & 3ULL) != (g_armed[i].orig_dr7 & 3ULL) ||
                            (verify.Dr6 & 1ULL) != 0) {
                            all_verified = false;
                        }
                    }
                } else {
                    all_verified = false;
                }
                ResumeThread(th);
            } else {
                all_verified = false;
            }
        }
        CloseHandle(th);
        memset(&g_armed[i], 0, sizeof(g_armed[i]));
    }
    return all_verified;
}

/* ── Public API ── */

bool umf_veh_watch_start(uintptr_t addr, size_t size, bool on_write_only,
                         char* err_buf, size_t err_cap) {
    if (err_buf && err_cap) err_buf[0] = '\0';
    if (!addr || (size != 1 && size != 2 && size != 4 && size != 8)) {
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "invalid watch address or size (must be 1, 2, 4, or 8)");
        return false;
    }

    ctrl_lock();
    if (InterlockedCompareExchange(&g_veh_state, 0, 0) == VEH_STATE_ARMED) {
        ctrl_unlock();
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "a VEH+DR0 watch is already active");
        return false;
    }

    if (!umf_dr_slot_try_claim(0, UMF_DR_OWNER_VEH_WATCH)) {
        ctrl_unlock();
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "DR0 slot is already owned by an active HWBP hook");
        return false;
    }

    if (!g_veh_handle) {
        g_veh_handle = AddVectoredExceptionHandler(1, veh_watch_handler);
        if (!g_veh_handle) {
            umf_dr_slot_release(0, UMF_DR_OWNER_VEH_WATCH);
            ctrl_unlock();
            if (err_buf && err_cap) snprintf(err_buf, err_cap, "AddVectoredExceptionHandler failed");
            return false;
        }
        InterlockedExchange(&g_veh_ever_registered, 1);
    }

    /* Reset lock-free hit table before arming. */
    while (InterlockedCompareExchange(&g_hit_spin, 1, 0) != 0) YieldProcessor();
    memset(g_hits, 0, sizeof(g_hits));
    InterlockedExchange(&g_hit_count, 0);
    InterlockedExchange64(&g_dropped, 0);
    InterlockedExchange(&g_hit_spin, 0);

    g_ctrl_tid       = GetCurrentThreadId();
    g_watch_size     = size;
    g_watch_on_write = on_write_only;
    InterlockedExchange64((volatile LONG64*)&g_watch_addr, (LONG64)addr);
    InterlockedExchange64((volatile LONG64*)&g_last_watch_addr, (LONG64)addr);
    InterlockedExchange(&g_veh_state, VEH_STATE_ARMED);

    /* Initial sweep before spawning the background thread so existing threads
     * are armed before vehWatchStart returns to Studio. */
    sweep_once(addr, size, on_write_only);

    InterlockedExchange(&g_sweep_stop, 0);
    g_sweep_thread = CreateThread(NULL, 0, veh_sweep_worker, NULL, 0, NULL);
    if (!g_sweep_thread) {
        InterlockedExchange(&g_veh_state, VEH_STATE_DRAINING);
        InterlockedExchange64((volatile LONG64*)&g_drain_until_tick, (LONG64)(GetTickCount64() + 2000));
        disarm_all_tracked_threads();
        umf_dr_slot_release(0, UMF_DR_OWNER_VEH_WATCH);
        ctrl_unlock();
        if (err_buf && err_cap) snprintf(err_buf, err_cap, "failed to create VEH sweep worker thread");
        return false;
    }

    ctrl_unlock();
    UMF_INFO("VEH+DR0 watch armed at 0x%llX (size=%zu, %s)",
             (unsigned long long)addr, size, on_write_only ? "write" : "read/write");
    return true;
}

bool umf_veh_watch_stop(bool* out_verified) {
    if (out_verified) *out_verified = true;
    ctrl_lock();
    if (InterlockedCompareExchange(&g_veh_state, 0, 0) != VEH_STATE_ARMED) {
        ctrl_unlock();
        return true;
    }

    InterlockedExchange(&g_sweep_stop, 1);
    if (g_sweep_thread) {
        WaitForSingleObject(g_sweep_thread, 3000);
        CloseHandle(g_sweep_thread);
        g_sweep_thread = NULL;
    }

    /* Enter bounded draining state BEFORE disarming DR0 so any late kernel-
     * queued #DB on our slot is acknowledged cleanly, never unhandled. */
    InterlockedExchange64((volatile LONG64*)&g_drain_until_tick, (LONG64)(GetTickCount64() + 2000));
    InterlockedExchange(&g_veh_state, VEH_STATE_DRAINING);

    bool verified = disarm_all_tracked_threads();
    InterlockedExchange64((volatile LONG64*)&g_watch_addr, 0);
    umf_dr_slot_release(0, UMF_DR_OWNER_VEH_WATCH);

    if (out_verified) *out_verified = verified;
    ctrl_unlock();
    UMF_INFO("VEH+DR0 watch stopped (verified=%s, hits=%ld, dropped=%lld)",
             verified ? "true" : "false", (long)g_hit_count, (long long)g_dropped);
    return true;
}

bool umf_veh_watch_active(void) {
    return InterlockedCompareExchange(&g_veh_state, 0, 0) == VEH_STATE_ARMED;
}

bool umf_veh_watch_ever_registered(void) {
    return InterlockedCompareExchange(&g_veh_ever_registered, 0, 0) != 0;
}

uint64_t umf_veh_watch_dropped(void) {
    return (uint64_t)InterlockedCompareExchange64(&g_dropped, 0, 0);
}

size_t umf_veh_watch_poll(size_t cursor, UmfVehHit* out, size_t max_out,
                          size_t* out_total, uint64_t* out_dropped) {
    while (InterlockedCompareExchange(&g_hit_spin, 1, 0) != 0) YieldProcessor();
    size_t total = (size_t)g_hit_count;
    size_t copied = 0;
    if (out && max_out > 0 && cursor < total) {
        size_t avail = total - cursor;
        copied = avail < max_out ? avail : max_out;
        memcpy(out, g_hits + cursor, copied * sizeof(UmfVehHit));
    }
    if (out_total) *out_total = total;
    if (out_dropped) *out_dropped = (uint64_t)g_dropped;
    InterlockedExchange(&g_hit_spin, 0);
    return copied;
}
