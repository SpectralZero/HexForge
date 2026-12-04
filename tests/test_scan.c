/*
 * test_scan.c — §SCAN value-scanner tests.
 *
 * Scans the whole process for a unique magic value placed in a large static
 * buffer, then narrows via next-scan as the value changes.
 */
#include "umf/umf.h"
#include "test_framework.h"

#include <stdint.h>

/* A large, uniquely-valued region to scan. Pad so the magic int is aligned. */
static uint8_t g_arena[64 * 1024];
static uint32_t* g_health = (uint32_t*)0;

void run_scan_tests(void) {
    umf_mem_set_owner(NULL);   /* trusted */

    /* Place a value unlikely to appear elsewhere in memory. */
    for (size_t i = 0; i < sizeof(g_arena); i += 4)
        ((uint32_t*)g_arena)[i / 4] = 0x5A5A0000u + (uint32_t)(i / 4);
    g_health = (uint32_t*)(g_arena + 0x1000);
    *g_health = 0x12345678u;

    /* ── First scan for the exact value ── */
    UmfScanSession* s = umf_scan_first(UMF_SCAN_I32, 0x12345678u);
    CHECK(s != NULL, "first scan begins");

    void* results[64];
    int n = umf_scan_results(s, results, 64);
    CHECK(n >= 1, "first scan finds at least one match");

    bool found = false;
    for (int i = 0; i < n; i++) if (results[i] == (void*)g_health) found = true;
    CHECK(found, "first scan found our health address");

    /* ── Narrow: change the value, scan for 'decreased' (from old value) ── */
    *g_health = 0x12345678u - 100;
    int kept = umf_scan_next(s, UMF_SCAN_DECREASED, 0x12345678u);
    CHECK(kept >= 1, "next scan keeps decreased value");

    n = umf_scan_results(s, results, 64);
    found = false;
    for (int i = 0; i < n; i++) if (results[i] == (void*)g_health) found = true;
    CHECK(found, "health address survives the decrease scan");

    /* ── Value-at: read it back through the session ── */
    int hit_index = -1;
    for (int i = 0; i < n; i++) if (results[i] == (void*)g_health) hit_index = i;
    double v = 0;
    CHECK(hit_index >= 0 && umf_scan_value_at(s, hit_index, &v),
          "scan_value_at reads the current value");
    CHECK((uint32_t)v == 0x12345678u - 100, "scanned value matches memory");

    /* ── Exact narrow to a single known value ── */
    int single = umf_scan_next(s, UMF_SCAN_EXACT, (double)(0x12345678u - 100));
    CHECK(single >= 1, "exact narrow keeps the current value");

    umf_scan_free(s);

    /* ── Float scan (sanity) ── */
    static volatile float g_float = 1234.5f;
    UmfScanSession* sf = umf_scan_first(UMF_SCAN_F32, 1234.5f);
    CHECK(sf != NULL, "float first scan begins");
    if (sf) {
        void* fr[256];
        int fn = umf_scan_results(sf, fr, 256);
        bool ff = false;
        for (int i = 0; i < fn; i++) if (fr[i] == (void*)&g_float) ff = true;
        CHECK(ff, "float scan finds the float address");
        umf_scan_free(sf);
    }

    /* ── Cancellation: a pre-cancelled scan stops at once and reports it ── */
    {
        UmfScanSession* sc = umf_scan_first(UMF_SCAN_I32, 0x12345678u);
        CHECK(sc != NULL, "cancel: scan session begins");
        if (sc) {
            umf_scan_cancel(sc);
            CHECK(umf_scan_is_cancelled(sc), "cancel: the flag is observable");
            /* The cancel was set before this call; first-scan already ran, so this
             * proves next-scan honours the flag at its checkpoint. */
            int keptc = umf_scan_next(sc, UMF_SCAN_EXACT, 0x12345678u);
            CHECK(keptc == 0, "cancel: a cancelled next-scan keeps nothing new");
            umf_scan_free(sc);
        }
        /* A fresh session is not cancelled. */
        UmfScanSession* sn = umf_scan_first(UMF_SCAN_I32, 0x12345678u);
        CHECK(sn != NULL && !umf_scan_is_cancelled(sn), "cancel: a fresh session is not cancelled");
        if (sn) umf_scan_free(sn);
    }

    /* ── Exact i64: a value above 2^53 must match without a double round-trip ──
     * 0x0020000000000001 rounds to 0x0020000000000000 as a double, so the legacy
     * double API cannot distinguish it. The _ex API compares i64 exactly. */
    {
        static volatile int64_t big = 0;
        big = (int64_t)0x0020000000000001LL;   /* 2^53 + 1, unrepresentable as double */
        UmfScanValueEx want;
        want.i64 = (int64_t)0x0020000000000001LL;
        want.f64 = 0;

        UmfScanSession* se = umf_scan_first_ex(UMF_SCAN_I64, want);
        CHECK(se != NULL, "i64 exact: first scan begins");
        if (se) {
            void* r[64];
            int rn = umf_scan_results(se, r, 64);
            bool hit = false;
            for (int i = 0; i < rn; i++) if (r[i] == (void*)&big) hit = true;
            CHECK(hit, "i64 exact: an i64 above 2^53 is found by exact comparison");

            UmfScanValueEx got;
            int idx = -1;
            for (int i = 0; i < rn; i++) if (r[i] == (void*)&big) idx = i;
            CHECK(idx >= 0 && umf_scan_value_at_ex(se, idx, &got) && got.i64 == want.i64,
                  "i64 exact: value_at_ex returns the exact 64-bit value");

            void* addr = NULL;
            CHECK(idx >= 0 && umf_scan_addr_at(se, idx, &addr) && addr == (void*)&big,
                  "scan_addr_at returns the matching address (a script can write to it)");
            CHECK(!umf_scan_addr_at(se, -1, &addr) && !umf_scan_addr_at(se, 999999, &addr),
                  "scan_addr_at refuses an out-of-range index");
            umf_scan_free(se);
        }

        /* The legacy double entry point cannot represent 2^53+1: (double)want.i64
         * equals (double)(want.i64 - 1), proving why _ex exists. */
        double approx = (double)want.i64;
        CHECK(approx == (double)(want.i64 - 1),
              "i64 exact: a double round-trip collapses 2^53+1 (documents the _ex rationale)");
    }

    /* ── Scoped scans: module, explicit range, writable-only ──────────────────
     * A whole-process scan is the slow path. These confine it so a script can
     * scan a heap-ish value quickly, and prove an unresolved scope does not
     * silently fall back to a full scan. */
    {
        static volatile int32_t scope_probe = 0;
        scope_probe = (int32_t)0x0BADF00D;
        UmfScanValueEx v;
        v.i64 = (int64_t)scope_probe;
        v.f64 = (double)scope_probe;

        UmfScanSession* sm = umf_scan_first_scope_ex(
            UMF_SCAN_I32, v, UMF_SCAN_SCOPE_MODULE, NULL, NULL, 0);
        CHECK(sm != NULL, "scope: module scan of the main executable begins");
        if (sm) {
            void* r[64];
            int rn = umf_scan_results(sm, r, 64);
            bool hit = false;
            for (int i = 0; i < rn; i++) if (r[i] == (void*)(intptr_t)&scope_probe) hit = true;
            CHECK(hit, "scope: the module scan finds the probe in the image");
            umf_scan_free(sm);
        }

        UmfScanSession* sr = umf_scan_first_scope_ex(
            UMF_SCAN_I32, v, UMF_SCAN_SCOPE_RANGE, NULL,
            (const void*)(intptr_t)&scope_probe, sizeof(scope_probe));
        CHECK(sr != NULL, "scope: explicit range scan begins");
        if (sr) {
            void* addr = NULL;
            CHECK(umf_scan_count(sr) == 1 && umf_scan_addr_at(sr, 0, &addr) &&
                  addr == (void*)(intptr_t)&scope_probe,
                  "scope: an exact range returns exactly the probe address");
            umf_scan_free(sr);
        }

        UmfScanSession* sw = umf_scan_first_scope_ex(
            UMF_SCAN_I32, v, UMF_SCAN_SCOPE_WRITABLE, NULL, NULL, 0);
        CHECK(sw != NULL, "scope: writable-only scan begins");
        if (sw) {
            void* r[64];
            int rn = umf_scan_results(sw, r, 64);
            bool hit = false;
            for (int i = 0; i < rn; i++) if (r[i] == (void*)(intptr_t)&scope_probe) hit = true;
            CHECK(hit, "scope: writable-only finds the probe (data is writable)");
            umf_scan_free(sw);
        }

        CHECK(umf_scan_first_scope_ex(UMF_SCAN_I32, v, UMF_SCAN_SCOPE_MODULE,
                                      "definitely_not_a_loaded_module.dll", NULL, 0) == NULL,
              "scope: an unloaded module returns NULL (no silent whole-process scan)");
        CHECK(umf_scan_first_scope_ex(UMF_SCAN_I32, v, UMF_SCAN_SCOPE_RANGE,
                                      NULL, NULL, 0) == NULL,
              "scope: an empty range returns NULL");
        CHECK(umf_scan_first_scope_ex((UmfScanType)99, v, UMF_SCAN_SCOPE_ALL,
                                      NULL, NULL, 0) == NULL,
              "scope: an invalid type returns NULL");
    }
}
