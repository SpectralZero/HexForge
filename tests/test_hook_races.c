/*
 * test_hook_races.c — regressions for the two HIGH defects in batch hooking.
 *
 * 1. A thread parked in the middle of an instruction inside the prologue we are
 *    about to overwrite cannot be relocated by moving its RIP. The old code
 *    silently skipped it and resumed it into the jump patch. The contract now:
 *    refuse to patch that target, leave its bytes untouched, and keep working.
 *
 * 2. umf_trampoline_gc used to freeze every thread and only then take the pool
 *    lock. A thread frozen while holding that lock could never release it, so
 *    the process deadlocked with every thread suspended. The contract now:
 *    acquire the lock first, so gc can never wait on a thread it has suspended.
 *
 * Both are tested with bounded timeouts; neither leaves a thread running.
 */
#include "umf/umf.h"
#include "test_framework.h"

#include <windows.h>
#include <stdint.h>

/* ── Hook body ── */
static volatile int g_hook_calls = 0;
static int __declspec(noinline) mid_hook(void) {
    g_hook_calls++;
    return 0x55667788;
}

/* ── A thread parked on an event, optionally with its RIP forced somewhere ── */
typedef struct {
    HANDLE ready;
    HANDLE release;
    HANDLE exit_evt;
} ParkThread;

static DWORD WINAPI park_proc(void* param) {
    ParkThread* p = (ParkThread*)param;
    SetEvent(p->ready);
    WaitForSingleObject(p->release, INFINITE);
    SetEvent(p->exit_evt);
    return 0;
}

/* Create a suspended thread, optionally point its RIP at `rip`, and leave it
 * suspended. Returns the handle and tid; caller must release it. */
static HANDLE park_thread_at(ParkThread* p, uintptr_t rip, DWORD* tid_out) {
    p->ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    p->release = CreateEventW(NULL, TRUE, FALSE, NULL);
    p->exit_evt = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!p->ready || !p->release || !p->exit_evt) return NULL;

    HANDLE thread = CreateThread(NULL, 0, park_proc, p, CREATE_SUSPENDED, tid_out);
    if (!thread) return NULL;

    if (rip) {
        CONTEXT ctx;
        memset(&ctx, 0, sizeof(ctx));
        ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(thread, &ctx)) {
            ctx.Rip = (DWORD64)rip;
            SetThreadContext(thread, &ctx);
        }
    }
    return thread;
}

static void release_park(HANDLE thread, ParkThread* p) {
    if (thread) {
        /* Still suspended: terminate rather than run it. */
        TerminateThread(thread, 0);
        WaitForSingleObject(thread, 2000);
        CloseHandle(thread);
    }
    if (p->ready) CloseHandle(p->ready);
    if (p->release) CloseHandle(p->release);
    if (p->exit_evt) CloseHandle(p->exit_evt);
}

/* ── (2) GC lock-order regression ── */
typedef struct {
    SRWLOCK* lock;
    HANDLE holding;
} LockHolder;

static DWORD WINAPI lock_holder_proc(void* param) {
    LockHolder* h = (LockHolder*)param;
    AcquireSRWLockExclusive(h->lock);
    SetEvent(h->holding);
    Sleep(250);                      /* hold long enough to be frozen if wrong */
    ReleaseSRWLockExclusive(h->lock);
    return 0;
}

typedef struct {
    UmfTrampolinePool* pool;
    HANDLE done;
} GcCall;

static DWORD WINAPI gc_proc(void* param) {
    GcCall* c = (GcCall*)param;
    umf_trampoline_gc(c->pool);
    SetEvent(c->done);
    return 0;
}

static void test_gc_lock_order(void) {
    UmfTrampolinePool pool;
    umf_trampoline_pool_init(&pool);

    LockHolder holder = { &pool.lock, CreateEventW(NULL, TRUE, FALSE, NULL) };
    HANDLE holder_thread = CreateThread(NULL, 0, lock_holder_proc, &holder, 0, NULL);
    bool started = holder_thread && WaitForSingleObject(holder.holding, 3000) == WAIT_OBJECT_0;
    CHECK(started, "gc: helper thread acquired the pool lock");

    GcCall call = { &pool, CreateEventW(NULL, TRUE, FALSE, NULL) };
    HANDLE gc_thread = CreateThread(NULL, 0, gc_proc, &call, 0, NULL);

    /* Old order: gc freezes the lock holder, then blocks on the lock -> timeout.
     * New order: gc waits on the lock, the holder releases, gc proceeds. */
    DWORD waited = gc_thread ? WaitForSingleObject(call.done, 5000) : WAIT_FAILED;
    CHECK(waited == WAIT_OBJECT_0,
          "gc: completes while another thread held the pool lock (no freeze-then-lock deadlock)");

    if (gc_thread) {
        if (waited != WAIT_OBJECT_0) TerminateThread(gc_thread, 0);
        WaitForSingleObject(gc_thread, 2000);
        CloseHandle(gc_thread);
    }
    if (holder_thread) {
        WaitForSingleObject(holder_thread, 3000);
        CloseHandle(holder_thread);
    }
    if (call.done) CloseHandle(call.done);
    if (holder.holding) CloseHandle(holder.holding);
    umf_trampoline_pool_destroy(&pool);
}

/* ── helper: bytes snapshot ── */
static void snapshot(const void* addr, uint8_t* out, size_t n) {
    DWORD old;
    if (VirtualProtect((void*)addr, n, PAGE_EXECUTE_READWRITE, &old)) {
        memcpy(out, addr, n);
        VirtualProtect((void*)addr, n, old, &old);
    } else {
        memcpy(out, addr, n);
    }
}

/* ── (1) mid-instruction relocation refusal ── */
static void test_mid_instruction_refusal(void) {
    /* Build the target explicitly instead of trusting the compiler: a real
     * 5-byte 'mov eax, imm32; ret' leaf in our own executable memory, so +2 is
     * unambiguously mid-instruction in every build configuration. */
    uint8_t* page = (uint8_t*)VirtualAlloc(NULL, 4096, MEM_COMMIT | MEM_RESERVE,
                                           PAGE_EXECUTE_READWRITE);
    CHECK(page != NULL, "mid-instruction: target page allocated");
    if (!page) return;

    const uint8_t body[6] = { 0xB8, 0x44, 0x33, 0x22, 0x11, 0xC3 };
    memcpy(page, body, sizeof(body));
    FlushInstructionCache(GetCurrentProcess(), page, sizeof(body));

    int (*call)(void) = (int (*)(void))page;
    CHECK(call() == 0x11223344, "mid-instruction: target returns its immediate");

    /* Positive control: with no parked thread the same target does get patched
     * and restored, proving the harness and engine are working. */
    bool reg = umf_register_hook_addr(page, "mid_target", (void*)&mid_hook, 0, NULL, NULL);
    bool applied = reg && umf_apply_pending_batch();
    uint8_t patched[6];
    snapshot(page, patched, sizeof(patched));
    CHECK(applied && memcmp(patched, body, sizeof(body)) != 0,
          "mid-instruction control: a normal apply patches the target");
    CHECK(call() == 0x55667788, "mid-instruction control: patched target reaches the hook");

    UmfHookTarget* t = umf_hook_registry_find(page);
    if (t) {
        umf_queue_hook_disable(t);
        umf_apply_pending_batch();
    }
    uint8_t restored[6];
    snapshot(page, restored, sizeof(restored));
    CHECK(memcmp(restored, body, sizeof(body)) == 0,
          "mid-instruction control: disable restores the exact original bytes");
    CHECK(call() == 0x11223344, "mid-instruction control: restored target runs the original");

    /* Park a thread at page+2: inside the mov, not at an instruction boundary. */
    ParkThread park;
    DWORD parked_tid = 0;
    HANDLE parked = park_thread_at(&park, (uintptr_t)page + 2, &parked_tid);
    CHECK(parked != NULL, "mid-instruction: parked-thread fixture created");
    if (parked) {
        bool reg2 = umf_register_hook_addr(page, "mid_target", (void*)&mid_hook, 0, NULL, NULL);
        bool applied2 = reg2 && umf_apply_pending_batch();

        uint8_t after[6];
        snapshot(page, after, sizeof(after));
        CHECK(applied2, "mid-instruction: batch apply completes its decision");
        CHECK(memcmp(after, body, sizeof(body)) == 0,
              "mid-instruction: a thread parked mid-instruction makes the target stay unpatched");
        CHECK(call() == 0x11223344,
              "mid-instruction: target still returns its original value");

        UmfHookTarget* t2 = umf_hook_registry_find(page);
        if (t2) {
            umf_queue_hook_disable(t2);
            umf_apply_pending_batch();
        }
        release_park(parked, &park);
    }

    VirtualFree(page, 0, MEM_RELEASE);
}

/* ── (3) freeze reports completeness honestly ── */
static void test_freeze_contract(void) {
    ParkThread park = { 0 };
    DWORD tid = 0;
    HANDLE thread = park_thread_at(&park, 0, &tid);
    CHECK(thread != NULL, "freeze: helper thread created");
    if (!thread) { release_park(NULL, &park); return; }

    /* Let the helper reach its wait before freezing it. */
    ResumeThread(thread);
    WaitForSingleObject(park.ready, 3000);

    UmfThreadFreezer fz;
    bool ok = umf_freeze_all_threads(&fz);
    CHECK(ok, "freeze: complete freeze reports success");
    CHECK(fz.failed == 0 && !fz.truncated,
          "freeze: no unsuspendable or untracked live thread");
    CHECK(fz.count >= 1, "freeze: suspended the live helper thread");

    umf_resume_all_threads(&fz);
    CHECK(fz.count == 0, "resume: clears the recorded thread set");

    /* Prove the helper is running again, then stop it cleanly. */
    SetEvent(park.release);
    CHECK(WaitForSingleObject(park.exit_evt, 3000) == WAIT_OBJECT_0,
          "resume: helper thread continues after the freeze window");

    WaitForSingleObject(thread, 2000);
    CloseHandle(thread);
    CloseHandle(park.ready);
    CloseHandle(park.release);
    CloseHandle(park.exit_evt);
}

void run_hook_race_tests(void) {
    if (!umf_init()) {
        CHECK(0, "hook_races: umf_init succeeded");
        return;
    }
    CHECK(1, "hook_races: umf_init succeeded");

    UmfMitigationStatus m;
    umf_detect_all_mitigations(&m);
    bool inline_ok = (umf_viable_strategies(&m) & UMF_STRAT_INLINE) &&
                     umf_can_write_code_page(&m);
    if (!inline_ok) {
        printf("  [skip] inline hooking unavailable on this host (ACG/HVCI)\n");
        umf_shutdown();
        return;
    }

    test_gc_lock_order();
    test_mid_instruction_refusal();
    test_freeze_contract();

    umf_shutdown();
}
