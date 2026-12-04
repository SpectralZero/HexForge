/*
 * umf_scan.c — §SCAN: value scanner (first/next scan)
 *
 * A Cheat-Engine-style scanner on top of the §MEM layer: find a value, take
 * an action in the app, then narrow the candidate set. Values are read
 * through umf_mem_read (fault-guarded, capability-gated), and only committed
 * readable regions are scanned. Alignment follows the value width so a
 * 4-byte int is only matched on 4-byte boundaries.
 */

#include "umf/umf.h"

#define UMF_SCAN_MAX_RESULTS (1 << 20)   /* cap: 1M addresses */

struct UmfScanSession {
    UmfScanType type;
    size_t      width;
    void**      addrs;
    int         count;
    int         capacity;
    volatile LONG cancelled;   /* set by umf_scan_cancel from another thread */
};

static size_t type_width(UmfScanType t) {
    switch (t) {
        case UMF_SCAN_I8:  return 1;
        case UMF_SCAN_I16: return 2;
        case UMF_SCAN_I32: return 4;
        case UMF_SCAN_I64: return 8;
        case UMF_SCAN_F32: return 4;
        case UMF_SCAN_F64: return 8;
    }
    return 4;
}

/* A value read from target memory, kept in its exact type. The runtime's public
 * scanner once took a `double` for every scan, which collapses an i64 above 2^53
 * (0x0020000000000001 rounds to 0x0020000000000000), so exact i64 scans silently
 * missed real matches. Integer scans now compare i64 exactly; float scans keep
 * double. */
typedef struct {
    bool    isFloat;
    int64_t i;
    double  f;
} ScanNumber;

static bool type_is_float(UmfScanType t) { return t == UMF_SCAN_F32 || t == UMF_SCAN_F64; }

/* Read the value at p (as `type`) exactly. Returns false on failure. */
static bool read_number(UmfScanType type, const void* p, ScanNumber* out) {
    out->isFloat = type_is_float(type);
    switch (type) {
        case UMF_SCAN_I8:  { int8_t  v; if (!umf_mem_read(p, &v, 1)) return false; out->i = v; return true; }
        case UMF_SCAN_I16: { int16_t v; if (!umf_mem_read(p, &v, 2)) return false; out->i = v; return true; }
        case UMF_SCAN_I32: { int32_t v; if (!umf_mem_read(p, &v, 4)) return false; out->i = v; return true; }
        case UMF_SCAN_I64: { int64_t v; if (!umf_mem_read(p, &v, 8)) return false; out->i = v; return true; }
        case UMF_SCAN_F32: { float   v; if (!umf_mem_read(p, &v, 4)) return false; out->f = v; return true; }
        case UMF_SCAN_F64: { double  v; if (!umf_mem_read(p, &v, 8)) return false; out->f = v; return true; }
    }
    return false;
}

static bool number_matches(UmfScanCompare cmp, const ScanNumber* cur, const ScanNumber* want) {
    if (cur->isFloat || want->isFloat) {
        const double a = cur->isFloat ? cur->f : (double)cur->i;
        const double b = want->isFloat ? want->f : (double)want->i;
        switch (cmp) {
            case UMF_SCAN_EXACT:     return a == b;
            case UMF_SCAN_CHANGED:   return a != b;
            case UMF_SCAN_INCREASED: return a >  b;
            case UMF_SCAN_DECREASED: return a <  b;
        }
        return false;
    }
    /* Both integer: compare without a double round-trip. */
    switch (cmp) {
        case UMF_SCAN_EXACT:     return cur->i == want->i;
        case UMF_SCAN_CHANGED:   return cur->i != want->i;
        case UMF_SCAN_INCREASED: return cur->i >  want->i;
        case UMF_SCAN_DECREASED: return cur->i <  want->i;
    }
    return false;
}

/* Legacy helper: read into a double (used only by the double-API wrappers and
 * umf_scan_value_at). Lossy for i64 above 2^53, which is why the _ex API exists. */
static bool read_value(UmfScanType type, const void* p, double* out) {
    ScanNumber n;
    if (!read_number(type, p, &n)) return false;
    *out = n.isFloat ? n.f : (double)n.i;
    return true;
}

static bool region_scan_ok(uint32_t protect) {
    DWORD p = protect & 0xFF;
    return !(protect & PAGE_GUARD) &&
           (p == PAGE_READONLY || p == PAGE_READWRITE ||
            p == PAGE_EXECUTE_READ || p == PAGE_EXECUTE_READWRITE ||
            p == PAGE_WRITECOPY || p == PAGE_EXECUTE_WRITECOPY);
}

static void session_push(UmfScanSession* s, void* addr) {
    if (s->count >= UMF_SCAN_MAX_RESULTS) return;
    if (s->count >= s->capacity) {
        int cap = s->capacity ? s->capacity * 2 : 1024;
        if (cap > UMF_SCAN_MAX_RESULTS) cap = UMF_SCAN_MAX_RESULTS;
        void** na = (void**)realloc(s->addrs, (size_t)cap * sizeof(void*));
        if (!na) return;
        s->addrs = na;
        s->capacity = cap;
    }
    s->addrs[s->count++] = addr;
}

UmfScanSession* umf_scan_first_ex(UmfScanType type, UmfScanValueEx value) {
    UmfScanSession* s = (UmfScanSession*)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->type  = type;
    s->width = type_width(type);

    ScanNumber want;
    want.isFloat = type_is_float(type);
    want.i = value.i64;
    want.f = value.f64;

    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uintptr_t addr = (uintptr_t)si.lpMinimumApplicationAddress;
    uintptr_t limit = (uintptr_t)si.lpMaximumApplicationAddress;

    while (addr < limit && s->count < UMF_SCAN_MAX_RESULTS) {
        if (InterlockedCompareExchange(&s->cancelled, 0, 0)) break;
        MEMORY_BASIC_INFORMATION mbi;
        if (VirtualQuery((void*)addr, &mbi, sizeof(mbi)) == 0) break;

        uintptr_t region_end = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;

        if (mbi.State == MEM_COMMIT && region_scan_ok(mbi.Protect) &&
            mbi.RegionSize <= (64ULL << 20)) {   /* skip giant regions */
            uint8_t* base = (uint8_t*)mbi.BaseAddress;
            bool regionCancelled = false;
            for (size_t off = 0; off + s->width <= mbi.RegionSize;
                 off += s->width) {
                if ((off & 0xFFFFF) == 0 && InterlockedCompareExchange(&s->cancelled, 0, 0)) {
                    regionCancelled = true;
                    break;
                }
                void* p = base + off;
                /* Align to the value width within the region. */
                if (((uintptr_t)p % s->width) != 0) continue;

                ScanNumber cur;
                if (!read_number(s->type, p, &cur)) continue;
                if (number_matches(UMF_SCAN_EXACT, &cur, &want)) session_push(s, p);
                if (s->count >= UMF_SCAN_MAX_RESULTS) break;
            }
            if (regionCancelled) break;
        }

        if (region_end <= addr) break;
        addr = region_end;
    }

    UMF_INFO("Scan: %d result(s) (type %d)", s->count, type);
    return s;
}

UmfScanSession* umf_scan_first(UmfScanType type, double value) {
    UmfScanValueEx v;
    v.i64 = (int64_t)value;
    v.f64 = value;
    return umf_scan_first_ex(type, v);
}

int umf_scan_next_ex(UmfScanSession* s, UmfScanCompare compare, UmfScanValueEx value) {
    if (!s) return 0;

    ScanNumber want;
    want.isFloat = type_is_float(s->type);
    want.i = value.i64;
    want.f = value.f64;

    int kept = 0;
    for (int i = 0; i < s->count; i++) {
        if ((i & 0x3FFF) == 0 && InterlockedCompareExchange(&s->cancelled, 0, 0)) {
            /* Cancelled: publish the prefix examined so far, never lose results. */
            s->count = kept;
            UMF_INFO("Scan next: cancelled after %d result(s)", kept);
            return kept;
        }
        ScanNumber cur;
        if (!read_number(s->type, s->addrs[i], &cur)) continue;   /* unreadable → drop */
        if (number_matches(compare, &cur, &want))
            s->addrs[kept++] = s->addrs[i];
    }
    s->count = kept;
    UMF_INFO("Scan next: %d result(s) remain", kept);
    return kept;
}

int umf_scan_next(UmfScanSession* s, UmfScanCompare compare, double value) {
    UmfScanValueEx v;
    v.i64 = (int64_t)value;
    v.f64 = value;
    return umf_scan_next_ex(s, compare, v);
}

void umf_scan_cancel(UmfScanSession* s) {
    if (s) InterlockedExchange(&s->cancelled, 1);
}

bool umf_scan_is_cancelled(UmfScanSession* s) {
    return s && InterlockedCompareExchange(&s->cancelled, 0, 0) != 0;
}

int umf_scan_results(UmfScanSession* s, void** out, int max) {
    if (!s || !out || max <= 0) return 0;
    int n = s->count < max ? s->count : max;
    for (int i = 0; i < n; i++) out[i] = s->addrs[i];
    return n;
}

int umf_scan_count(UmfScanSession* s) { return s ? s->count : 0; }

bool umf_scan_value_at(UmfScanSession* s, int i, double* out) {
    if (!s || !out || i < 0 || i >= s->count) return false;
    return read_value(s->type, s->addrs[i], out);
}

bool umf_scan_addr_at(UmfScanSession* s, int i, void** out) {
    if (!s || !out || i < 0 || i >= s->count) return false;
    *out = s->addrs[i];
    return true;
}

bool umf_scan_value_at_ex(UmfScanSession* s, int i, UmfScanValueEx* out) {
    if (!s || !out || i < 0 || i >= s->count) return false;
    ScanNumber n;
    if (!read_number(s->type, s->addrs[i], &n)) return false;
    out->i64 = n.i;
    out->f64 = n.f;
    return true;
}

void umf_scan_free(UmfScanSession* s) {
    if (!s) return;
    free(s->addrs);
    free(s);
}
