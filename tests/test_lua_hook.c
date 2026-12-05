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

    CHECK(umf_lua_run_string(L,
          "local b,e = umf.assemble('mov eax, 1\\nret', 0x140001000)\n"
          "assert(b and #b == 6 and e == nil)\n"), "Lua assemble returns a complete valid byte string");
    CHECK(umf_lua_run_string(L,
          "for _,s in ipairs({'jmp 0x240001005', 'mov ah, [r8]', 'mov eax, [0x100000000]'}) do\n"
          "  local b,e = umf.assemble(s, 0x140001000)\n"
          "  assert(b == nil and type(e) == 'string' and #e > 0)\n"
          "end\n"), "Lua assemble refuses far branches and invalid memory/REX operands");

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
        "end, { priority = 5 })\n";
    CHECK(umf_lua_run_string(L, script), "run Lua hook script");

    int r = (int)call(2, 3);
    CHECK(r == 105, "C call redirected through Lua (orig 5 + 100)");

    /* Second call: confirm the hook persists and stays correct. */
    CHECK((int)call(10, 20) == 130, "Lua hook stable across calls (30 + 100)");

    /* Unhook via the registry and confirm restoration. */
    UmfHookTarget* t = umf_hook_registry_find(taddr);
    CHECK(t != NULL, "find Lua hook target");
    if (t) {
        umf_queue_hook_disable(t);
        umf_apply_pending_batch();
        CHECK((int)call(2, 3) == 5, "target restored after unhook");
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

    umf_lua_destroy_sandbox(L);
    umf_shutdown();
    CHECK(1, "umf_shutdown after Lua hook tests");
}
