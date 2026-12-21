// test_trace.cpp — function call tracer: install on a C function, call it 1000
// times with a known distribution, verify histograms, returns, timing and JSON,
// plus the observation-only (no skip / no mutate) invariant (ADR-034).
// Compiled into umf_test (builds with the runtime library).
#include "umf/umf.h"
#include "test_framework.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <windows.h>

/* Target functions: a fixed calling convention, volatile to defeat inlining. */
typedef int (*target4_fn)(int a, int b, int c, int d);
typedef int (*target2_fn)(int a, int b);
typedef int (*target_rec_fn)(int n);

static int __declspec(noinline) trace_target_rec(int n) {
    volatile int v = n;
    if (v <= 1) return 1;
    return v + trace_target_rec(v - 1);
}

static int __declspec(noinline) trace_target4(int a, int b, int c, int d) {
    volatile int r = a * 3 + b + c - d;
    return r;
}

static int __declspec(noinline) trace_target2(int a, int b) {
    volatile int r = a - b;
    return r;
}

void run_trace_tests(void) {
    if (!umf_init()) {
        CHECK(0, "umf_init succeeded");
        return;
    }
    CHECK(1, "umf_init succeeded");

    UmfMitigationStatus m;
    umf_detect_all_mitigations(&m);
    bool inline_ok = (umf_viable_strategies(&m) & UMF_STRAT_INLINE) &&
                     umf_can_write_code_page(&m);
    if (!inline_ok) {
        printf("  [skip] trace hooking unavailable on this host (ACG/HVCI)\n");
        umf_shutdown();
        return;
    }

    volatile target4_fn call4 = trace_target4;
    volatile target2_fn call2 = trace_target2;
    CHECK(call4(1, 2, 3, 4) == 4, "baseline: target4 returns a*3+b+c-d");

    /* Start a trace capped at 0 (unlimited) on target4. */
    CHECK(umf_trace_start((uintptr_t)call4, 0), "trace installs on the target function");
    CHECK(umf_trace_active(), "trace reports active after install");
    CHECK(umf_trace_count() == 0, "trace starts with an empty ring");

    /* 1000 calls with a known distribution: a cycles 0..4, b = 7 (constant),
     * c = i % 10, d = 2. */
    for (int i = 0; i < 1000; ++i) {
        int a = i % 5;
        int b = 7;
        int c = i % 10;
        int d = 2;
        volatile int r = call4(a, b, c, d);
        (void)r;
    }
    /* Also exercise XMM arguments through a float-returning path. */
    CHECK(umf_trace_count() >= 1000, "trace recorded 1000+ calls");
    CHECK(umf_trace_valid_count() == 1000, "trace valid ring entries = 1000 (within the 16K ring)");

    CHECK(umf_trace_stop(), "trace stops and restores the original entry");
    CHECK(!umf_trace_active(), "trace is inactive after stop");
    CHECK(call4(1, 2, 3, 4) == 4, "original behaviour restored after stop");

    /* Histograms: rcx (a) has 5 values each 200 times; rdx (b) is constant 7
     * with 1000; r8 (c) has 10 values each 100. */
    {
        uint64_t vals[16], cnts[16];
        int k = umf_trace_histogram(0, vals, cnts, 5);
        CHECK(k == 5, "rcx histogram has 5 distinct values");
        bool all200 = true;
        for (int i = 0; i < k; ++i) if (cnts[i] != 200) all200 = false;
        CHECK(all200, "rcx histogram counts are 200 for every value");
        bool saw0 = false, saw4 = false;
        for (int i = 0; i < k; ++i) { if (vals[i] == 0) saw0 = true; if (vals[i] == 4) saw4 = true; }
        CHECK(saw0 && saw4, "rcx histogram covers 0..4");

        k = umf_trace_histogram(1, vals, cnts, 5);
        CHECK(k == 1 && vals[0] == 7 && cnts[0] == 1000, "rdx histogram shows constant 7 x1000");

        k = umf_trace_histogram(2, vals, cnts, 10);
        CHECK(k == 10, "r8 histogram has 10 distinct values");
        bool all100 = true;
        for (int i = 0; i < k; ++i) if (cnts[i] != 100) all100 = false;
        CHECK(all100, "r8 histogram counts are 100 per value");

        k = umf_trace_histogram(3, vals, cnts, 5);
        CHECK(k == 1 && vals[0] == 2 && cnts[0] == 1000, "r9 histogram shows constant 2 x1000");
    }

    /* Return value capture: rax = a*3 + 7 + c - 2 = 3a + c + 5.
     * Histogram bucket for a=0,c=0 must be 5; for a=4,c=9 must be 26. */
    {
        uint64_t vals[64], cnts[64];
        int k = umf_trace_histogram(8, vals, cnts, 64); /* vals/cnts are 16 entries */
        bool saw5 = false, saw26 = false;
        for (int i = 0; i < k; ++i) {
            if (vals[i] == 5) saw5 = true;
            if (vals[i] == 26) saw26 = true;
        }
        CHECK(saw5 && saw26, "rax histogram contains the expected return values (5 and 26)");
        uint64_t total = 0;
        for (int i = 0; i < k; ++i) total += cnts[i];
        CHECK(total == 1000, "rax histogram counts sum to 1000");
    }

    /* Timing: inter-call gap (entry-to-entry), positive min/avg/max with
     * min <= avg <= max. */
    {
        uint64_t min_ns = 0, avg_ns = 0, max_ns = 0;
        CHECK(umf_trace_timing(&min_ns, &avg_ns, &max_ns), "timing is available after 1000 calls");
        CHECK(min_ns <= avg_ns && avg_ns <= max_ns, "timing min <= avg <= max");
        CHECK(max_ns > 0, "timing max is positive");
    }

    /* Strong correlation: return depends on rcx (a), so the rcx correlation
     * should be strong; rdx is constant so it has no spread. */
    {
        UmfTraceCorrBin bins[8];
        double r2 = 0;
        int used = umf_trace_correlation(0, bins, 8, &r2);
        CHECK(used >= 2 && r2 >= 0.8, "rcx/return correlation is strong (r2 >= 0.8)");
        used = umf_trace_correlation(1, bins, 8, &r2);
        CHECK(used == 0, "constant rdx produces no correlation bins");
    }

    /* JSON summary: bounded, valid-ish, includes function/count/timing/hists. */
    {
        char* json = (char*)malloc(128 * 1024);
        CHECK(json != NULL, "json buffer allocated");
        if (json) {
            bool ok = umf_trace_write_json(json, 128 * 1024);
            CHECK(ok, "trace JSON summary is written within the buffer");
            CHECK(json[0] == '{' && json[strlen(json) - 1] == '}', "trace JSON is a balanced object");
            CHECK(strstr(json, "\"count\":1000") != NULL, "trace JSON reports the call count");
            CHECK(strstr(json, "\"timing\"") != NULL && strstr(json, "\"registers\"") != NULL,
                  "trace JSON includes timing and registers");
            CHECK(strstr(json, "\"correlations\"") != NULL, "trace JSON includes correlations");
            /* Bug 5 regression: the traced address survives stop and is persisted. */
            char expectedAddr[32];
            snprintf(expectedAddr, sizeof(expectedAddr), "\"function\":\"0x%llX\"",
                     (unsigned long long)(uintptr_t)call4);
            CHECK(strstr(json, expectedAddr) != NULL,
                  "trace JSON persists the traced function address after stop");
            CHECK(strstr(json, "\"function\":\"0x0\"") == NULL,
                  "trace JSON never writes function 0x0 after a real trace");
            /* Bug 4 regression: inter-call timing is nonzero for spaced calls. */
            {
                const char* p = strstr(json, "\"avgNs\":");
                unsigned long long avg = p ? strtoull(p + (sizeof("\"avgNs\":") - 1), NULL, 10) : 0;
                CHECK(avg > 0, "trace JSON timing reflects the gap between calls (avg > 0)");
            }
            free(json);
        }
    }

    /* Observation-only invariant: arguments are passed through unchanged and
     * the original is never skipped (verified by the arithmetic result above),
     * and read records the exact arguments. */
    {
        UmfTraceHit h;
        CHECK(umf_trace_read(0, &h), "trace hit 0 is readable");
        CHECK(h.rcx == 0 && h.rdx == 7 && h.r8 == 0 && h.r9 == 2,
              "hit 0 recorded the exact incoming argument registers");
        CHECK(h.rax == 5, "hit 0 recorded the return value in rax");
        CHECK(h.end_tick >= h.tick && h.tick != 0, "hit 0 has entry/return timestamps");
    }

    /* Cap: max_calls limits how many calls are recorded; the target still runs. */
    {
        CHECK(umf_trace_start((uintptr_t)call4, 50), "trace restarts with a 50-call cap");
        for (int i = 0; i < 200; ++i) {
            volatile int r = call4(i % 5, 7, i % 10, 2);
            (void)r;
        }
        int last = call4(4, 7, 9, 2);
        CHECK(last == 26, "capped trace still runs the original function correctly");
        CHECK(umf_trace_count() == 50, "call cap stops recording after 50 calls");
        CHECK(umf_trace_valid_count() == 50, "valid entries = the cap");
        CHECK(umf_trace_stop(), "capped trace stops cleanly");
    }

    /* Ring overflow: more than 16384 calls keeps the newest entries and does
     * not crash or overrun. */
    {
        CHECK(umf_trace_start((uintptr_t)call2, 0), "trace installs on the second target");
        for (int i = 0; i < 17000; ++i) {
            volatile int r = call2(i, 1);
            (void)r;
        }
        CHECK(umf_trace_count() == 17000, "ring overflow records the total count");
        CHECK(umf_trace_valid_count() == UMF_TRACE_HIT_COUNT, "valid entries are capped at the ring size");
        UmfTraceHit newest;
        CHECK(umf_trace_read(UMF_TRACE_HIT_COUNT - 1, &newest) && newest.sequence == 16999,
              "newest ring entry is the latest call");
        CHECK(umf_trace_stop(), "overflow trace stops cleanly");
    }

    /* Recursion: per-thread shadow stack preserves outer return addresses and
     * degrades gracefully past depth 64 without crashing or losing call counts. */
    {
        volatile target_rec_fn callRec = trace_target_rec;
        CHECK(umf_trace_start((uintptr_t)callRec, 0), "trace installs on a recursive target");
        int sum6 = callRec(6);
        CHECK(sum6 == 21, "recursive target returns exact value (sum 1..6 = 21)");
        CHECK(umf_trace_count() == 6, "recursive trace counts all 6 invocations");
        UmfTraceHit outer;
        CHECK(umf_trace_read(0, &outer) && outer.rcx == 6 && outer.rax == 21,
              "recursive outer frame records exact arg=6 and return=21");
        int sum80 = callRec(80);
        CHECK(sum80 == 3240, "deep recursion (>64 shadow frames) returns exact value without crashing");
        CHECK(umf_trace_count() == 86, "deep recursion still counts every call (6 + 80 = 86)");
        CHECK(umf_trace_stop(), "recursive trace stops cleanly");
    }

    /* Bug 4: entry-to-entry gap for calls spaced ~20 ms must read ~20 ms, not
     * the ~0.3 ns duration of a single instruction. Runs on a fresh trace so
     * earlier ring checks keep their original hits. */
    {
        CHECK(umf_trace_start((uintptr_t)call2, 0), "trace starts for inter-call timing test");
        for (int i = 0; i < 6; ++i) {
            volatile int r = call2(i, 1);
            (void)r;
            if (i < 5) Sleep(20);
        }
        CHECK(umf_trace_stop(), "trace stops after inter-call timing test");
        uint64_t min_ns = 0, avg_ns = 0, max_ns = 0;
        CHECK(umf_trace_timing(&min_ns, &avg_ns, &max_ns), "timing is available for spaced calls");
        CHECK(avg_ns >= 10ull * 1000ull * 1000ull && avg_ns <= 200ull * 1000ull * 1000ull,
              "timing avg is the ~20 ms gap between calls, not a per-call duration");
    }

    /* Refusals: zero/invalid target and double start. */
    {
        CHECK(!umf_trace_start(0, 0), "trace refuses a zero target");
        CHECK(umf_trace_start((uintptr_t)call4, 0), "trace starts for double-start test");
        CHECK(!umf_trace_start((uintptr_t)call4, 0), "trace refuses a second concurrent start");
        CHECK(!umf_trace_set_capacity(8192), "trace refuses ring resize while active");
        CHECK(umf_trace_stop(), "trace stops after double-start refusal");
    }

    /* ADR-037: configurable trace ring capacity (4096..65536) and drop counter. */
    {
        CHECK(!umf_trace_set_capacity(1024), "trace refuses ring capacity below 4096");
        CHECK(!umf_trace_set_capacity(100000), "trace refuses ring capacity above 65536");
        CHECK(umf_trace_set_capacity(4096) && umf_trace_capacity() == 4096,
              "trace accepts 4096 ring capacity while idle");
        CHECK(umf_trace_start((uintptr_t)call2, 0), "trace starts with 4096 ring capacity");
        for (int i = 0; i < 5000; ++i) {
            volatile int r = call2(i, 1);
            (void)r;
        }
        CHECK(umf_trace_stop(), "trace stops after 4096-ring overflow test");
        CHECK(umf_trace_count() == 5000 && umf_trace_valid_count() == 4096 &&
              umf_trace_dropped() == 904,
              "trace reports exact dropped count (5000 - 4096 = 904)");
        char jbuf[32768];
        CHECK(umf_trace_write_json(jbuf, sizeof(jbuf)) &&
              strstr(jbuf, "\"capacity\":4096") != NULL &&
              strstr(jbuf, "\"dropped\":904") != NULL,
              "trace JSON includes configured capacity and exact dropped count");
        CHECK(umf_trace_set_capacity(UMF_TRACE_RING_DEFAULT), "trace restores default 16384 capacity");
    }

    umf_shutdown();
    CHECK(1, "umf_shutdown without crash");
}
