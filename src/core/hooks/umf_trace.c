/*
 * umf_trace.c — §TRACE: C-level per-function argument/return tracer (ADR-034).
 *
 * Installs an observation-only detour through the existing hook engine. The
 * generated stub captures the incoming GP registers and XMM0..3 low 64 bits,
 * calls trace_enter() (lock-free ring append; no mutex, no Lua), then restores
 * every argument register/flags and jumps to the original trampoline after
 * replacing the caller's return address with a post-return stub. The post stub
 * captures RAX and XMM0 after the original returns, calls trace_on_return()
 * (which fills the result and returns the caller's original return address),
 * restores the result registers and jumps back to the caller.
 *
 * Arguments are never modified and the original is never skipped. The stack
 * layout seen by the original is identical to an unhooked call, including
 * stack-passed arguments beyond the fourth.
 *
 * Ring: fixed UmfTraceHit-capacity array (16384). One slot per in-flight call
 * is taken from a fixed table keyed by thread id; a token encodes the call's
 * sequence so the post stub cannot write a stale result into a reused slot.
 */
#include "umf/umf.h"

#include <math.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define UMF_TRACE_RING       UMF_TRACE_RING_MAX
#define UMF_TRACE_RELAY_OFF  0x400u
#define UMF_TRACE_POST_OFF   0x480u
#define UMF_TRACE_FRAME      0x118u   /* 0x118 % 16 == 8: RSP aligns after sub */

/* Stub frame offsets. [rsp+0x00..0x1F] is the shadow space for calls. */
#define ST_RCX    0x20
#define ST_RDX    0x28
#define ST_R8     0x30
#define ST_R9     0x38
#define ST_XMM0   0x40
#define ST_XMM1   0x48
#define ST_XMM2   0x50
#define ST_XMM3   0x58
#define ST_RAX    0x60
#define ST_FLAGS  0x68
#define ST_RBX    0x70
#define ST_ARGS   0x80   /* 8 qwords: rcx,rdx,r8,r9,xmm0..3 low 64 */

#define UMF_TRACE_MAX_DEPTH 64

typedef struct {
    volatile LONG64 seq;      /* published sequence; -1 while being written */
    uint64_t rcx, rdx, r8, r9;
    uint64_t xmm0, xmm1, xmm2, xmm3;
    uint64_t rax;             /* result, written by trace_post */
    uint64_t xmm0_ret;        /* XMM0 low 64 after the original returns */
    uint64_t tick;
    uint64_t endTick;
} TraceRingHit;

typedef struct {
    uint64_t retAddr;     /* caller return address */
    LONG64   seq;         /* ring sequence number */
    LONG     generation;  /* trace generation when pushed */
} TraceFrame;

static TraceRingHit g_ring[UMF_TRACE_RING_MAX];
static volatile LONG   g_trace_ring_cap = (LONG)UMF_TRACE_RING_DEFAULT;
static volatile LONG64 g_trace_seq = 0;       /* calls recorded (monotonic) */
static volatile LONG   g_trace_active = 0;
static volatile LONG64 g_trace_max = 0;       /* 0 = unlimited */
static volatile LONG   g_trace_generation = 0;
static uintptr_t       g_trace_target = 0;
static uintptr_t       g_trace_last_target = 0;  /* survives stop for trace JSON */
static uint8_t*        g_trace_stub = NULL;
static UmfTrampolineSlot* g_trace_slot = NULL;
static void*           g_trace_original = NULL;
static LARGE_INTEGER   g_trace_freq = {0};
static volatile LONG   g_trace_freq_ready = 0;

static uint64_t trace_qpc(void) {
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return (uint64_t)c.QuadPart;
}

static void trace_ensure_freq(void) {
    if (InterlockedCompareExchange(&g_trace_freq_ready, 1, 0) == 0) {
        QueryPerformanceFrequency(&g_trace_freq);
    }
}

/* ── lock-free per-thread shadow stack for post-return capture ──
 * Each thread owns a bounded return-address stack so recursive calls push and
 * pop cleanly without clobbering outer return addresses or contending on a
 * shared table. Calls deeper than UMF_TRACE_MAX_DEPTH still record entry
 * arguments in the ring and leave the caller return address untouched. */
static __declspec(thread) TraceFrame t_trace_stack[UMF_TRACE_MAX_DEPTH];
static __declspec(thread) int        t_trace_depth = 0;

static uint64_t trace_enter(uint64_t* args, uint64_t retAddr, uint64_t postStub) {
    if (!InterlockedCompareExchange(&g_trace_active, 1, 1)) return 0;
    const uint64_t tick = trace_qpc();

    const LONG64 max = g_trace_max;
    /* reserve a sequence only if under the cap (atomic compare-exchange). */
    LONG64 seq = InterlockedCompareExchange64(&g_trace_seq, 0, 0);
    for (;;) {
        if (max > 0 && seq >= max) return 0;
        const LONG64 prev = InterlockedCompareExchange64(&g_trace_seq, seq + 1, seq);
        if (prev == seq) break;
        seq = prev;
    }
    const uint32_t cap = (uint32_t)InterlockedCompareExchange(&g_trace_ring_cap, 0, 0);
    const uint32_t ringSlot = (uint32_t)(seq % (LONG64)cap);
    TraceRingHit* h = &g_ring[ringSlot];
    InterlockedExchange64(&h->seq, -1);
    h->rcx = args[0];
    h->rdx = args[1];
    h->r8  = args[2];
    h->r9  = args[3];
    h->xmm0 = args[4];
    h->xmm1 = args[5];
    h->xmm2 = args[6];
    h->xmm3 = args[7];
    h->rax = 0;
    h->xmm0_ret = 0;
    h->tick = tick;
    h->endTick = 0;
    InterlockedExchange64(&h->seq, seq);

    if (t_trace_depth < 0 || t_trace_depth >= UMF_TRACE_MAX_DEPTH) {
        return 0;
    }
    TraceFrame* f = &t_trace_stack[t_trace_depth++];
    f->retAddr = retAddr;
    f->seq = seq;
    f->generation = InterlockedCompareExchange(&g_trace_generation, 0, 0);
    return postStub;   /* nonzero: the stub writes this over the caller return address */
}

/* Called by the post-return stub with the result registers. Pops the matching
 * per-thread shadow frame and returns the caller's original return address. */
static uint64_t trace_on_return(uint64_t resultRax, uint64_t xmm0low) {
    if (t_trace_depth <= 0) return 0;
    const TraceFrame f = t_trace_stack[--t_trace_depth];
    if (f.generation == InterlockedCompareExchange(&g_trace_generation, 0, 0)) {
        const uint32_t cap = (uint32_t)InterlockedCompareExchange(&g_trace_ring_cap, 0, 0);
        const uint32_t ringSlot = (uint32_t)(f.seq % (LONG64)cap);
        TraceRingHit* h = &g_ring[ringSlot];
        if (InterlockedCompareExchange64(&h->seq, f.seq, f.seq) == f.seq) {
            h->rax = resultRax;
            h->xmm0_ret = xmm0low;
            h->endTick = trace_qpc();
        }
    }
    return f.retAddr;
}

/* ── stub emitter ── */
static size_t emit_main_stub(uint8_t* p, void* enter, uintptr_t postStub) {
    size_t o = 0;
    const uint64_t enter64 = (uint64_t)(uintptr_t)enter;
#define E1(x) (p[o++] = (uint8_t)(x))
#define EN(ptr, n) (memcpy(p + o, (ptr), (n)), o += (n))
#define IMM64(v) do { uint64_t _v = (uint64_t)(v); memcpy(p + o, &_v, 8); o += 8; } while (0)
#define STORE_RSP(regop, rex, disp8) do { \
    p[o++] = (uint8_t)(rex); p[o++] = 0x89; \
    p[o++] = (uint8_t)(0x44 | ((regop) << 3)); p[o++] = 0x24; p[o++] = (uint8_t)(disp8); } while (0)
#define LOAD_RSP(regop, rex, disp8) do { \
    p[o++] = (uint8_t)(rex); p[o++] = 0x8B; \
    p[o++] = (uint8_t)(0x44 | ((regop) << 3)); p[o++] = 0x24; p[o++] = (uint8_t)(disp8); } while (0)
#define LOAD_RSP_D32(regop, rex, d32) do { \
    p[o++] = (uint8_t)(rex); p[o++] = 0x8B; p[o++] = (uint8_t)(0x84 | ((regop) << 3)); \
    p[o++] = 0x24; \
    uint32_t _u = (uint32_t)(d32); memcpy(p + o, &_u, 4); o += 4; } while (0)
#define STORE_RSP_D32(regop, rex, d32) do { \
    p[o++] = (uint8_t)(rex); p[o++] = 0x89; p[o++] = (uint8_t)(0x84 | ((regop) << 3)); \
    p[o++] = 0x24; \
    uint32_t _u = (uint32_t)(d32); memcpy(p + o, &_u, 4); o += 4; } while (0)

    /* Frame (16-byte aligned after sub). */
    E1(0x48); E1(0x81); E1(0xEC); E1(0x18); E1(0x01); E1(0x00); E1(0x00); /* sub rsp,0x118 */

    /* Save incoming GP args, XMM0..3 low 64, RAX, flags, RBX. */
    STORE_RSP(1, 0x48, ST_RCX);
    STORE_RSP(2, 0x48, ST_RDX);
    STORE_RSP(0, 0x4C, ST_R8);
    STORE_RSP(1, 0x4C, ST_R9);
    { static const uint8_t enc[4][6] = {
        {0x66,0x48,0x0F,0x7E,0x44,ST_XMM0}, {0x66,0x48,0x0F,0x7E,0x4C,ST_XMM1},
        {0x66,0x48,0x0F,0x7E,0x54,ST_XMM2}, {0x66,0x48,0x0F,0x7E,0x5C,ST_XMM3} };
      for (int i = 0; i < 4; ++i) { EN(enc[i], 5); E1(0x24); E1(enc[i][5]); } }
    STORE_RSP(0, 0x48, ST_RAX);
    E1(0x9C); E1(0x58);                         /* pushfq; pop rax */
    STORE_RSP(0, 0x48, ST_FLAGS);
    STORE_RSP(3, 0x48, ST_RBX);

    /* Build args block: rcx,rdx,r8,r9,xmm0..3 low. */
    LOAD_RSP(0, 0x48, ST_RCX); STORE_RSP_D32(0, 0x48, ST_ARGS + 0x00);
    LOAD_RSP(0, 0x48, ST_RDX); STORE_RSP_D32(0, 0x48, ST_ARGS + 0x08);
    LOAD_RSP(0, 0x48, ST_R8);  STORE_RSP_D32(0, 0x48, ST_ARGS + 0x10);
    LOAD_RSP(0, 0x48, ST_R9);  STORE_RSP_D32(0, 0x48, ST_ARGS + 0x18);
    LOAD_RSP(0, 0x48, ST_XMM0); STORE_RSP_D32(0, 0x48, ST_ARGS + 0x20);
    LOAD_RSP(0, 0x48, ST_XMM1); STORE_RSP_D32(0, 0x48, ST_ARGS + 0x28);
    LOAD_RSP(0, 0x48, ST_XMM2); STORE_RSP_D32(0, 0x48, ST_ARGS + 0x30);
    LOAD_RSP(0, 0x48, ST_XMM3); STORE_RSP_D32(0, 0x48, ST_ARGS + 0x38);

    /* post = trace_enter(&args, originalReturnAddress, postStub) */
    E1(0x48); E1(0x8D); E1(0x8C); E1(0x24);     /* lea rcx,[rsp+ST_ARGS] */
    { uint32_t _u = ST_ARGS; memcpy(p + o, &_u, 4); o += 4; }
    LOAD_RSP_D32(2, 0x48, UMF_TRACE_FRAME);     /* mov rdx,[rsp+FRAME] (caller return addr) */
    E1(0x49); E1(0xB8); IMM64((uint64_t)postStub); /* mov r8, postStub */
    E1(0x48); E1(0xB8); IMM64(enter64);         /* mov rax, trace_enter */
    E1(0xFF); E1(0xD0);                         /* call rax */
    E1(0x48); E1(0x89); E1(0xC3);               /* mov rbx, rax (post stub or 0) */

    /* If nonzero, replace the caller return address with the post stub. */
    E1(0x48); E1(0x85); E1(0xDB);               /* test rbx,rbx */
    E1(0x74); E1(0x00);                         /* jz +N (patched below) */
    { const size_t jzDisp = o - 1;
      p[o++] = 0x48; p[o++] = 0x89; p[o++] = 0x9C; p[o++] = 0x24;   /* mov [rsp+FRAME], rbx */
      { uint32_t _u = UMF_TRACE_FRAME; memcpy(p + o, &_u, 4); o += 4; }
      p[jzDisp] = (uint8_t)(o - (jzDisp + 1)); }

    /* Restore arguments, xmm0..3, rax, flags, rbx. */
    LOAD_RSP(1, 0x48, ST_RCX);
    LOAD_RSP(2, 0x48, ST_RDX);
    LOAD_RSP(0, 0x4C, ST_R8);
    LOAD_RSP(1, 0x4C, ST_R9);
    LOAD_RSP(0, 0x48, ST_RAX);
    { static const uint8_t enc[4][6] = {
        {0xF3,0x0F,0x7E,0x44,0x24,ST_XMM0}, {0xF3,0x0F,0x7E,0x4C,0x24,ST_XMM1},
        {0xF3,0x0F,0x7E,0x54,0x24,ST_XMM2}, {0xF3,0x0F,0x7E,0x5C,0x24,ST_XMM3} };
      for (int i = 0; i < 4; ++i) EN(enc[i], 6); }
    E1(0xFF); E1(0x74); E1(0x24); E1(0x68);     /* push qword [rsp+ST_FLAGS] */
    E1(0x9D);                                   /* popfq */
    LOAD_RSP(3, 0x48, ST_RBX);

    /* Restore entry RSP and tail-jump to the original trampoline (the stack
     * layout and stack-passed arguments are exactly as the caller left them). */
    E1(0x48); E1(0x81); E1(0xC4); E1(0x18); E1(0x01); E1(0x00); E1(0x00); /* add rsp,0x118 */
    E1(0xFF); E1(0x25);                         /* jmp qword [rip+disp32] */
    { const uint32_t disp = (uint32_t)(UMF_TRACE_RELAY_OFF - (o + 4));
      memcpy(p + o, &disp, 4); o += 4; }

    (void)ST_FLAGS;
#undef E1
#undef EN
#undef IMM64
#undef STORE_RSP
#undef LOAD_RSP
#undef LOAD_RSP_D32
#undef STORE_RSP_D32
    return o;
}

/* Post-return stub: entered via the original function's `ret`, with RAX and
 * XMM0 holding the results and RSP equal to the caller's post-call value. */
static size_t emit_post_stub(uint8_t* p, void* onReturn) {
    size_t o = 0;
    const uint64_t fn64 = (uint64_t)(uintptr_t)onReturn;
#define E1(x) (p[o++] = (uint8_t)(x))
#define EN(ptr, n) (memcpy(p + o, (ptr), (n)), o += (n))
#define IMM64(v) do { uint64_t _v = (uint64_t)(v); memcpy(p + o, &_v, 8); o += 8; } while (0)

    E1(0x48); E1(0x83); E1(0xEC); E1(0x60);                /* sub rsp,0x60 */
    E1(0x48); E1(0x89); E1(0x44); E1(0x24); E1(0x20);      /* [rsp+20]=rax */
    { static const uint8_t sv[2][6] = {
        {0xF3,0x0F,0x7F,0x44,0x24,0x30}, {0xF3,0x0F,0x7F,0x4C,0x24,0x40} };
      for (int i = 0; i < 2; ++i) EN(sv[i], 6); }          /* save xmm0,xmm1 full */
    E1(0x48); E1(0x8B); E1(0x4C); E1(0x24); E1(0x20);      /* rcx = result rax */
    E1(0x66); E1(0x48); E1(0x0F); E1(0x7E); E1(0xC2);      /* movq rdx, xmm0 */
    E1(0x48); E1(0xB8); IMM64(fn64);                       /* mov rax, trace_on_return */
    E1(0xFF); E1(0xD0);                                    /* call rax -> ret addr */
    E1(0x48); E1(0x89); E1(0x44); E1(0x24); E1(0x50);      /* [rsp+50]=original return addr */
    { static const uint8_t ld[2][6] = {
        {0xF3,0x0F,0x6F,0x44,0x24,0x30}, {0xF3,0x0F,0x6F,0x4C,0x24,0x40} };
      for (int i = 0; i < 2; ++i) EN(ld[i], 6); }          /* restore xmm0,xmm1 */
    E1(0x48); E1(0x8B); E1(0x44); E1(0x24); E1(0x20);      /* restore result rax */
    E1(0x4C); E1(0x8B); E1(0x5C); E1(0x24); E1(0x50);      /* r11 = return addr */
    E1(0x48); E1(0x83); E1(0xC4); E1(0x60);                /* add rsp,0x60 */
    E1(0x41); E1(0xFF); E1(0xE3);                          /* jmp r11 */

#undef E1
#undef EN
#undef IMM64
    return o;
}

/* ── public API ── */

void umf_trace_reset(void) {
    if (InterlockedCompareExchange(&g_trace_active, 1, 1)) return;
    memset(g_ring, 0, sizeof(g_ring));
    InterlockedExchange64(&g_trace_seq, 0);
    InterlockedExchange64(&g_trace_max, 0);
    g_trace_last_target = 0;
    InterlockedExchange(&g_trace_generation, InterlockedCompareExchange(&g_trace_generation, 0, 0) + 1);
}

uint64_t umf_trace_count(void) {
    return (uint64_t)InterlockedCompareExchange64(&g_trace_seq, 0, 0);
}

uint32_t umf_trace_valid_count(void) {
    const LONG64 total = InterlockedCompareExchange64(&g_trace_seq, 0, 0);
    const LONG64 cap = (LONG64)InterlockedCompareExchange(&g_trace_ring_cap, 0, 0);
    if (total <= 0) return 0;
    return (uint32_t)(total < cap ? total : cap);
}

uint64_t umf_trace_capacity(void) {
    return (uint64_t)InterlockedCompareExchange(&g_trace_ring_cap, 0, 0);
}

bool umf_trace_set_capacity(uint32_t capacity) {
    if (umf_trace_active()) return false;
    if (capacity < UMF_TRACE_RING_MIN || capacity > UMF_TRACE_RING_MAX) return false;
    InterlockedExchange(&g_trace_ring_cap, (LONG)capacity);
    return true;
}

uint64_t umf_trace_dropped(void) {
    const LONG64 total = InterlockedCompareExchange64(&g_trace_seq, 0, 0);
    const LONG64 cap = (LONG64)InterlockedCompareExchange(&g_trace_ring_cap, 0, 0);
    return total > cap ? (uint64_t)(total - cap) : 0;
}

bool umf_trace_active(void) {
    return InterlockedCompareExchange(&g_trace_active, 1, 1) != 0;
}

bool umf_trace_read(uint32_t index, UmfTraceHit* out) {
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    const LONG64 total = InterlockedCompareExchange64(&g_trace_seq, 0, 0);
    const LONG64 cap = (LONG64)InterlockedCompareExchange(&g_trace_ring_cap, 0, 0);
    if (total <= 0 || cap <= 0) return false;
    const LONG64 first = total > cap ? total - cap : 0;
    const LONG64 seq = first + (LONG64)index;
    if (seq >= total) return false;
    const uint32_t slot = (uint32_t)(seq % cap);
    TraceRingHit* h = &g_ring[slot];
    if (InterlockedCompareExchange64(&h->seq, seq, seq) != seq) return false;
    out->sequence = (uint64_t)seq;
    out->rcx = h->rcx;
    out->rdx = h->rdx;
    out->r8 = h->r8;
    out->r9 = h->r9;
    out->xmm0 = h->xmm0;
    out->xmm1 = h->xmm1;
    out->xmm2 = h->xmm2;
    out->xmm3 = h->xmm3;
    out->rax = h->rax;
    out->xmm0_return = h->xmm0_ret;
    out->tick = h->tick;
    out->end_tick = h->endTick;
    return true;
}

bool umf_trace_start(uintptr_t target_addr, uint32_t max_calls) {
    if (!target_addr) return false;
    if (umf_trace_active()) return false;
    umf_trace_reset();
    trace_ensure_freq();
    g_trace_target = target_addr;
    g_trace_last_target = target_addr;
    InterlockedExchange64(&g_trace_max, (LONG64)max_calls);
    g_trace_original = NULL;

    g_trace_slot = umf_trampoline_pool_allocate_near(
        &g_trampoline_pool, (void*)target_addr, UMF_TRAMPOLINE_SLOT_SIZE);
    if (!g_trace_slot) return false;
    g_trace_stub = g_trace_slot->code;
    const uintptr_t postAddr = (uintptr_t)(g_trace_stub + UMF_TRACE_POST_OFF);
    const size_t mainLen = emit_main_stub(g_trace_stub, (void*)&trace_enter, postAddr);
    const size_t postLen = emit_post_stub(g_trace_stub + UMF_TRACE_POST_OFF, (void*)&trace_on_return);
    if (mainLen >= UMF_TRACE_RELAY_OFF || UMF_TRACE_POST_OFF + postLen >= UMF_TRAMPOLINE_SLOT_SIZE) {
        umf_trampoline_pool_release(&g_trampoline_pool, g_trace_slot);
        g_trace_slot = NULL;
        g_trace_stub = NULL;
        return false;
    }
    void** relay = (void**)(g_trace_stub + UMF_TRACE_RELAY_OFF);
    *relay = NULL;
    g_trace_slot->used_size = UMF_TRACE_POST_OFF + postLen;
    if (!umf_trampoline_finalize(g_trace_slot, g_trace_slot->used_size, false)) {
        umf_trampoline_pool_release(&g_trampoline_pool, g_trace_slot);
        g_trace_slot = NULL;
        g_trace_stub = NULL;
        return false;
    }
    InterlockedExchange(&g_trace_active, 1);
    if (!umf_register_hook_addr_relay((void*)target_addr, "trace",
                                      (void*)g_trace_stub, 100, NULL,
                                      &g_trace_original, (void**)relay)) {
        InterlockedExchange(&g_trace_active, 0);
        umf_trampoline_pool_release(&g_trampoline_pool, g_trace_slot);
        g_trace_slot = NULL;
        g_trace_stub = NULL;
        return false;
    }
    umf_apply_pending_batch();
    if (!umf_hook_target_installed((void*)target_addr)) {
        umf_unregister_hook_entry((void*)target_addr, (void*)g_trace_stub);
        umf_apply_pending_batch();
        InterlockedExchange(&g_trace_active, 0);
        umf_trampoline_pool_release(&g_trampoline_pool, g_trace_slot);
        g_trace_slot = NULL;
        g_trace_stub = NULL;
        return false;
    }
    return true;
}

bool umf_trace_stop(void) {
    if (!g_trace_target || !g_trace_stub) {
        InterlockedExchange(&g_trace_active, 0);
        return false;
    }
    void* target = (void*)g_trace_target;
    void* stub = (void*)g_trace_stub;
    UmfTrampolineSlot* slot = g_trace_slot;
    InterlockedExchange(&g_trace_active, 0);
    umf_unregister_hook_entry(target, stub);
    umf_apply_pending_batch();
    const bool restored = !umf_hook_target_installed(target);
    if (restored && slot) umf_trampoline_pool_release(&g_trampoline_pool, slot);
    g_trace_slot = NULL;
    g_trace_stub = NULL;
    g_trace_target = 0;
    g_trace_original = NULL;
    umf_trampoline_gc(&g_trampoline_pool);
    return restored;
}

/* ── histogram / timing / correlation / JSON ── */

static int reg_value(const UmfTraceHit* h, int reg, uint64_t* out) {
    switch (reg) {
        case 0: *out = h->rcx; return 1;
        case 1: *out = h->rdx; return 1;
        case 2: *out = h->r8; return 1;
        case 3: *out = h->r9; return 1;
        case 4: *out = h->xmm0; return 1;
        case 5: *out = h->xmm1; return 1;
        case 6: *out = h->xmm2; return 1;
        case 7: *out = h->xmm3; return 1;
        case 8: *out = h->rax; return 1;
        default: return 0;
    }
}

typedef struct { uint64_t value; uint64_t count; } HistPair;

int umf_trace_histogram(int reg, uint64_t* values, uint64_t* counts, int max) {
    if (!values || !counts || max <= 0 || reg < 0 || reg > 8) return 0;
    enum { CAP = 1024 };
    HistPair* pairs = (HistPair*)calloc(CAP, sizeof(*pairs));
    if (!pairs) return 0;
    int pairCount = 0;
    const uint32_t n = umf_trace_valid_count();
    for (uint32_t i = 0; i < n; ++i) {
        UmfTraceHit h;
        uint64_t v = 0;
        if (!umf_trace_read(i, &h)) continue;
        if (!reg_value(&h, reg, &v)) continue;
        int found = -1;
        for (int k = 0; k < pairCount; ++k) if (pairs[k].value == v) { found = k; break; }
        if (found >= 0) { pairs[found].count++; continue; }
        if (pairCount >= CAP) continue;
        pairs[pairCount].value = v;
        pairs[pairCount].count = 1;
        pairCount++;
    }
    int written = 0;
    for (int k = 0; k < max && k < pairCount; ++k) {
        int best = k;
        for (int j = k + 1; j < pairCount; ++j) {
            if (pairs[j].count > pairs[best].count ||
                (pairs[j].count == pairs[best].count && pairs[j].value < pairs[best].value))
                best = j;
        }
        HistPair tmp = pairs[k]; pairs[k] = pairs[best]; pairs[best] = tmp;
        values[written] = pairs[k].value;
        counts[written] = pairs[k].count;
        written++;
    }
    free(pairs);
    return written;
}

bool umf_trace_timing(uint64_t* min_ns, uint64_t* avg_ns, uint64_t* max_ns) {
    if (!min_ns || !avg_ns || !max_ns) return false;
    *min_ns = *avg_ns = *max_ns = 0;
    trace_ensure_freq();
    const uint32_t n = umf_trace_valid_count();
    uint64_t lo = UINT64_MAX, hi = 0, sum = 0, samples = 0;
    uint64_t prevEntry = 0;
    bool havePrev = false;
    /* Timing is the gap between consecutive call entries (entry-to-entry),
     * not the duration of the traced function itself: a single-instruction
     * target would otherwise always round to 0 ns. */
    for (uint32_t i = 0; i < n; ++i) {
        UmfTraceHit h;
        if (!umf_trace_read(i, &h)) continue;
        if (!h.tick) continue;
        if (havePrev && h.tick >= prevEntry) {
            const uint64_t ticks = h.tick - prevEntry;
            const uint64_t ns = g_trace_freq.QuadPart
                ? (uint64_t)((double)ticks * 1.0e9 / (double)g_trace_freq.QuadPart) : 0;
            if (ns < lo) lo = ns;
            if (ns > hi) hi = ns;
            sum += ns;
            samples++;
        }
        prevEntry = h.tick;
        havePrev = true;
    }
    if (!samples) return false;
    *min_ns = lo;
    *max_ns = hi;
    *avg_ns = sum / samples;
    return true;
}

/* Correlation: partition arg values into 8 buckets over the observed range and
 * compare bucket mean returns with the overall mean. Strong (r2 >= 0.8) pairings
 * are emitted. A simple bounded variance decomposition; O(n) per register. */
struct TraceCorrBin { uint64_t lo, hi, n; uint64_t retSum; };

int umf_trace_correlation(int argReg, UmfTraceCorrBin* bins, int binCount, double* r2Out) {
    if (argReg < 0 || argReg > 3 || !bins || binCount <= 0) return 0;
    if (binCount > 16) binCount = 16;
    const uint32_t n = umf_trace_valid_count();
    uint64_t lo = UINT64_MAX, hi = 0;
    double allSum = 0;
    uint64_t allN = 0;
    for (uint32_t i = 0; i < n; ++i) {
        UmfTraceHit h;
        uint64_t v = 0;
        if (!umf_trace_read(i, &h)) continue;
        if (!reg_value(&h, argReg, &v)) continue;
        if (v < lo) lo = v;
        if (v > hi) hi = v;
        allSum += (double)(int64_t)h.rax;
        allN++;
    }
    if (lo == UINT64_MAX || hi <= lo || allN < 2) return 0;
    for (int b = 0; b < binCount; ++b) {
        bins[b].lo = lo + (uint64_t)((double)(hi - lo) * b / binCount);
        bins[b].hi = (b == binCount - 1) ? hi
            : lo + (uint64_t)((double)(hi - lo) * (b + 1) / binCount) - 1;
        if (bins[b].hi < bins[b].lo) bins[b].hi = bins[b].lo;
        bins[b].n = 0;
        bins[b].retSum = 0;
    }
    for (uint32_t i = 0; i < n; ++i) {
        UmfTraceHit h;
        uint64_t v = 0;
        if (!umf_trace_read(i, &h)) continue;
        if (!reg_value(&h, argReg, &v)) continue;
        int b = (int)((double)(v - lo) * binCount / (double)(hi - lo + 1));
        if (b < 0) b = 0;
        if (b >= binCount) b = binCount - 1;
        bins[b].n++;
        bins[b].retSum += (uint64_t)(int64_t)h.rax;
    }
    const double mean = allSum / (double)allN;
    double between = 0;
    for (int b = 0; b < binCount; ++b) {
        if (!bins[b].n) continue;
        const double bm = (double)(int64_t)(bins[b].retSum / bins[b].n);
        between += (double)bins[b].n * (bm - mean) * (bm - mean) / (double)allN;
    }
    double var = 0;
    for (uint32_t i = 0; i < n; ++i) {
        UmfTraceHit h;
        if (!umf_trace_read(i, &h)) continue;
        const double d = (double)(int64_t)h.rax - mean;
        var += d * d;
    }
    var /= (double)allN;
    const double r2 = var > 0 ? between / var : 0.0;
    if (r2Out) *r2Out = r2;
    int used = 0;
    for (int b = 0; b < binCount; ++b) if (bins[b].n) used++;
    return used;
}

typedef struct { char* out; size_t cap; size_t len; int overflow; } JsonBuf;

static void jb_puts(JsonBuf* j, const char* s) {
    if (j->overflow) return;
    const size_t n = strlen(s);
    if (j->len + n + 1 > j->cap) { j->overflow = 1; return; }
    memcpy(j->out + j->len, s, n);
    j->len += n;
    j->out[j->len] = '\0';
}

static void jb_printf(JsonBuf* j, const char* fmt, ...) {
    if (j->overflow) return;
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(j->out + j->len, j->cap - j->len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= j->cap - j->len) { j->overflow = 1; return; }
    j->len += (size_t)n;
}

static const char* const kTraceRegNames[9] = {
    "rcx", "rdx", "r8", "r9", "xmm0", "xmm1", "xmm2", "xmm3", "rax"
};

bool umf_trace_write_json(char* out, size_t cap) {
    if (!out || cap < 256) return false;
    JsonBuf j = { out, cap, 0, 0 };
    out[0] = '\0';
    const uint32_t n = umf_trace_valid_count();
    uint64_t min_ns = 0, avg_ns = 0, max_ns = 0;
    umf_trace_timing(&min_ns, &avg_ns, &max_ns);
    jb_printf(&j, "{\"function\":\"0x%llX\",\"count\":%llu,\"recorded\":%u,\"capacity\":%u,\"dropped\":%llu,"
                  "\"timing\":{\"minNs\":%llu,\"avgNs\":%llu,\"maxNs\":%llu},\"registers\":{",
              (unsigned long long)(g_trace_last_target ? g_trace_last_target : g_trace_target),
              (unsigned long long)umf_trace_count(), n,
              (unsigned)umf_trace_capacity(), (unsigned long long)umf_trace_dropped(),
              (unsigned long long)min_ns, (unsigned long long)avg_ns,
              (unsigned long long)max_ns);
    for (int reg = 0; reg < 9; ++reg) {
        uint64_t vals[5], cnts[5];
        const int k = umf_trace_histogram(reg, vals, cnts, 5);
        jb_printf(&j, "%s\"%s\":{\"top\":[", reg ? "," : "", kTraceRegNames[reg]);
        for (int i = 0; i < k; ++i)
            jb_printf(&j, "%s{\"value\":\"%llu\",\"count\":%llu}", i ? "," : "",
                      (unsigned long long)vals[i], (unsigned long long)cnts[i]);
        jb_puts(&j, "]}");
    }
    jb_puts(&j, "},\"correlations\":[");
    int corrWritten = 0;
    for (int arg = 0; arg < 4; ++arg) {
        UmfTraceCorrBin bins[8];
        double r2 = 0;
        const int used = umf_trace_correlation(arg, bins, 8, &r2);
        if (used < 2 || r2 < 0.8) continue;
        jb_printf(&j, "%s{\"arg\":\"%s\",\"r2\":%.3f,\"strong\":true,\"bins\":[",
                  corrWritten ? "," : "", kTraceRegNames[arg], r2);
        int bw = 0;
        for (int b = 0; b < 8; ++b) {
            if (!bins[b].n) continue;
            jb_printf(&j, "%s{\"lo\":\"%llu\",\"hi\":\"%llu\",\"n\":%llu,\"retAvg\":%.0f}",
                      bw ? "," : "", (unsigned long long)bins[b].lo, (unsigned long long)bins[b].hi,
                      (unsigned long long)bins[b].n,
                      (double)(int64_t)(bins[b].retSum / bins[b].n));
            bw++;
        }
        jb_puts(&j, "]}");
        corrWritten++;
    }
    jb_puts(&j, "]}");
    if (j.overflow) { out[0] = '\0'; return false; }
    return true;
}
