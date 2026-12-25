/*
 * test_lua_hook.c — Lua-mod hook bindings end-to-end.
 *
 * Creates the UMF Lua sandbox, installs the `umf` API, and runs a Lua script
 * that hooks a C function. The script both transforms the return value and
 * calls umf.call_original to reach the real function. Verifies the C target
 * is actually redirected through the Lua callback.
 */
#include "umf/umf.h"
#include "test_framework.h"

#include <lua.h>          /* host embeds Lua to expose the target address */

typedef uint64_t (*add2)(uint64_t, uint64_t);

static uint64_t __declspec(noinline) lua_target_add(uint64_t a, uint64_t b) {
    volatile uint64_t r = a + b;
    return r;
}

/* A second, never-before-hooked target for the detour-mode test. Hook chains are
 * intentionally kept across a disable (so a re-enable reuses them); using a fresh
 * function keeps the detour test from chaining onto the earlier replace callback. */
static uint64_t __declspec(noinline) lua_target_sum(uint64_t a, uint64_t b) {
    volatile uint64_t r = a + b;
    return r;
}

/* Mutable-hook targets. Distinct bodies make it obvious whether the original ran. */
static uint64_t __declspec(noinline) lua_target_mut(uint64_t a, uint64_t b) {
    volatile uint64_t r = a * 3 + b;
    return r;
}
static uint64_t __declspec(noinline) lua_target_skip(uint64_t a, uint64_t b) {
    volatile uint64_t r = a * 100 + b;
    return r;
}
static float __declspec(noinline) lua_target_scale(float x) {
    volatile float r = x * 2.0f;
    return r;
}

/* Target + small helper for the hot-reload teardown test (C1). */
static volatile int g_reload_hits = 0;
static void __declspec(noinline) lua_reload_target(void) { g_reload_hits++; }

static void write_text_file(const char* path, const char* text) {
    HANDLE h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (h != INVALID_HANDLE_VALUE) {
        DWORD w = 0;
        WriteFile(h, text, (DWORD)strlen(text), &w, NULL);
        CloseHandle(h);
    }
}

/* QPC delta (ms) across a fixed real Sleep, used to probe the clock hook. */
static double measure_sleep_qpc_ms(long long freq) {
    LARGE_INTEGER a, b;
    QueryPerformanceCounter(&a);
    Sleep(30);
    QueryPerformanceCounter(&b);
    return (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)freq;
}

/* Records what the detour stub passes the dispatcher (rcx = args[0], id = rdx). */
static volatile uint64_t g_detour_rcx = 0, g_detour_id = 0;
static uint64_t test_detour_dispatch(uint64_t* args, uint64_t id) {
    g_detour_rcx = args[0];
    g_detour_id = id;
    return 0;
}

/* Isolated mutable-stub probe: no Lua, just the ABI and write-back. */
static volatile uint64_t g_mut_arg0 = 0, g_mut_arg1 = 0;
static uint64_t test_mutable_dispatch(uint64_t* args, uint64_t id) {
    (void)id;
    g_mut_arg0 = args[0];
    g_mut_arg1 = args[1];
    args[0] = 0x99;
    args[1] = 0x88;
    return 0;
}

void run_lua_hook_tests(void) {
    if (!umf_init()) { CHECK(0, "umf_init for lua hook"); return; }

    UmfMitigationStatus m;
    umf_detect_all_mitigations(&m);
    bool inline_ok = (umf_viable_strategies(&m) & UMF_STRAT_INLINE) &&
                     umf_can_write_code_page(&m);
    if (!inline_ok) {
        printf("  [skip] Lua inline hook needs inline strategy (ACG/HVCI)\n");
        umf_shutdown();
        return;
    }

    lua_State* L = umf_lua_create_sandbox();
    CHECK(L != NULL, "create Lua sandbox");
    if (!L) { umf_shutdown(); return; }
    umf_lua_setup_api(L, NULL);

    /* ── M1: budgeted allocator math (fresh alloc ignores the type tag; grow is
     * budget-checked; shrink never OOMs and cannot wrap the counter). ── */
    CHECK(umf_lua_alloc_selftest(), "alloc: grow/shrink/free accounting invariants hold");

    CHECK(umf_lua_run_string(L,
          "local b,e = umf.assemble('mov eax, 1\\nret', 0x140001000)\n"
          "assert(b and #b == 6 and e == nil)\n"), "Lua assemble returns a complete valid byte string");
    CHECK(umf_lua_run_string(L,
          "for _,s in ipairs({'jmp 0x240001005', 'mov ah, [r8]', 'mov eax, [0x100000000]'}) do\n"
          "  local b,e = umf.assemble(s, 0x140001000)\n"
          "  assert(b == nil and type(e) == 'string' and #e > 0)\n"
          "end\n"), "Lua assemble refuses far branches and invalid memory/REX operands");

    /* ── M3: a source line longer than the 512-byte line buffer is a hard error,
     * not a silent truncation. ── */
    {
        char longline[700];
        memset(longline, ' ', sizeof(longline) - 1);
        longline[sizeof(longline) - 1] = '\0';
        char script[860];
        snprintf(script, sizeof(script),
                 "local b,e = umf.assemble([==[%s]==], 0x140001000)\n"
                 "assert(b == nil and type(e) == 'string' and e:find('exceeds') ~= nil)\n",
                 longline);
        CHECK(umf_lua_run_string(L, script), "assemble: an over-long source line is a hard error");
    }

    /* Expose the C target to the script. */
    lua_pushlightuserdata(L, (void*)&lua_target_add);
    lua_setglobal(L, "TARGET");

    volatile add2 call = lua_target_add;
    void* taddr = (void*)call;
    CHECK(call(2, 3) == 5, "baseline before Lua hook");

    const char* script =
        "umf.log('installing lua hook')\n"
        "umf.hook(TARGET, function(a, b)\n"
        "    local orig = umf.call_original(a, b)\n"
        "    return orig + 100\n"
        "end, { priority = 5, mode = 'return' })\n";
    CHECK(umf_lua_run_string(L, script), "run Lua hook script (replace/return mode)");

    int r = (int)call(2, 3);
    char rmsg[96];
    snprintf(rmsg, sizeof(rmsg), "C call redirected through Lua (replace mode: expected 105, got %d)", r);
    CHECK(r == 105, rmsg);

    /* Second call: confirm the hook persists and stays correct. */
    CHECK((int)call(10, 20) == 130, "Lua hook stable across calls (replace mode)");

    /* Unhook via the registry and confirm restoration. */
    UmfHookTarget* t = umf_hook_registry_find(taddr);
    CHECK(t != NULL, "find Lua hook target");
    if (t) {
        umf_queue_hook_disable(t);
        umf_apply_pending_batch();
        CHECK((int)call(2, 3) == 5, "target restored after unhook");
    }

    /* ── default detour mode: the callback observes and the ORIGINAL still runs,
     * so the function's own result is unchanged. This is the safe default that
     * cannot corrupt a mid-function site (the reported Quick Hook crash). ── */
    {
        static volatile int detour_hits = 0;
        detour_hits = 0;
        lua_pushlightuserdata(L, (void*)&detour_hits);
        lua_setglobal(L, "HITS");
        lua_pushlightuserdata(L, (void*)&lua_target_sum);
        lua_setglobal(L, "TARGET2");
        volatile add2 call2 = lua_target_sum;
        char det[512];
        snprintf(det, sizeof(det),
                 "umf.hook(TARGET2, function(a, b)\n"
                 "    umf.write_i32(HITS, umf.read_i32(HITS) + 1)\n"
                 "end)\n");   /* no mode => detour */
        CHECK(umf_lua_run_string(L, det), "run Lua detour hook (default mode)");
        const int before = (int)call2(4, 6);
        const int hits1 = detour_hits;
        const int after = (int)call2(7, 8);
        char dbg[128];
        snprintf(dbg, sizeof(dbg),
                 "detour mode: the original still returns its own result (before=%d after=%d hits=%d)",
                 before, after, detour_hits);
        CHECK(before == 10 && after == 15, dbg);
        CHECK(hits1 == 1 && detour_hits == 2,
              "detour mode: the callback runs on every call");
    }

    /* ── Isolated mutable stub: proves the generated code calls the dispatcher
     * and writes the captured GP arguments back before the trampoline. ── */
    {
        g_mut_arg0 = g_mut_arg1 = 0;
        SYSTEM_INFO si; GetSystemInfo(&si);
        size_t pg = si.dwPageSize;
        uint8_t* stub = (uint8_t*)VirtualAlloc(NULL, pg, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        uint8_t* trap = (uint8_t*)VirtualAlloc(NULL, pg, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        uint8_t* thunk = (uint8_t*)VirtualAlloc(NULL, pg, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        CHECK(stub && trap && thunk, "mutable stub: allocate RWX test pages");
        if (stub && trap && thunk) {
            const uint8_t trapBytes[4] = {0x48, 0x89, 0xC8, 0xC3}; /* mov rax,rcx; ret */
            memcpy(trap, trapBytes, sizeof(trapBytes));
            size_t n = umf_lua_write_stub_mutable(stub, 0xBEEF, (void*)test_mutable_dispatch, 0);
            CHECK(n > 0 && n < 0x400, "mutable stub: builds and fits before its relay cell");
            *(void**)(stub + 0x400) = trap;
            size_t t = 0;
            thunk[t++] = 0x48; thunk[t++] = 0xB8;
            { uint64_t a = (uint64_t)(uintptr_t)stub; memcpy(thunk + t, &a, 8); t += 8; }
            thunk[t++] = 0xFF; thunk[t++] = 0xD0;
            thunk[t++] = 0xC3;
            FlushInstructionCache(GetCurrentProcess(), stub, pg);
            FlushInstructionCache(GetCurrentProcess(), trap, pg);
            FlushInstructionCache(GetCurrentProcess(), thunk, pg);
            uint64_t (*fn)(uint64_t, uint64_t) = (uint64_t(*)(uint64_t, uint64_t))thunk;
            const uint64_t result = fn(0x111, 0x222);
            char mdbg[128];
            snprintf(mdbg, sizeof(mdbg),
                     "mutable stub: dispatcher args=%llX/%llX, result=%llX (want 111/222, 99)",
                     (unsigned long long)g_mut_arg0, (unsigned long long)g_mut_arg1,
                     (unsigned long long)result);
            CHECK(g_mut_arg0 == 0x111 && g_mut_arg1 == 0x222, mdbg);
            CHECK(result == 0x99, "mutable stub: the mutated RCX reaches the trampoline");
        }
        if (stub) VirtualFree(stub, 0, MEM_RELEASE);
        if (trap) VirtualFree(trap, 0, MEM_RELEASE);
        if (thunk) VirtualFree(thunk, 0, MEM_RELEASE);
    }

    /* ── mutable detour: the callback writes captured arguments and can skip the
     * original at a proven entry. Observation remains the default above. ── */
    {
        volatile add2 call_mut = lua_target_mut;
        lua_pushlightuserdata(L, (void*)&lua_target_mut);
        lua_setglobal(L, "MUT");
        CHECK((int)call_mut(1, 2) == 5, "mutable: baseline before the hook");
        /* The callback's register arguments are (rcx, rdx, r8, r9); ctx is the
         * FIFTH argument, so it must be declared after all four register slots. */
        CHECK(umf_lua_run_string(L,
              "MUTID = umf.hook(MUT, function(a, b, c, d, ctx)\n"
              "  ctx.rcx = a + 10\n"
              "  ctx.rdx = b + 20\n"
              "end, { mutate = true, allow_any = true })\n"),
              "mutable: hook with {mutate=true} installs");
        CHECK((int)call_mut(1, 2) == 55,
              "mutable: rcx/rdx writes reach the original function");
        lua_getglobal(L, "MUTID");
        const int mut_id = (int)lua_tointeger(L, -1);
        lua_pop(L, 1);
        UmfLuaHookHit mut_hit;
        memset(&mut_hit, 0, sizeof(mut_hit));
        CHECK(umf_lua_hook_inspect(mut_id, &mut_hit),
              "mutable: the installed hook is inspectable");
        CHECK(mut_hit.mutate && mut_hit.canSkip,
              "mutable: the hit reports mutate and skip capability");
        CHECK(umf_lua_run_string(L, "assert(umf.unhook(MUTID))"),
              "mutable: umf.unhook removes the hook");
        CHECK((int)call_mut(1, 2) == 5,
              "mutable: the original behavior is restored after unhook");
        CHECK(umf_lua_run_string(L, "assert(umf.unhook(MUTID) == false)"),
              "mutable: a second unhook returns false instead of raising");
        CHECK(umf_lua_run_string(L, "assert(umf.unhook(999999) == false)"),
              "unhook: an out-of-range id returns false instead of raising");
    }

    {
        volatile add2 call_skip = lua_target_skip;
        lua_pushlightuserdata(L, (void*)&lua_target_skip);
        lua_setglobal(L, "SKIP");
        CHECK((int)call_skip(1, 2) == 102, "skip: baseline before the hook");
        CHECK(umf_lua_run_string(L,
              "SKIPID = umf.hook(SKIP, function(a, b, c, d, ctx)\n"
              "  ctx.rax = 777\n"
              "  ctx.skip = true\n"
              "end, { mutate = true, allow_any = true })\n"),
              "skip: mutable hook installs");
        CHECK((int)call_skip(1, 2) == 777,
              "skip: ctx.rax is returned and the original is skipped");
        CHECK(umf_lua_run_string(L, "assert(umf.unhook(SKIPID))"),
              "skip: umf.unhook removes the hook");
        CHECK((int)call_skip(1, 2) == 102,
              "skip: the original behavior returns after unhook");
    }

    {
        typedef float (*scale1)(float);
        volatile scale1 call_scale = lua_target_scale;
        lua_pushlightuserdata(L, (void*)&lua_target_scale);
        lua_setglobal(L, "SCALE");
        CHECK(call_scale(5.0f) > 9.99f && call_scale(5.0f) < 10.01f,
              "float: baseline before the hook");
        CHECK(umf_lua_run_string(L,
              "SCALEID = umf.hook(SCALE, function(a, b, c, d, ctx)\n"
              "  ctx.xmm0 = ctx.xmm0 + 1.0\n"
              "end, { mutate = true, allow_any = true })\n"),
              "float: mutable XMM hook installs");
        const float scaled = call_scale(5.0f);
        char fmsg[128];
        snprintf(fmsg, sizeof(fmsg),
                 "float: XMM0 is readable and writable before the original (5 -> 6, x2 = %.3f)", scaled);
        CHECK(scaled > 11.99f && scaled < 12.01f, fmsg);
        CHECK(umf_lua_run_string(L, "assert(umf.unhook(SCALEID))"),
              "float: umf.unhook removes the hook");
        const float restored = call_scale(5.0f);
        CHECK(restored > 9.99f && restored < 10.01f,
              "float: the original behavior returns after unhook");

        CHECK(umf_lua_run_string(L,
              "SCALEFID = umf.hook(SCALE, function(a, b, c, d, ctx)\n"
              "  ctx.xmm0 = 0.0\n"
              "  ctx.skip = true\n"
              "end, { mutate = true, allow_any = true })\n"),
              "float: skip hook installs");
        CHECK(call_scale(5.0f) == 0.0f,
              "float: ctx.xmm0=0 with skip returns zero without running the original");
        CHECK(umf_lua_run_string(L, "assert(umf.unhook(SCALEFID))"),
              "float: umf.unhook removes the skip hook");
        CHECK(call_scale(5.0f) > 9.99f && call_scale(5.0f) < 10.01f,
              "float: the original behavior returns after the skip hook is removed");
    }

    /* ── per-frame callbacks ────────────────────────────────────────────────
     * Only the persistent eval sandbox may register one; the host ticks it. */
    CHECK(!umf_lua_run_string(L, "umf.on_frame(function() end)"),
          "on_frame refuses a non-REPL sandbox");

    static volatile int32_t frame_hits = 0;
    frame_hits = 0;
    lua_State* E = umf_lua_eval_state();
    CHECK(E != NULL, "on_frame: eval sandbox available");
    if (E) {
        char script[512];
        snprintf(script, sizeof(script),
                 "on_frame_id = umf.on_frame(function()\n"
                 "  umf.write_i32(0x%llX, umf.read_i32(0x%llX) + 1)\n"
                 "end)\n",
                 (unsigned long long)(uintptr_t)&frame_hits,
                 (unsigned long long)(uintptr_t)&frame_hits);
        CHECK(umf_lua_run_string(E, script), "on_frame: callback registers");
        umf_lua_frame_tick();
        umf_lua_frame_tick();
        CHECK(frame_hits == 2, "on_frame: the host tick ran the callback twice");
        CHECK(umf_lua_run_string(E, "assert(umf.off_frame(on_frame_id))"),
              "on_frame: off_frame removes the callback");
        umf_lua_frame_tick();
        CHECK(frame_hits == 2, "on_frame: no callback runs after removal");

        /* Scoped scan from Lua: an explicit range must find exactly the probe,
         * and an unresolved module must return nil + an error, not a whole-
         * process scan. */
        static volatile int32_t lua_scope_probe = 0;
        lua_scope_probe = (int32_t)0x0BADF00D;
        char scan_script[512];
        snprintf(scan_script, sizeof(scan_script),
                 "h = umf.scan(2, 0x0BADF00D, {base=0x%llX, size=4})\n"
                 "assert(h ~= nil, 'range scan returned nil')\n"
                 "assert(umf.scan_count(h) == 1, 'range scan count')\n"
                 "assert(umf.scan_addr(h, 0) == 0x%llX, 'range scan address')\n"
                 "umf.scan_free(h)\n"
                 "local bad, err = umf.scan(2, 1, 'definitely_not_a_loaded_module.dll')\n"
                 "assert(bad == nil and type(err) == 'string', 'unloaded module must refuse')\n",
                 (unsigned long long)(uintptr_t)&lua_scope_probe,
                 (unsigned long long)(uintptr_t)&lua_scope_probe);
        CHECK(umf_lua_run_string(E, scan_script),
              "scan: Lua range scope finds the probe; unloaded module refuses");

        /* Pointer math: read_ptr / write_ptr / read_ptr_chain. A real two-hop
         * chain must resolve to the value address; a broken (null) link must
         * return nil instead of faulting the worker. */
        typedef struct { void* next; int32_t value; } PNode;
        static PNode n0, n1, n2;
        n0.next = &n1; n1.next = &n2; n2.next = NULL;
        n2.value = 12345;
        char ptr_script[768];
        snprintf(ptr_script, sizeof(ptr_script),
                 "local base = 0x%llX\n"
                 "assert(umf.read_ptr(base + %zu) == 0x%llX, 'read_ptr hop 1')\n"
                 "local v = umf.read_ptr_chain(base, %zu, %zu)\n"
                 "assert(v == 0x%llX, 'chain end address')\n"
                 "assert(umf.read_i32(v + %zu) == 12345, 'chain value')\n"
                 "assert(umf.write_i32(v + %zu, 222), 'chain write')\n"
                 "assert(umf.read_i32(v + %zu) == 222, 'chain readback')\n",
                 (unsigned long long)(uintptr_t)&n0, offsetof(PNode, next),
                 (unsigned long long)(uintptr_t)&n1,
                 offsetof(PNode, next), offsetof(PNode, next),
                 (unsigned long long)(uintptr_t)&n2, offsetof(PNode, value),
                 offsetof(PNode, value), offsetof(PNode, value));
        CHECK(umf_lua_run_string(E, ptr_script),
              "pointer math: read_ptr, read_ptr_chain, and write through the chain work");

        n1.next = NULL;   /* break the second link */
        char bad_chain[256];
        snprintf(bad_chain, sizeof(bad_chain),
                 "assert(umf.read_ptr_chain(0x%llX, %zu, %zu) == nil, 'broken chain must be nil')\n",
                 (unsigned long long)(uintptr_t)&n0, offsetof(PNode, next), offsetof(PNode, next));
        CHECK(umf_lua_run_string(E, bad_chain),
              "pointer math: a broken (null) chain link returns nil, not a fault");

        /* Nop/restore: umf.nop returns the original bytes and umf.restore puts them
         * back, so a DISABLE script still works after the pattern it searched for
         * was NOP'd (the reported real bug). The undo ring restores without bytes. */
        static unsigned char nop_site[8];
        memcpy(nop_site, "\x89\x41\x20\x48\x8B\x7C\x24", 7);
        unsigned char before[8];
        memcpy(before, nop_site, sizeof(before));
        char nop_script[640];
        snprintf(nop_script, sizeof(nop_script),
                 "local addr = 0x%llX\n"
                 "local ok, orig = umf.nop(addr, 3)\n"
                 "assert(ok and type(orig) == 'string' and #orig == 3, 'nop returns the original bytes')\n"
                 "assert(umf.read_i32(addr) ~= 0, 'site is patched')\n"
                 "assert(umf.restore(addr, orig), 'restore with the saved bytes')\n"
                 "assert(umf.restore(addr), 'the undo ring can also restore (idempotent)')\n"
                 "assert(umf.restore(addr) == false, 'the consumed undo slot is gone')\n"
                 "assert(umf.nop(addr, 3), 'second nop')\n"
                 "assert(umf.restore(addr), 'restore with no bytes uses the undo ring')\n"
                 "assert(umf.restore(addr) == false, 'restore again finds nothing')\n",
                 (unsigned long long)(uintptr_t)nop_site);
        CHECK(umf_lua_run_string(E, nop_script),
              "nop/restore: original bytes round-trip and the undo ring restores a site");
        CHECK(memcmp(nop_site, before, 3) == 0,
              "nop/restore: the patched site holds the exact original bytes afterwards");
    }

    /* ── Phase D: monotonic clock scaling. Rather than compare to an absolute
     * Sleep baseline (jitter-prone), compare the QPC delta over the SAME real
     * sleep at a slow rate vs a fast rate: the fast clock must advance clearly
     * more. Also confirm monotonicity and that speed_off restores a real clock. */
    {
        LARGE_INTEGER freq; QueryPerformanceFrequency(&freq);
        double slowMs, fastMs, afterMs;

        CHECK(umf_lua_run_string(E, "assert(umf.speed(0.25))"), "speed: umf.speed(0.25) installs (slow)");
        slowMs = measure_sleep_qpc_ms(freq.QuadPart);

        CHECK(umf_lua_run_string(E, "assert(umf.speed(4.0))"), "speed: umf.speed(4.0) installs (fast)");
        fastMs = measure_sleep_qpc_ms(freq.QuadPart);

        char sdbg[160];
        snprintf(sdbg, sizeof(sdbg),
                 "speed: a 4x clock advances far more than a 0.25x clock over the same sleep (slow=%.1fms fast=%.1fms)",
                 slowMs, fastMs);
        CHECK(fastMs > slowMs * 4.0, sdbg);

        // Monotonic while scaled.
        LARGE_INTEGER a, b;
        QueryPerformanceCounter(&a);
        for (volatile int i = 0; i < 100000; ++i) {}
        QueryPerformanceCounter(&b);
        CHECK(b.QuadPart >= a.QuadPart, "speed: the scaled clock is monotonic");

        CHECK(umf_lua_run_string(E, "assert(umf.speed_off())"), "speed: umf.speed_off restores the clock");
        afterMs = measure_sleep_qpc_ms(freq.QuadPart);
        char adbg[128];
        snprintf(adbg, sizeof(adbg),
                 "speed: after speed_off the clock advances at a real rate (after=%.1fms over a 30ms sleep)", afterMs);
        CHECK(afterMs > 8.0 && afterMs < 120.0, adbg);
    }

    /* ── detour stub at a MISALIGNED entry (RSP%16==0): the mid-function case
     * that crashed. The stub must realign RSP for the C call and restore RCX so
     * the trampoline sees the original argument. We build the stub directly,
     * point its relay cell at a fake trampoline (`mov rax,rcx; ret`), and call it
     * through a thunk that enters the stub with RSP%16==0. */
    {
        extern size_t umf_lua_write_stub(uint8_t* p, uint64_t id, void* dispatch, int mode);
        g_detour_rcx = g_detour_id = 0;

        SYSTEM_INFO si; GetSystemInfo(&si);
        size_t pg = si.dwPageSize;
        uint8_t* stub = (uint8_t*)VirtualAlloc(NULL, pg, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        uint8_t* trap = (uint8_t*)VirtualAlloc(NULL, pg, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        uint8_t* thunk = (uint8_t*)VirtualAlloc(NULL, pg, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        CHECK(stub && trap && thunk, "detour stub: allocate RWX test pages");

        if (stub && trap && thunk) {
            /* fake trampoline: mov rax, rcx ; ret */
            const uint8_t trapBytes[4] = {0x48, 0x89, 0xC8, 0xC3};
            memcpy(trap, trapBytes, sizeof(trapBytes));

            /* Build the detour stub (mode 0) with a dispatcher that records rcx. */
            uint64_t (*disp)(uint64_t*, uint64_t) = test_detour_dispatch;
            size_t n = umf_lua_write_stub(stub, 0xC0DE, (void*)disp, 0);
            CHECK(n > 0 && n < 0x400, "detour stub: builds and fits before its relay cell");

            /* relay cell at stub + 0x400 points at the fake trampoline */
            *(void**)(stub + 0x400) = trap;

            /* thunk: mov rax, imm64(stub) ; call rax ; ret. Entered normally the
             * thunk's `call` makes the stub see RSP%16==0 (misaligned). */
            size_t t = 0;
            thunk[t++] = 0x48; thunk[t++] = 0xB8; { uint64_t a = (uint64_t)(uintptr_t)stub; memcpy(thunk + t, &a, 8); t += 8; }
            thunk[t++] = 0xFF; thunk[t++] = 0xD0;  /* call rax */
            thunk[t++] = 0xC3;                     /* ret */
            FlushInstructionCache(GetCurrentProcess(), stub, pg);
            FlushInstructionCache(GetCurrentProcess(), trap, pg);
            FlushInstructionCache(GetCurrentProcess(), thunk, pg);

            typedef uint64_t (*fn1)(uint64_t);
            fn1 direct = (fn1)(void*)stub;
            fn1 go = (fn1)(void*)thunk;

            /* Standard (aligned) entry: the callback gets the real RCX and the
             * trampoline returns it. Calling the stub directly avoids the thunk's
             * `mov rax,stub` polluting RAX before marshaling. */
            g_detour_rcx = 0;
            const uint64_t RET0 = direct(0xABCDEFULL);
            char amsg[128];
            snprintf(amsg, sizeof(amsg), "detour stub: callback RCX=0x%llX (want 0xABCDEF)",
                     (unsigned long long)g_detour_rcx);
            CHECK(g_detour_rcx == 0xABCDEFULL, amsg);
            CHECK(RET0 == 0xABCDEFULL,
                  "detour stub: RCX reaches the trampoline (aligned entry)");

            /* Misaligned entry (RSP%16==0), the mid-function case that crashed:
             * must not fault and must still deliver RCX to the trampoline. */
            const uint64_t RET = go(0x1234567890ULL);
            CHECK(RET == 0x1234567890ULL,
                  "detour stub: misaligned entry does not corrupt RCX (the crash case)");
            CHECK(g_detour_id == 0xC0DE, "detour stub: the callback gets its id");

            /* ── red-zone preservation (H3) ──
             * Enter the stub with a JMP (no return address pushed into the red
             * zone), place a sentinel at [entry_rsp-0x40], set R11 to a
             * distinctive value (the old stub saved R11 there), and prove the
             * sentinel survives and is what the thunk returns. */
            {
                const uint64_t SENTINEL = 0x1234ABCDULL;
                size_t r = 0;
                /* sub rsp,0x200  -> E = R-0x200 */
                thunk[r++] = 0x48; thunk[r++] = 0x81; thunk[r++] = 0xEC;
                thunk[r++] = 0x00; thunk[r++] = 0x02; thunk[r++] = 0x00; thunk[r++] = 0x00;
                /* mov qword [rsp-0x40], SENTINEL  (inside the red zone) */
                thunk[r++] = 0x48; thunk[r++] = 0xC7; thunk[r++] = 0x44;
                thunk[r++] = 0x24; thunk[r++] = 0xC0;
                { uint32_t s = (uint32_t)SENTINEL; memcpy(thunk + r, &s, 4); r += 4; }
                /* mov rax, back   (patched once `back` is known) */
                thunk[r++] = 0x48; thunk[r++] = 0xB8;
                const size_t backImm = r; memset(thunk + r, 0, 8); r += 8;
                /* mov [rsp], rax  (return target for the fake trampoline's `ret`) */
                thunk[r++] = 0x48; thunk[r++] = 0x89; thunk[r++] = 0x04; thunk[r++] = 0x24;
                /* mov r11, 0xDEAD */
                thunk[r++] = 0x49; thunk[r++] = 0xBB;
                { uint64_t v = 0xDEADULL; memcpy(thunk + r, &v, 8); r += 8; }
                /* mov rax, stub ; jmp rax */
                thunk[r++] = 0x48; thunk[r++] = 0xB8;
                { uint64_t a = (uint64_t)(uintptr_t)stub; memcpy(thunk + r, &a, 8); r += 8; }
                thunk[r++] = 0xFF; thunk[r++] = 0xE0;
                /* back: patched address must be exactly here. */
                { uint64_t a = (uint64_t)(uintptr_t)(thunk + r); memcpy(thunk + backImm, &a, 8); }
                /* mov rax, [rsp-0x48]  (== sentinel at E-0x40 after the ret popped [E]) */
                thunk[r++] = 0x48; thunk[r++] = 0x8B; thunk[r++] = 0x44;
                thunk[r++] = 0x24; thunk[r++] = 0xB8;
                /* add rsp, 0x1F8  (E+8 -> R) ; ret */
                thunk[r++] = 0x48; thunk[r++] = 0x81; thunk[r++] = 0xC4;
                thunk[r++] = 0xF8; thunk[r++] = 0x01; thunk[r++] = 0x00; thunk[r++] = 0x00;
                thunk[r++] = 0xC3;
                FlushInstructionCache(GetCurrentProcess(), thunk, pg);

                const uint64_t got = go(0x5566ULL);
                char zmsg[160];
                snprintf(zmsg, sizeof(zmsg),
                         "detour stub: mid-function red zone is intact (got 0x%llX, want 0x%llX)",
                         (unsigned long long)got, (unsigned long long)SENTINEL);
                CHECK(got == SENTINEL, zmsg);
            }
        }
        if (stub) VirtualFree(stub, 0, MEM_RELEASE);
        if (trap) VirtualFree(trap, 0, MEM_RELEASE);
        if (thunk) VirtualFree(thunk, 0, MEM_RELEASE);
    }

    /* ── C1: a hot-reload must remove the old state's hooks, never leave them
     * dangling. Install a hook from a *reloader-owned* sandbox, force a reload
     * to a script with no hook, then prove the old hook is gone and the target
     * (whose next call would dispatch into freed Lua if teardown failed) still
     * runs its original. ── */
    {
        char tmp[MAX_PATH], path[MAX_PATH];
        GetTempPathA(MAX_PATH, tmp);
        snprintf(path, sizeof(path), "%sumf_hook_reload_test.lua", tmp);

        char install[256];
        snprintf(install, sizeof(install), "umf.hook(0x%llX, function() end)\n",
                 (unsigned long long)(uintptr_t)&lua_reload_target);
        write_text_file(path, install);

        const int base_active = umf_lua_hook_active_count();
        UmfLuaReloader* rr = umf_lua_reload_create(path, NULL);
        CHECK(rr != NULL, "reload: create hook reloader");
        if (rr) {
            CHECK(umf_lua_reload_force(rr) == 1, "reload: script installs a hook");
            CHECK(umf_lua_hook_active_count() == base_active + 1, "reload: hook is live");
            CHECK(umf_hook_target_installed((void*)&lua_reload_target), "reload: target is patched");

            int before = g_reload_hits;
            lua_reload_target();
            CHECK(g_reload_hits == before + 1, "reload: hooked target still runs its original");

            write_text_file(path, "VALUE = 1\n");   /* reloads with no hook */
            CHECK(umf_lua_reload_force(rr) == 1, "reload: no-hook script loads");
            CHECK(umf_lua_hook_active_count() == base_active, "reload: old hook released");
            CHECK(!umf_hook_target_installed((void*)&lua_reload_target), "reload: target restored");

            before = g_reload_hits;
            lua_reload_target();   /* UAF if the hook still pointed at the freed state */
            CHECK(g_reload_hits == before + 1, "reload: next call after teardown is clean");
            umf_lua_reload_destroy(rr);
        }
        DeleteFileA(path);
    }

    /* ── M1: aggressive grow/shrink of tables and strings under the 64MB budget
     * must never falsely OOM and never wrap the accounting counter. ── */
    {
        lua_State* M = umf_lua_create_sandbox();
        CHECK(M != NULL, "alloc: create stress sandbox");
        if (M) {
            const size_t limit = 64u * 1024u * 1024u;
            const size_t base = umf_lua_memory_used(M);
            bool ok = true;
            for (int rep = 0; rep < 5 && ok; ++rep) {
                if (!umf_lua_run_string(M,
                        "local t = {}\n"
                        "for i = 1, 80000 do t[i] = i end\n"      /* grow the array part */
                        "for i = 80000, 1, -1 do t[i] = nil end\n"
                        "t = nil\n"
                        "local s = ''\n"
                        "for i = 1, 1200 do s = s .. i end\n"      /* grow the string heap */
                        "s = nil\n"
                        "collectgarbage('collect')\n")) { ok = false; break; }
                const size_t used = umf_lua_memory_used(M);
                if (used > limit || used > (size_t)(SIZE_MAX / 2)) { ok = false; break; }
            }
            CHECK(ok, "alloc: repeated grow/shrink never OOMs or wraps the counter");
            CHECK(umf_lua_memory_used(M) <= limit, "alloc: accounted memory stays within the 64MB budget");
            CHECK(umf_lua_memory_used(M) <= base + (16u * 1024u * 1024u),
                  "alloc: accounting returns near baseline after GC");
            umf_lua_destroy_sandbox(M);
        }
    }

    /* ── detach_state releases every hook the sandbox still owns. ── */
    umf_lua_hook_detach_state(L);
    CHECK(umf_lua_hook_active_count() == 0, "detach_state releases every hook of the state");
    CHECK(!umf_hook_target_installed(taddr), "detach_state restores the target");
    CHECK((int)call(2, 3) == 5, "target usable after detach_state");

    /* ── ADR-037 trampoline pool stress: install all UMF_MAX_LUA_HOOKS (128)
     * hooks in one session across 128 distinct executable stubs (spanning 8
     * dynamic 64 KB trampoline blocks), verify none fails, verify 129th refuses
     * with an actionable message, and verify umf.unhook releases every slot. ── */
    {
        const size_t nTargets = (size_t)UMF_MAX_LUA_HOOKS + 1;
        const size_t stride = 32;
        uint8_t* stubs = (uint8_t*)VirtualAlloc(NULL, nTargets * stride,
                                                MEM_COMMIT | MEM_RESERVE,
                                                PAGE_EXECUTE_READWRITE);
        CHECK(stubs != NULL, "pool stress: allocated 129 executable target stubs");
        if (stubs) {
            for (size_t i = 0; i < nTargets; ++i) {
                uint8_t* p = stubs + i * stride;
                /* 16-byte prologue: mov eax, (uint32_t)i; nop*10; ret */
                p[0] = 0xB8;
                uint32_t imm = (uint32_t)i;
                memcpy(p + 1, &imm, 4);
                memset(p + 5, 0x90, 10);
                p[15] = 0xC3;
                memset(p + 16, 0xCC, 16);
            }
            FlushInstructionCache(GetCurrentProcess(), stubs, nTargets * stride);
            lua_pushinteger(L, (lua_Integer)(uintptr_t)stubs);
            lua_setglobal(L, "STRESS_BASE");
            lua_pushinteger(L, (lua_Integer)stride);
            lua_setglobal(L, "STRESS_STRIDE");
            lua_pushinteger(L, (lua_Integer)UMF_MAX_LUA_HOOKS);
            lua_setglobal(L, "STRESS_MAX");

            CHECK(umf_lua_run_string(L,
                  "STRESS_IDS = {}\n"
                  "for i = 0, STRESS_MAX - 1 do\n"
                  "  local addr = STRESS_BASE + i * STRESS_STRIDE\n"
                  "  STRESS_IDS[i + 1] = umf.hook(addr, function() end, { allow_any = true })\n"
                  "end\n"
                  "assert(#STRESS_IDS == STRESS_MAX)\n"),
                  "pool stress: installed all 128 Lua hooks across dynamic trampoline pool without exhaustion");
            CHECK(umf_lua_hook_active_count() == UMF_MAX_LUA_HOOKS,
                  "pool stress: active hook count equals UMF_MAX_LUA_HOOKS (128)");
            CHECK(umf_lua_run_string(L,
                  "local ok, err = pcall(umf.hook, STRESS_BASE + STRESS_MAX * STRESS_STRIDE, function() end, { allow_any = true })\n"
                  "assert(not ok and tostring(err):find('128/128', 1, true))\n"),
                  "pool stress: 129th hook refuses cleanly with actionable 128/128 message");
            CHECK(umf_lua_run_string(L,
                  "for i = 1, STRESS_MAX do\n"
                  "  assert(umf.unhook(STRESS_IDS[i]) == true)\n"
                  "end\n"),
                  "pool stress: umf.unhook released all 128 hooks cleanly");
            CHECK(umf_lua_hook_active_count() == 0,
                  "pool stress: active hook count returned to 0 after unhooking all 128");
            VirtualFree(stubs, 0, MEM_RELEASE);
        }
    }

    /* ADR-054: live trainer parameter & captured pointer store */
    umf_param_clear_all();
    CHECK(umf_param_set("dmg_mult", 2.5), "umf_param_set stores live multiplier");
    CHECK(umf_capture_ptr_set("player", 0x12345678ULL), "umf_capture_ptr_set stores pointer");
    CHECK(umf_lua_run_string(L,
          "assert(umf.param('dmg_mult', 1.0) == 2.5)\n"
          "assert(umf.param('missing_param', 3.5) == 3.5)\n"
          "assert(umf.set_param('dmg_mult', 4.0) == true)\n"
          "assert(umf.param('dmg_mult', 1.0) == 4.0)\n"
          "assert(umf.get_ptr('player') == 0x12345678)\n"
          "assert(umf.capture_ptr('enemy', 0xCAFEBABE) == true)\n"
          "assert(umf.get_ptr('enemy') == 0xCAFEBABE)\n"),
          "Lua umf.param / set_param / capture_ptr / get_ptr round-trip");
    umf_param_clear_all();

    umf_lua_destroy_sandbox(L);
    umf_shutdown();
    CHECK(1, "umf_shutdown after Lua hook tests");
}
