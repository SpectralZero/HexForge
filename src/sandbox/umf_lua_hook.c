/*
 * umf_lua_hook.c — §LUA: bind a Lua function as a C hook
 *
 * A Lua mod calls umf.hook(target, fn) and the engine installs a real hook.
 * Because a Lua callback is generic (variadic), a per-hook x64 dispatch stub
 * is generated at runtime. The stub spills the four integer argument
 * registers (RCX/RDX/R8/R9) into a small array, calls the C dispatcher with
 * that array + a hook id, and returns the dispatcher's RAX as the hook's
 * return value. The dispatcher runs the Lua callback with those up to four
 * integer arguments and returns its first result.
 *
 * Scope: the default detour is observational (integer and XMM arguments are
 * forwarded to Lua, but the saved registers are restored before the original
 * instruction runs). An opt-in mutable detour additionally lets the callback
 * write RCX/RDX/R8/R9, XMM0-5 low 64 bits, RFLAGS and RAX, and skip the original
 * at a function entry. Stack arguments and the upper 64 bits of XMM are not
 * forwarded — documented limitations.
 * A single Lua state is assumed (not reentrant across threads).
 */

#include "umf/umf.h"
#include "umf/umf_asm.h"
#include "umf/umf_ptrmath.h"

#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>
#include <stdio.h>
#include <string.h>

/* UMF_MAX_LUA_HOOKS lives in umf.h so the IPC inspector can bound its scan. */

typedef struct {
    int          id;
    lua_State* volatile L;     /* atomic pointer; NULL once the state is torn down */
    void*        original;     /* trampoline (call original)       */
    void*        target;       /* hooked address                   */
    uint8_t*     stub;         /* dispatch stub code               */
    UmfTrampolineSlot* stub_slot;
    volatile LONG active;      /* atomic flag; 1 = dispatch may run the callback */
    volatile LONG64 generation;/* per-allocation token baked into the stub's id, so a
                                * dispatch from a released/reused slot is rejected */
    int          mode;         /* 0 = detour (run callback then original), 1 = force return */
    bool         mutate;       /* detour callback may write the captured argument block */
    bool         canSkip;      /* skip-original is valid only at a proven entry */
    /* Observability for the Studio Hook Inspector. Written in the dispatcher on
     * the game thread, read over IPC on the pipe thread; every field is a plain
     * integer with relaxed ordering, so a torn read is impossible per-field and a
     * stale pair is harmless. */
    volatile LONG   hitCount;
    volatile LONG64 lastTickMsc;
    volatile LONG64 lastArgs[4];
    volatile LONG64 lastXmm[4];   /* low 64 bits of XMM0..XMM3 at the call */
    volatile LONG64 lastResult;
} LuaHook;

static LuaHook   g_lua_hooks[UMF_MAX_LUA_HOOKS];
static int       g_lua_hook_count = 0;      /* high-water id count (ids 0..count-1) */
static int       g_lua_free_ids[UMF_MAX_LUA_HOOKS];
static int       g_lua_free_count = 0;      /* ids safe to hand out again */
static volatile LONG64 g_lua_generation = 0;/* monotonically increasing slot token */
static SRWLOCK   g_lua_lock = SRWLOCK_INIT;
static __declspec(thread) int t_current_hook = -1;

/* ── Atomic field accessors ──
 * A game thread runs the dispatcher (reads `active`/`L`) while the pipe/reload
 * thread registers or tears down a hook. Every read/write goes through these so
 * neither observes a torn or stale value: the release stores that publish a hook
 * and that clear L are paired with acquire reads here. */
static LONG lh_active(LuaHook* h) {
    return InterlockedCompareExchange(&h->active, 0, 0);
}
static lua_State* lh_state(LuaHook* h) {
    return (lua_State*)InterlockedCompareExchangePointer((PVOID volatile*)&h->L, NULL, NULL);
}
static void lh_set_active(LuaHook* h, LONG value) {
    InterlockedExchange(&h->active, value);
}
static void lh_set_state(LuaHook* h, lua_State* L) {
    InterlockedExchangePointer((PVOID volatile*)&h->L, (PVOID)L);
}

/* Per-frame callbacks registered by Lua `umf.on_frame(fn)`. Only the persistent
 * eval sandbox may register one, so a mod state that is later destroyed can
 * never be ticked. Registration and ticking both happen under the exec lock. */
#define UMF_MAX_FRAME_CALLBACKS 32
typedef struct { bool used; int ref; } LuaFrameCallback;
static LuaFrameCallback g_frame_cbs[UMF_MAX_FRAME_CALLBACKS];
static volatile LONG    g_frame_count = 0;

/* Persistent eval sandbox + a recursive lock serializing all Lua execution
 * (interactive eval on the pipe thread vs. hook callbacks on game threads). */
static lua_State*       g_eval_L = NULL;
static CRITICAL_SECTION g_lua_exec_cs;
static INIT_ONCE        g_exec_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK init_exec_cs(PINIT_ONCE o, PVOID p, PVOID* c) {
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&g_lua_exec_cs);
    return TRUE;
}
void umf_lua_exec_lock(void) {
    InitOnceExecuteOnce(&g_exec_once, init_exec_cs, NULL, NULL);
    EnterCriticalSection(&g_lua_exec_cs);
}
void umf_lua_exec_unlock(void) {
    LeaveCriticalSection(&g_lua_exec_cs);
}
bool umf_lua_exec_try_lock(void) {
    InitOnceExecuteOnce(&g_exec_once, init_exec_cs, NULL, NULL);
    return TryEnterCriticalSection(&g_lua_exec_cs) != 0;
}
lua_State* umf_lua_eval_state(void) {
    umf_lua_exec_lock();
    if (!g_eval_L) {
        g_eval_L = umf_lua_create_sandbox();
        if (g_eval_L) umf_lua_setup_api(g_eval_L, NULL);
    }
    lua_State* L = g_eval_L;
    umf_lua_exec_unlock();
    return L;
}

/* Anchor table in the Lua registry holding every hook callback, keyed by id,
 * so refs to functions passed to umf.hook() survive the caller returning. */
#define UMF_LUA_HOOKS_TABLE "umf.hook_callbacks"

extern UmfTrampolinePool g_trampoline_pool;

static void push_hooks_table(lua_State* L) {
    luaL_getsubtable(L, LUA_REGISTRYINDEX, UMF_LUA_HOOKS_TABLE);
}

/* Undo a hook slot whose installation failed before it was ever published (the
 * stub never became a live chain target). Clearing the registry entry here is
 * safe because the id cannot be dispatched until it is active, and the id may be
 * handed out again immediately. */
static void lua_hook_rollback(int id) {
    if (id < 0 || id >= UMF_MAX_LUA_HOOKS) return;
    LuaHook* h = &g_lua_hooks[id];
    lua_State* L = lh_state(h);
    if (h->stub_slot) {
        umf_trampoline_pool_release(&g_trampoline_pool, h->stub_slot);
        h->stub_slot = NULL;
    }
    h->stub = NULL;
    if (L) {
        push_hooks_table(L);
        lua_pushnil(L);
        lua_rawseti(L, -2, (lua_Integer)id + 1);
        lua_pop(L, 1);
    }
    AcquireSRWLockExclusive(&g_lua_lock);
    memset(h, 0, sizeof(*h));
    if (g_lua_free_count < UMF_MAX_LUA_HOOKS) g_lua_free_ids[g_lua_free_count++] = id;
    ReleaseSRWLockExclusive(&g_lua_lock);
}

/* ── Mutable detour argument block ──
 * The stub passes a pointer to the GP arguments. The layout after that pointer
 * is: [0..3] rcx/rdx/r8/r9, [4..9] low 64 of xmm0..5, [10] rflags, [11] control
 * (bit 0 = skip original), [12] rax. The dispatcher fills a Lua `ctx` table and
 * writes changed fields back. The default observational stub keeps its 8-qword
 * block and never touches [10..12]. */
#define UMF_MB_GP     0
#define UMF_MB_XMM    4
#define UMF_MB_FLAGS  10
#define UMF_MB_CTRL   11
#define UMF_MB_RAX    12
#define UMF_MB_QWORDS 13

/* ── C dispatcher invoked by the generated stub ──
 * `args` points at the stub's 8-qword block: [0..3] = RCX/RDX/R8/R9,
 * [4..7] = low 64 bits of XMM0..XMM3. `tag` is the opaque slot token baked into
 * the stub: low 8 bits = slot id, upper bits = the slot's allocation generation.
 * A slot id can be reused after a hot-reload, so the generation lets a dispatch
 * from a released stub (already in flight when the id was reused) be rejected
 * instead of running the new owner's callback with stale arguments. */
static float bits_to_float(uint64_t bits) {
    const uint32_t low = (uint32_t)bits;
    float value;
    memcpy(&value, &low, sizeof(value));
    return value;
}
static double bits_to_double(uint64_t bits) {
    double value;
    memcpy(&value, &bits, sizeof(value));
    return value;
}
static uint32_t float_bits(float value) {
    uint32_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}
static uint64_t double_bits(double value) {
    uint64_t bits;
    memcpy(&bits, &value, sizeof(bits));
    return bits;
}

static bool ctx_read_integer(lua_State* L, int ctx, const char* name, uint64_t* out) {
    lua_getfield(L, ctx, name);
    const bool present = !lua_isnil(L, -1);
    if (present) *out = (uint64_t)lua_tointeger(L, -1);
    lua_pop(L, 1);
    return present;
}
static bool ctx_read_number(lua_State* L, int ctx, const char* name, double* out) {
    lua_getfield(L, ctx, name);
    const bool present = lua_isnumber(L, -1) != 0;
    if (present) *out = lua_tonumber(L, -1);
    lua_pop(L, 1);
    return present;
}

static uint64_t lua_dispatch(uint64_t* args, uint64_t tag) {
    const unsigned slot = (unsigned)(tag & 0xFFu);
    const uint64_t gen  = tag >> 8;
    if (slot >= (unsigned)UMF_MAX_LUA_HOOKS) return 0;
    LuaHook* h = &g_lua_hooks[slot];
    if (!lh_active(h)) return 0;   /* acquire-load; torn/stale reads impossible */

    /* Record the call for the Hook Inspector before running the callback, so a
     * callback that errors still leaves evidence of the arguments it saw. */
    InterlockedIncrement(&h->hitCount);
    InterlockedExchange64(&h->lastTickMsc, (LONG64)GetTickCount64());
    for (int i = 0; i < 4; ++i) {
        InterlockedExchange64(&h->lastArgs[i], (LONG64)args[i]);
        InterlockedExchange64(&h->lastXmm[i], (LONG64)args[4 + i]);
    }

    const uint64_t orig_gp[4] = {args[0], args[1], args[2], args[3]};
    uint64_t orig_xmm[6] = {0};
    uint64_t orig_flags = 0, orig_rax = 0;
    if (h->mutate) {
        for (int i = 0; i < 6; ++i) orig_xmm[i] = args[UMF_MB_XMM + i];
        orig_flags = args[UMF_MB_FLAGS];
        orig_rax = args[UMF_MB_RAX];
    }

    umf_lua_exec_lock();   // serialize with interactive eval / other hooks
    /* Re-check under the exec lock. Teardown clears `active` and `L` while
     * holding this same lock, so a hot-reload can never destroy the state between
     * the first check above and the callback below. The generation check rejects
     * a dispatch whose slot was concurrently released and reused. */
    lua_State* L = lh_state(h);
    if (!lh_active(h) || !L || (uint64_t)h->generation != gen) {
        umf_lua_exec_unlock();
        return 0;
    }
    const int base = lua_gettop(L);

    /* The ctx table must sit BELOW the function on the stack: pcall's function
     * is at top - nargs, so an extra item between the function and its arguments
     * would make the table the callee. */
    int ctx = 0;
    if (h->mutate) {
        lua_createtable(L, 0, 24);
        ctx = lua_gettop(L);
        lua_pushinteger(L, (lua_Integer)orig_gp[0]); lua_setfield(L, ctx, "rcx");
        lua_pushinteger(L, (lua_Integer)orig_gp[1]); lua_setfield(L, ctx, "rdx");
        lua_pushinteger(L, (lua_Integer)orig_gp[2]); lua_setfield(L, ctx, "r8");
        lua_pushinteger(L, (lua_Integer)orig_gp[3]); lua_setfield(L, ctx, "r9");
        for (int i = 0; i < 6; ++i) {
            char name[24];
            lua_pushnumber(L, (lua_Number)bits_to_float(orig_xmm[i]));
            snprintf(name, sizeof(name), "xmm%d", i);
            lua_setfield(L, ctx, name);
            lua_pushnumber(L, (lua_Number)bits_to_double(orig_xmm[i]));
            snprintf(name, sizeof(name), "xmm%dd", i);
            lua_setfield(L, ctx, name);
            lua_pushinteger(L, (lua_Integer)orig_xmm[i]);
            snprintf(name, sizeof(name), "xmm%d_bits", i);
            lua_setfield(L, ctx, name);
        }
        lua_pushinteger(L, (lua_Integer)(uint32_t)orig_flags); lua_setfield(L, ctx, "flags");
        lua_pushinteger(L, (lua_Integer)orig_rax); lua_setfield(L, ctx, "rax");
        lua_pushboolean(L, 0); lua_setfield(L, ctx, "skip");
        lua_pushboolean(L, h->canSkip ? 1 : 0); lua_setfield(L, ctx, "can_skip");
    }

    push_hooks_table(L);
    lua_rawgeti(L, -1, (lua_Integer)slot + 1);
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1)) { lua_settop(L, base); umf_lua_exec_unlock(); return 0; }

    for (int i = 0; i < 4; i++)
        lua_pushinteger(L, (lua_Integer)args[i]);
    if (ctx) lua_pushvalue(L, ctx);

    int prev = t_current_hook;
    t_current_hook = (int)slot;
    int rc = umf_lua_sandboxed_pcall(L, ctx ? 5 : 4, 1, 0);
    t_current_hook = prev;

    if (rc != LUA_OK) {
        const char* err = lua_tostring(L, -1);
        UMF_ERROR("Lua hook %u error: %s", slot, err ? err : "?");
        lua_settop(L, base);
        umf_lua_exec_unlock();
        return 0;
    }

    uint64_t result = (uint64_t)lua_tointeger(L, -1);
    InterlockedExchange64(&h->lastResult, (LONG64)result);

    if (ctx) {
        const int result_index = lua_gettop(L);
        for (int i = 0; i < 4; ++i) {
            static const char* const names[4] = {"rcx", "rdx", "r8", "r9"};
            uint64_t value = 0;
            if (ctx_read_integer(L, ctx, names[i], &value) && value != orig_gp[i])
                args[i] = value;
        }
        for (int i = 0; i < 6; ++i) {
            char name[24];
            double number = 0.0;
            uint64_t value = 0;
            snprintf(name, sizeof(name), "xmm%d", i);
            if (ctx_read_number(L, ctx, name, &number)) {
                const uint32_t bits = float_bits((float)number);
                if (bits != (uint32_t)orig_xmm[i])
                    args[UMF_MB_XMM + i] =
                        (orig_xmm[i] & 0xFFFFFFFF00000000ull) | bits;
            }
            snprintf(name, sizeof(name), "xmm%dd", i);
            if (ctx_read_number(L, ctx, name, &number)) {
                const uint64_t bits = double_bits(number);
                if (bits != orig_xmm[i]) args[UMF_MB_XMM + i] = bits;
            }
            snprintf(name, sizeof(name), "xmm%d_bits", i);
            if (ctx_read_integer(L, ctx, name, &value) && value != orig_xmm[i])
                args[UMF_MB_XMM + i] = value;
        }
        uint64_t value = 0;
        if (ctx_read_integer(L, ctx, "flags", &value) && (uint32_t)value != (uint32_t)orig_flags)
            args[UMF_MB_FLAGS] = (uint32_t)value;
        if (ctx_read_integer(L, ctx, "rax", &value) && value != orig_rax)
            args[UMF_MB_RAX] = value;

        lua_getfield(L, ctx, "skip");
        const bool skip = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        if (skip) {
            if (h->canSkip) args[UMF_MB_CTRL] |= 1;
            else UMF_WARN("Lua hook %u ignored skip at a non-entry site", slot);
        }
        lua_settop(L, result_index);
    }

    lua_settop(L, base);
    umf_lua_exec_unlock();
    return result;
}

/* Snapshot of a hook's observed calls, for the Studio Hook Inspector. */
bool umf_lua_hook_inspect(int id, UmfLuaHookHit* out) {
    if (!out || id < 0 || id >= UMF_MAX_LUA_HOOKS) return false;
    LuaHook* h = &g_lua_hooks[id];
    if (!lh_active(h)) return false;
    out->id = id;
    out->target = (uintptr_t)h->target;
    out->hitCount = (long long)InterlockedCompareExchange(&h->hitCount, 0, 0);
    out->lastTickMsc = InterlockedCompareExchange64(&h->lastTickMsc, 0, 0);
    out->lastResult = InterlockedCompareExchange64(&h->lastResult, 0, 0);
    out->mutate = h->mutate;
    out->canSkip = h->canSkip;
    for (int i = 0; i < 4; ++i)
        out->lastArgs[i] = InterlockedCompareExchange64(&h->lastArgs[i], 0, 0);
    for (int i = 0; i < 4; ++i)
        out->lastXmm[i] = InterlockedCompareExchange64(&h->lastXmm[i], 0, 0);
    return true;
}

int umf_lua_hook_active_count(void) {
    int count = 0;
    for (int i = 0; i < UMF_MAX_LUA_HOOKS; ++i)
        if (lh_active(&g_lua_hooks[i])) ++count;
    return count;
}

/* ── Tear down every hook owned by one lua_State ──
 *
 * Called on hot-reload just before the old sandbox is destroyed. Without it a
 * hook keeps h->L pointing at freed Lua memory and the next game-thread hit is a
 * use-after-free.
 *
 * Phase A unpublishes each owned hook while holding the Lua exec lock: setting
 * active = 0 makes a dispatcher that is already past its entry check fail the
 * post-lock recheck, and clearing L means it can never touch the state again.
 * The exec lock guarantees no dispatcher is *inside* Lua on this state at that
 * moment, so the callback entries can be cleared and the state is safe to
 * destroy once this function returns.
 *
 * Phase B removes the chain entries and applies the batch once. Phase C releases
 * each dispatch stub only when its target no longer dispatches through it (the
 * original bytes were verified restored); otherwise the stub is left mapped and
 * the id reserved, so a late in-flight hit still lands on valid code rather than
 * a freed page. */
void umf_lua_hook_detach_state(struct lua_State* state) {
    if (!state) return;

    int                ids[UMF_MAX_LUA_HOOKS];
    void*              targets[UMF_MAX_LUA_HOOKS];
    void*              stubs[UMF_MAX_LUA_HOOKS];
    UmfTrampolineSlot* slots[UMF_MAX_LUA_HOOKS];
    int count = 0;

    umf_lua_exec_lock();

    /* Phase A: unpublish every hook owned by `state` and capture what we need. */
    AcquireSRWLockExclusive(&g_lua_lock);
    for (int i = 0; i < UMF_MAX_LUA_HOOKS && count < UMF_MAX_LUA_HOOKS; ++i) {
        LuaHook* h = &g_lua_hooks[i];
        if (!lh_active(h) || lh_state(h) != state) continue;
        lh_set_active(h, 0);
        lh_set_state(h, NULL);
        ids[count]     = i;
        targets[count] = h->target;
        stubs[count]   = (void*)h->stub;
        slots[count]   = h->stub_slot;
        ++count;
    }
    ReleaseSRWLockExclusive(&g_lua_lock);

    /* Clear the callbacks from the still-live state (the exec lock excludes every
     * other Lua user, so this is safe). */
    for (int k = 0; k < count; ++k) {
        push_hooks_table(state);
        lua_pushnil(state);
        lua_rawseti(state, -2, (lua_Integer)ids[k] + 1);
        lua_pop(state, 1);
    }

    umf_lua_exec_unlock();

    if (count == 0) return;

    /* Phase B: remove each stub's chain entry, then apply once. */
    for (int k = 0; k < count; ++k)
        if (targets[k] && stubs[k]) umf_unregister_hook_entry(targets[k], stubs[k]);
    umf_apply_pending_batch();

    /* Phase C: reclaim ids and release unreachable stub slots. */
    for (int k = 0; k < count; ++k) {
        const bool restored = targets[k] ? !umf_hook_target_installed(targets[k]) : true;

        AcquireSRWLockExclusive(&g_lua_lock);
        LuaHook* h = &g_lua_hooks[ids[k]];
        if (restored && slots[k]) {
            umf_trampoline_pool_release(&g_trampoline_pool, slots[k]);
            h->stub_slot = NULL;
            h->stub = NULL;
            if (g_lua_free_count < UMF_MAX_LUA_HOOKS)
                g_lua_free_ids[g_lua_free_count++] = ids[k];
        }
        h->target = NULL;
        h->original = NULL;
        ReleaseSRWLockExclusive(&g_lua_lock);
    }

    /* Reclaim any PENDING_FREE slot whose owner has drained; the GC defers a slot
     * that any thread is still executing. */
    umf_trampoline_gc(&g_trampoline_pool);
}

/* Remove one hook by id. The three phases mirror the state teardown so a
 * game-thread dispatch can never observe a half-removed hook:
 *   A) unpublish under the exec lock, clear the registry callback;
 *   B) remove the chain entry and apply once;
 *   C) release the stub slot only after the target bytes are proven restored,
 *      otherwise keep the slot reserved so a late hit still lands on valid code.
 * Returns true only when the original bytes were verified restored. */
bool umf_lua_hook_unhook(int id) {
    if (id < 0 || id >= UMF_MAX_LUA_HOOKS) return false;
    LuaHook* h = &g_lua_hooks[id];

    void* target = NULL;
    void* stub = NULL;
    UmfTrampolineSlot* slot = NULL;
    lua_State* owner = NULL;

    umf_lua_exec_lock();
    AcquireSRWLockExclusive(&g_lua_lock);
    const bool published = lh_active(h) != 0;
    if (!published && (!h->target || !h->stub)) {
        ReleaseSRWLockExclusive(&g_lua_lock);
        umf_lua_exec_unlock();
        return false;
    }
    lh_set_active(h, 0);
    owner = lh_state(h);
    lh_set_state(h, NULL);
    target = h->target;
    stub = h->stub;
    slot = h->stub_slot;
    ReleaseSRWLockExclusive(&g_lua_lock);

    if (owner) {
        push_hooks_table(owner);
        lua_pushnil(owner);
        lua_rawseti(owner, -2, (lua_Integer)id + 1);
        lua_pop(owner, 1);
    }
    umf_lua_exec_unlock();

    if (target && stub) umf_unregister_hook_entry(target, stub);
    umf_apply_pending_batch();

    const bool restored = target ? !umf_hook_target_installed(target) : true;
    AcquireSRWLockExclusive(&g_lua_lock);
    if (restored && slot) {
        umf_trampoline_pool_release(&g_trampoline_pool, slot);
        h->stub_slot = NULL;
        h->stub = NULL;
        if (g_lua_free_count < UMF_MAX_LUA_HOOKS) g_lua_free_ids[g_lua_free_count++] = id;
    }
    h->target = NULL;
    h->original = NULL;
    ReleaseSRWLockExclusive(&g_lua_lock);

    umf_trampoline_gc(&g_trampoline_pool);
    return restored;
}

void umf_lua_release_hooks(struct lua_State* state) {
    umf_lua_hook_detach_state(state);
}


/* ── Generate the x64 dispatch stub ──
 *
 * The stub may be entered at a FUNCTION ENTRY (RSP%16==8 after the caller's
 * call) or at a MID-FUNCTION instruction (RSP%16 arbitrary). It therefore:
 *   - reserves the 128-byte red zone below the entry RSP before touching the
 *     stack, so a mid-function detour never clobbers the interrupted function's
 *     live red-zone scratch (entry detours are unaffected),
 *   - saves every volatile integer register, XMM0..XMM5 and RFLAGS,
 *   - REALIGNS RSP to 16 before calling the C dispatcher (Lua/CRT use SSE and
 *     fault on a misaligned movaps), and
 *   - returns RSP to its exact entry value before continuing, so the original
 *     stack frame and return address are untouched.
 *
 * After the callback runs, the saved volatile state is restored (so the stolen
 * instruction and the rest of the function see the exact registers they had), and
 * control transfers to the trampoline with a REGISTER-FREE `jmp [rip+relay]`.
 * Using a relay cell (not `mov rax,cell; jmp [rax]`) means RAX still holds the
 * value the stolen `mov [rcx+0x20], eax` is about to store. A mid-function detour
 * MUST `jmp` (not `call`) the trampoline, because [rsp] there is not a return
 * address.
 *
 * mode 0 (detour): replay the original via the trampoline, as above.
 * mode 1 (force return): call the dispatcher and `ret` its value, skipping the
 *   original. Only valid at a function entry (a return address must be on the
 *   stack); a mid-function site is refused before this stub is built.
 *
 * The 8-byte relay cell lives at p + UMF_LUA_RELAY_OFF and is filled by the hook
 * installer before the target is patched (see umf_register_hook_addr_relay). */
#define UMF_LUA_RELAY_OFF 0x400u

size_t umf_lua_write_stub(uint8_t* p, uint64_t id, void* dispatch, int mode) {
    uint8_t* const base = p;
    size_t o = 0;
    const uint64_t disp64 = (uint64_t)(uintptr_t)dispatch;

    #define E1(x)        (p[o++] = (uint8_t)(x))
    #define EN(ptr, n)   (memcpy(p + o, (ptr), (n)), o += (n))
    #define IMM64(v)     do { uint64_t _v = (uint64_t)(v); memcpy(p + o, &_v, 8); o += 8; } while (0)
    #define MOV_RBP_D32(op, d32) do { \
        p[o++] = 0x48; p[o++] = (op); p[o++] = 0x85; \
        uint32_t _u = (uint32_t)(int32_t)(d32); memcpy(p + o, &_u, 4); o += 4; } while (0)

    if (mode == 1) {
        /* Force return: entry-only (refused at a non-entry site), so RSP%16 is the
         * standard 8 on entry and a fixed 0x68 frame keeps the C call aligned. The
         * dispatcher gets rcx/rdx/r8/r9 + xmm0..3 at [rsp+0x20..], returns in rax,
         * and we `ret` that value to the caller, skipping the original entirely. */
        E1(0x48); E1(0x83); E1(0xEC); E1(0x68);                    /* sub rsp,0x68 */
        E1(0x48); E1(0x89); E1(0x4C); E1(0x24); E1(0x20);          /* [rsp+20]=rcx */
        E1(0x48); E1(0x89); E1(0x54); E1(0x24); E1(0x28);          /* [rsp+28]=rdx */
        E1(0x4C); E1(0x89); E1(0x44); E1(0x24); E1(0x30);          /* [rsp+30]=r8  */
        E1(0x4C); E1(0x89); E1(0x4C); E1(0x24); E1(0x38);          /* [rsp+38]=r9  */
        E1(0x66); E1(0x0F); E1(0xD6); E1(0x44); E1(0x24); E1(0x40);/* [rsp+40]=xmm0 */
        E1(0x66); E1(0x0F); E1(0xD6); E1(0x4C); E1(0x24); E1(0x48);/* xmm1 */
        E1(0x66); E1(0x0F); E1(0xD6); E1(0x54); E1(0x24); E1(0x50);/* xmm2 */
        E1(0x66); E1(0x0F); E1(0xD6); E1(0x5C); E1(0x24); E1(0x58);/* xmm3 */
        E1(0x48); E1(0x8D); E1(0x4C); E1(0x24); E1(0x20);          /* lea rcx,[rsp+20] */
        E1(0x48); E1(0xBA); IMM64(id);                             /* mov rdx,id */
        E1(0x48); E1(0xB8); IMM64(disp64);                         /* mov rax,dispatch */
        E1(0xFF); E1(0xD0);                                        /* call rax */
        E1(0x48); E1(0x83); E1(0xC4); E1(0x68);                    /* add rsp,0x68 */
        E1(0xC3);                                                  /* ret */
        return o;
    }

    /* ── detour mode ──
     * Skip the 128-byte red zone FIRST. At a mid-function site the interrupted
     * function may keep live scratch in [rsp-128, rsp) with no frame of its own;
     * subtracting 0x80 before the first push keeps every save below that window,
     * so the red zone is never overwritten. rbp anchors 0x80 lower and every
     * rbp-relative offset below is therefore unchanged. */
    E1(0x48); E1(0x81); E1(0xEC); E1(0x80); E1(0x00); E1(0x00); E1(0x00); /* sub rsp,0x80 */
    /* push rbp; mov rbp,rsp  (anchor; rbp preserved across the C dispatcher) */
    E1(0x55); E1(0x48); E1(0x89); E1(0xE5);
    /* save volatile GP registers and flags */
    E1(0x50);                                   /* push rax */
    E1(0x51);                                   /* push rcx */
    E1(0x52);                                   /* push rdx */
    E1(0x41); E1(0x50);                         /* push r8  */
    E1(0x41); E1(0x51);                         /* push r9  */
    E1(0x41); E1(0x52);                         /* push r10 */
    E1(0x41); E1(0x53);                         /* push r11 */
    E1(0x9C);                                   /* pushfq */
    /* sub rsp,0x60 ; save xmm0..5 at [rsp+0..0x50] */
    E1(0x48); E1(0x83); E1(0xEC); E1(0x60);
    { static const uint8_t sv[6][6] = {
        {0xF3,0x0F,0x7F,0x44,0x24,0x00}, {0xF3,0x0F,0x7F,0x4C,0x24,0x10},
        {0xF3,0x0F,0x7F,0x54,0x24,0x20}, {0xF3,0x0F,0x7F,0x5C,0x24,0x30},
        {0xF3,0x0F,0x7F,0x64,0x24,0x40}, {0xF3,0x0F,0x7F,0x6C,0x24,0x50} };
      for (int i = 0; i < 6; ++i) EN(sv[i], 6); }

    /* realign for the C call; reserve 0x100 so the args block is below every
     * saved slot (0x60 collided with them and clobbered the saved registers) */
    E1(0x48); E1(0x89); E1(0xEC);               /* mov rsp,rbp */
    E1(0x48); E1(0x83); E1(0xE4); E1(0xF0);     /* and rsp,-16 */
    E1(0x48); E1(0x81); E1(0xEC); E1(0x40); E1(0x01); E1(0x00); E1(0x00); /* sub rsp,0x140 */

    /* Args block at [rsp+0x20] (ABOVE the 32-byte shadow space the callee may use
     * to spill rcx/rdx/r8/r9 — putting it at [rsp] let the callee clobber it):
     * args[0..3] = rcx,rdx,r8,r9 ; args[4..7] = xmm0..3.
     * Saved GP: rcx rbp-0x10, rdx -0x18, r8 -0x20, r9 -0x28. Saved XMM at
     * rbp-0xA0..-0x50. */
    MOV_RBP_D32(0x8B, -0x10); E1(0x48); E1(0x89); E1(0x44); E1(0x24); E1(0x20);
    MOV_RBP_D32(0x8B, -0x18); E1(0x48); E1(0x89); E1(0x44); E1(0x24); E1(0x28);
    MOV_RBP_D32(0x8B, -0x20); E1(0x48); E1(0x89); E1(0x44); E1(0x24); E1(0x30);
    MOV_RBP_D32(0x8B, -0x28); E1(0x48); E1(0x89); E1(0x44); E1(0x24); E1(0x38);
    { static const int src[4] = {-0xA0,-0x90,-0x80,-0x70};
      static const uint8_t st[4][6] = {
        {0xF3,0x0F,0x7F,0x44,0x24,0x40}, {0xF3,0x0F,0x7F,0x44,0x24,0x50},
        {0xF3,0x0F,0x7F,0x44,0x24,0x60}, {0xF3,0x0F,0x7F,0x44,0x24,0x70} };
      for (int i = 0; i < 4; ++i) {
        p[o++] = 0xF3; p[o++] = 0x0F; p[o++] = 0x6F; p[o++] = 0x85;
        uint32_t _u = (uint32_t)(int32_t)src[i]; memcpy(p + o, &_u, 4); o += 4;
        EN(st[i], 6);
      } }

    /* call dispatch(rsp+0x20,id) */
    E1(0x48); E1(0x8D); E1(0x4C); E1(0x24); E1(0x20); /* lea rcx,[rsp+0x20] */
    E1(0x48); E1(0xBA); IMM64(id);              /* mov rdx,id  */
    E1(0x48); E1(0xB8); IMM64(disp64);          /* mov rax,dispatch */
    E1(0xFF); E1(0xD0);                         /* call rax */

    /* restore: drop rsp below every saved slot so reads never sit under sp */
    E1(0x48); E1(0x8D); E1(0xA5); { uint32_t _u = 0xFFFFFF40u; memcpy(p + o, &_u, 4); o += 4; } /* lea rsp,[rbp-0xC0] */
    /* restore xmm0..5 */
    { static const int src[6] = {-0xA0,-0x90,-0x80,-0x70,-0x60,-0x50};
      for (int i = 0; i < 6; ++i) {
        p[o++] = 0xF3; p[o++] = 0x0F; p[o++] = 0x6F; p[o++] = 0x85;
        uint32_t _u = (uint32_t)(int32_t)src[i]; memcpy(p + o, &_u, 4); o += 4;
      } }
    /* restore GP via rax scratch: r11,r10,r9,r8,rdx,rcx */
    MOV_RBP_D32(0x8B, -0x38); E1(0x49); E1(0x89); E1(0xC3);   /* rax=[rbp-38]; r11=rax */
    MOV_RBP_D32(0x8B, -0x30); E1(0x49); E1(0x89); E1(0xC2);   /* r10 */
    MOV_RBP_D32(0x8B, -0x28); E1(0x49); E1(0x89); E1(0xC1);   /* r9  */
    MOV_RBP_D32(0x8B, -0x20); E1(0x49); E1(0x89); E1(0xC0);   /* r8  */
    MOV_RBP_D32(0x8B, -0x18); E1(0x48); E1(0x89); E1(0xC2);   /* rdx */
    MOV_RBP_D32(0x8B, -0x10); E1(0x48); E1(0x89); E1(0xC1);   /* rcx */
    /* restore rflags */
    E1(0xFF); E1(0x75); E1(0xC0);               /* push qword [rbp-0x40] */
    E1(0x9D);                                   /* popfq */
    /* restore rax last */
    MOV_RBP_D32(0x8B, -0x08);
    /* rsp = entry value; restore rbp; register-free jump to the trampoline. */
    E1(0x48); E1(0x89); E1(0xEC);               /* mov rsp,rbp */
    E1(0x5D);                                   /* pop rbp -> rsp = entry - 0x80 */
    E1(0x48); E1(0x81); E1(0xC4); E1(0x80); E1(0x00); E1(0x00); E1(0x00); /* add rsp,0x80 -> entry */
    E1(0xFF); E1(0x25);                         /* jmp qword [rip+disp32] */
    { const size_t dispPos = o; uint32_t disp = (uint32_t)(UMF_LUA_RELAY_OFF - (dispPos + 4));
      memcpy(p + o, &disp, 4); o += 4; }

    (void)base;
    #undef E1
    #undef EN
    #undef IMM64
    #undef MOV_RBP_D32
    return o;
}

/* Mutable detour stub. Same save/realign discipline as the observational stub,
 * but the dispatcher receives the wider block described above and every captured
 * field is written back. XMM high 64 bits are restored from the full saved copy
 * and only the low 64 bits are overlaid, so a float mutation cannot corrupt the
 * upper lane. The optional skip path is emitted only for a proven entry site. */
size_t umf_lua_write_stub_mutable(uint8_t* p, uint64_t id, void* dispatch, int canSkip) {
    size_t o = 0;
    const uint64_t disp64 = (uint64_t)(uintptr_t)dispatch;

    #define E1(x)        (p[o++] = (uint8_t)(x))
    #define EN(ptr, n)   (memcpy(p + o, (ptr), (n)), o += (n))
    #define IMM64(v)     do { uint64_t _v = (uint64_t)(v); memcpy(p + o, &_v, 8); o += 8; } while (0)
    #define LOAD_RBP_RAX(d32) do { \
        p[o++] = 0x48; p[o++] = 0x8B; p[o++] = 0x85; \
        uint32_t _u = (uint32_t)(int32_t)(d32); memcpy(p + o, &_u, 4); o += 4; } while (0)
    #define STORE_RAX(disp8) do { \
        p[o++] = 0x48; p[o++] = 0x89; p[o++] = 0x44; p[o++] = 0x24; p[o++] = (uint8_t)(disp8); } while (0)
    #define STORE_RAX_D32(disp32) do { \
        p[o++] = 0x48; p[o++] = 0x89; p[o++] = 0x84; p[o++] = 0x24; \
        uint32_t _u = (uint32_t)(disp32); memcpy(p + o, &_u, 4); o += 4; } while (0)
    #define LOAD_RSP_RAX_D32(disp32) do { \
        p[o++] = 0x48; p[o++] = 0x8B; p[o++] = 0x84; p[o++] = 0x24; \
        uint32_t _u = (uint32_t)(disp32); memcpy(p + o, &_u, 4); o += 4; } while (0)
    #define STORE_XMM(reg, disp8) do { \
        p[o++] = 0x0F; p[o++] = 0x13; p[o++] = (uint8_t)(0x44 | ((reg) << 3)); \
        p[o++] = 0x24; p[o++] = (uint8_t)(disp8); } while (0)
    #define LOAD_XMM(reg, disp8) do { \
        p[o++] = 0x0F; p[o++] = 0x12; p[o++] = (uint8_t)(0x44 | ((reg) << 3)); \
        p[o++] = 0x24; p[o++] = (uint8_t)(disp8); } while (0)
    #define LOAD_XMM_FULL(reg, d32) do { \
        p[o++] = 0xF3; p[o++] = 0x0F; p[o++] = 0x6F; p[o++] = 0x85; \
        uint32_t _u = (uint32_t)(int32_t)(d32); memcpy(p + o, &_u, 4); o += 4; } while (0)

    /* Red zone, frame, volatile saves. */
    E1(0x48); E1(0x81); E1(0xEC); E1(0x80); E1(0x00); E1(0x00); E1(0x00);
    E1(0x55); E1(0x48); E1(0x89); E1(0xE5);
    E1(0x50); E1(0x51); E1(0x52);
    E1(0x41); E1(0x50); E1(0x41); E1(0x51); E1(0x41); E1(0x52); E1(0x41); E1(0x53);
    E1(0x9C);
    E1(0x48); E1(0x83); E1(0xEC); E1(0x60);
    { static const uint8_t sv[6][6] = {
        {0xF3,0x0F,0x7F,0x44,0x24,0x00}, {0xF3,0x0F,0x7F,0x4C,0x24,0x10},
        {0xF3,0x0F,0x7F,0x54,0x24,0x20}, {0xF3,0x0F,0x7F,0x5C,0x24,0x30},
        {0xF3,0x0F,0x7F,0x64,0x24,0x40}, {0xF3,0x0F,0x7F,0x6C,0x24,0x50} };
      for (int i = 0; i < 6; ++i) EN(sv[i], 6); }

    /* Realign and reserve the wider block (args at [rsp+0x20]). */
    E1(0x48); E1(0x89); E1(0xEC);
    E1(0x48); E1(0x83); E1(0xE4); E1(0xF0);
    E1(0x48); E1(0x81); E1(0xEC); E1(0x80); E1(0x01); E1(0x00); E1(0x00);

    /* Fill GP, XMM low 64, flags, RAX. */
    LOAD_RBP_RAX(-0x10); STORE_RAX(0x20);
    LOAD_RBP_RAX(-0x18); STORE_RAX(0x28);
    LOAD_RBP_RAX(-0x20); STORE_RAX(0x30);
    LOAD_RBP_RAX(-0x28); STORE_RAX(0x38);
    STORE_XMM(0, 0x40); STORE_XMM(1, 0x48); STORE_XMM(2, 0x50);
    STORE_XMM(3, 0x58); STORE_XMM(4, 0x60); STORE_XMM(5, 0x68);
    E1(0x9C); E1(0x58); STORE_RAX(0x70);       /* pushfq; pop rax; [rsp+70] */
    LOAD_RBP_RAX(-0x08); STORE_RAX_D32(0x80);
    E1(0x48); E1(0xC7); E1(0x44); E1(0x24); E1(0x78); E1(0x00); E1(0x00); E1(0x00); E1(0x00);

    /* dispatch(args, id) */
    E1(0x48); E1(0x8D); E1(0x4C); E1(0x24); E1(0x20);
    E1(0x48); E1(0xBA); IMM64(id);
    E1(0x48); E1(0xB8); IMM64(disp64);
    E1(0xFF); E1(0xD0);

    /* Restore full XMM, then overlay the mutable low lane. */
    LOAD_XMM_FULL(0, -0xA0); LOAD_XMM_FULL(1, -0x90); LOAD_XMM_FULL(2, -0x80);
    LOAD_XMM_FULL(3, -0x70); LOAD_XMM_FULL(4, -0x60); LOAD_XMM_FULL(5, -0x50);
    LOAD_XMM(0, 0x40); LOAD_XMM(1, 0x48); LOAD_XMM(2, 0x50);
    LOAD_XMM(3, 0x58); LOAD_XMM(4, 0x60); LOAD_XMM(5, 0x68);

    /* GP arguments from the block. */
    E1(0x48); E1(0x8B); E1(0x4C); E1(0x24); E1(0x20);
    E1(0x48); E1(0x8B); E1(0x54); E1(0x24); E1(0x28);
    E1(0x4C); E1(0x8B); E1(0x44); E1(0x24); E1(0x30);
    E1(0x4C); E1(0x8B); E1(0x4C); E1(0x24); E1(0x38);
    LOAD_RBP_RAX(-0x30); E1(0x49); E1(0x89); E1(0xC2);   /* r10 */

    /* Flags, then control. LOAD/MOV/POP/LEA below preserve the test flags. */
    E1(0xFF); E1(0x74); E1(0x24); E1(0x70);   /* push qword [rsp+70] */
    E1(0x9D);                                  /* popfq */
    E1(0x44); E1(0x8B); E1(0x5C); E1(0x24); E1(0x78); /* mov r11d,[rsp+78] */
    E1(0x45); E1(0x85); E1(0xDB);              /* test r11d,r11d */
    LOAD_RBP_RAX(-0x38); E1(0x49); E1(0x89); E1(0xC3); /* r11 = saved */
    LOAD_RSP_RAX_D32(0x80);                    /* rax = mutable block value */

    E1(0x48); E1(0x89); E1(0xEC);              /* mov rsp,rbp */
    E1(0x5D);                                  /* pop rbp */
    E1(0x48); E1(0x8D); E1(0xA4); E1(0x24);    /* lea rsp,[rsp+0x80] */
    E1(0x80); E1(0x00); E1(0x00); E1(0x00);

    if (canSkip) {
        E1(0x75); E1(0x06);                     /* jne skip (over the 6-byte jmp) */
        E1(0xFF); E1(0x25);
        { const size_t dispPos = o; uint32_t disp = (uint32_t)(UMF_LUA_RELAY_OFF - (dispPos + 4));
          memcpy(p + o, &disp, 4); o += 4; }
        E1(0xC3);                               /* skip: ret */
    } else {
        E1(0xFF); E1(0x25);
        { const size_t dispPos = o; uint32_t disp = (uint32_t)(UMF_LUA_RELAY_OFF - (dispPos + 4));
          memcpy(p + o, &disp, 4); o += 4; }
    }

    #undef E1
    #undef EN
    #undef IMM64
    #undef LOAD_RBP_RAX
    #undef STORE_RAX
    #undef STORE_RAX_D32
    #undef LOAD_RSP_RAX_D32
    #undef STORE_XMM
    #undef LOAD_XMM
    #undef LOAD_XMM_FULL
    return o;
}

/* ── "dll!func" resolution ── */
static void* resolve_target(const char* name) {
    const char* bang = strchr(name, '!');
    if (bang) {
        char dll[128];
        size_t n = (size_t)(bang - name);
        if (n >= sizeof(dll)) n = sizeof(dll) - 1;
        memcpy(dll, name, n); dll[n] = '\0';
        return umf_resolve_function(dll, bang + 1);
    }
    return umf_resolve_function("kernel32.dll", name);
}

/* Cheap "looks like a function entry" heuristic: the byte before a function
 * entry is usually int3 (0xCC), a ret (0xC3/0xC2), a nop (0x90) or padding (0x00).
 * A mid-function instruction is preceded by the tail of the previous instruction,
 * which is almost never one of these. Used only to refuse force-return at a site
 * where its `ret` would corrupt the stack; detour mode is always allowed. */
static bool looks_like_entry(void* target) {
    const uint8_t* p = (const uint8_t*)target;
    uint8_t prev = 0;
    __try { prev = p[-1]; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return true; }  /* unreadable => don't block */
    return prev == 0xCC || prev == 0xC3 || prev == 0xC2 || prev == 0x90 || prev == 0x00;
}

/* ── umf.hook(target, fn, opts?) ── */
static int l_umf_hook(lua_State* L) {
    UmfMod* mod = (UmfMod*)lua_touserdata(L, lua_upvalueindex(1));

    if (mod && !(mod->capabilities & UMF_CAP_HOOK)) {
        return luaL_error(L, "mod '%s' lacks 'hook' capability", mod->name);
    }

    void* target = NULL;
    if (lua_type(L, 1) == LUA_TSTRING) {
        const char* s = lua_tostring(L, 1);
        /* A bare hex address ("7FF6CC4441E1" or "0x7FF6...") is an address, not
         * a module export. Only treat it as dll!func when it really names one. */
        char* end = NULL;
        unsigned long long hex = strtoull(s, &end, 16);
        if (end && *end == '\0' && end != s)
            target = (void*)(uintptr_t)hex;
        else
            target = resolve_target(s);
    } else if (lua_type(L, 1) == LUA_TLIGHTUSERDATA) {
        target = lua_touserdata(L, 1);
    } else if (lua_isnumber(L, 1)) {
        /* A numeric address: umf.hook(0x7FF6..., fn) works directly. A raw
         * integer is the normal form for an address found by the disassembler. */
        target = (void*)(uintptr_t)(uint64_t)lua_tointeger(L, 1);
    } else {
        return luaL_error(L, "umf.hook: arg 1 must be an address, '0x...', 'dll!func', or a resolved pointer");
    }
    if (!target) return luaL_error(L, "umf.hook: could not resolve target");

    luaL_checktype(L, 2, LUA_TFUNCTION);

    int priority = 0;
    int mode = 0;            /* 0 = detour (safe default), 1 = force return */
    bool allowAny = false;   /* bypass the entry heuristic for force return/skip */
    bool mutate = false;     /* detour callback may write the captured arguments */
    if (lua_istable(L, 3)) {
        lua_getfield(L, 3, "priority");
        if (lua_isnumber(L, -1)) priority = (int)lua_tointeger(L, -1);
        lua_pop(L, 1);
        lua_getfield(L, 3, "mode");
        if (lua_isstring(L, -1)) {
            const char* m = lua_tostring(L, -1);
            if (_stricmp(m, "return") == 0 || _stricmp(m, "force_return") == 0) mode = 1;
        }
        lua_pop(L, 1);
        lua_getfield(L, 3, "force_return");
        if (lua_toboolean(L, -1)) mode = 1;
        lua_pop(L, 1);
        lua_getfield(L, 3, "allow_any");
        allowAny = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
        lua_getfield(L, 3, "mutate");
        mutate = lua_toboolean(L, -1) != 0;
        lua_pop(L, 1);
    }

    if (mutate && mode == 1)
        return luaL_error(L, "umf.hook: {mutate=true} and force-return are separate modes; "
                              "use the default detour with mutate, or force-return without it");

    /* Force return `ret`s out of the target. That is only correct at a function
     * entry; at a mid-function instruction it pops a non-return address and
     * crashes. Refuse it there unless the operator explicitly allowed any site,
     * rather than silently corrupting the target (the reported Quick Hook crash). */
    if (mode == 1 && !allowAny && !looks_like_entry(target)) {
        return luaL_error(L, "umf.hook: force-return at %p does not look like a function "
                              "entry; that would corrupt the stack. Use the default detour "
                              "mode, or pass {allow_any=true} if you are certain", target);
    }
    /* Skipping the original is only safe when a return address is on the stack.
     * Mutation without skip stays available at any site. */
    const bool canSkip = mutate && (looks_like_entry(target) || allowAny);

    /* Allocate a slot id. Reuse a reclaimed id first so repeated hot-reloads do
     * not exhaust the fixed table; otherwise take the next fresh id. */
    LONG64 gen;
    int id;
    AcquireSRWLockExclusive(&g_lua_lock);
    if (g_lua_free_count > 0) {
        id = g_lua_free_ids[--g_lua_free_count];
    } else if (g_lua_hook_count < UMF_MAX_LUA_HOOKS) {
        id = g_lua_hook_count++;
    } else {
        ReleaseSRWLockExclusive(&g_lua_lock);
        return luaL_error(L, "too many Lua hooks (%d/%d in use) - call umf.unhook(id) to free a slot",
                          UMF_MAX_LUA_HOOKS, UMF_MAX_LUA_HOOKS);
    }
    LuaHook* h = &g_lua_hooks[id];
    memset(h, 0, sizeof(*h));
    h->id = id;
    gen = InterlockedIncrement64(&g_lua_generation);
    h->generation = gen;
    lh_set_state(h, L);       /* stored now; dispatch is still gated by active == 0 */
    h->target = target;
    h->mode = mode;
    h->mutate = mutate;
    h->canSkip = canSkip;
    ReleaseSRWLockExclusive(&g_lua_lock);

    /* Opaque dispatch token baked into the stub: slot id in the low byte, the
     * allocation generation above it. A stubbed-in dispatch from a reused slot
     * carries the old generation and is rejected by lua_dispatch. */
    const uint64_t tag = ((uint64_t)gen << 8) | (uint64_t)(unsigned)id;

    /* Persist the callback in the registry anchor table, keyed by id. */
    push_hooks_table(L);
    lua_pushvalue(L, 2);
    lua_rawseti(L, -2, (lua_Integer)id + 1);
    lua_pop(L, 1);

    /* Allocate + build the dispatch stub. A detour stub jumps to the trampoline
     * through a relay cell (p + UMF_LUA_RELAY_OFF), which the installer fills
     * before the target is patched, so the stub never needs the trampoline
     * address at build time and never clobbers a register to reach it. Every
     * failure below rolls the slot back: the id is reclaimed and the registry
     * callback cleared, so a failed umf.hook() never consumes a slot. */
    h->stub_slot = umf_trampoline_pool_allocate_near(
        &g_trampoline_pool, target, UMF_TRAMPOLINE_SLOT_SIZE);
    if (!h->stub_slot) { lua_hook_rollback(id); return luaL_error(L, "umf.hook: no trampoline slot"); }

    h->stub = h->stub_slot->code;
    size_t stubLen = mutate
        ? umf_lua_write_stub_mutable(h->stub, tag, (void*)&lua_dispatch, canSkip ? 1 : 0)
        : umf_lua_write_stub(h->stub, tag, (void*)&lua_dispatch, mode);
    if (stubLen >= UMF_LUA_RELAY_OFF) {
        lua_hook_rollback(id);
        return luaL_error(L, "umf.hook: stub overlaps its relay cell");
    }
    void** relay_cell = (void**)(h->stub + UMF_LUA_RELAY_OFF);
    *relay_cell = NULL;   // filled by the installer before the target is patched
    h->stub_slot->used_size = stubLen;
    if (!umf_trampoline_finalize(h->stub_slot, stubLen, false)) {
        lua_hook_rollback(id);
        return luaL_error(L, "umf.hook: finalize stub failed");
    }

    if (!umf_register_hook_addr_relay(target, "lua_hook", (void*)h->stub,
                                      priority, mod, (void**)&h->original, relay_cell)) {
        lua_hook_rollback(id);
        return luaL_error(L, "umf.hook: register failed");
    }
    /* Publish only now. A reachable hook must have a live chain entry, a
     * finalized stub and a stored callback; anything short of that rolled back
     * above rather than leaving a phantom active slot. */
    lh_set_active(h, 1);
    umf_apply_pending_batch();

    lua_pushinteger(L, id);
    return 1;
}

/* ── umf.unhook(id) ── */
static int l_umf_unhook(lua_State* L) {
    const lua_Integer requested = luaL_checkinteger(L, 1);
    bool ok = false;
    if (requested >= 0 && requested < UMF_MAX_LUA_HOOKS)
        ok = umf_lua_hook_unhook((int)requested);
    /* Boolean result, not an error: a script may safely unhook twice or hold a
     * stale id. Ids are slot-based and reused, so clear the variable after true. */
    lua_pushboolean(L, ok ? 1 : 0);
    return 1;
}

/* ── umf.call_original(a,b,c,d) — uses the trampoline of the current hook ── */
static int l_umf_call_original(lua_State* L) {
    if (t_current_hook < 0 || t_current_hook >= UMF_MAX_LUA_HOOKS)
        return luaL_error(L, "umf.call_original: not inside a hook");

    LuaHook* h = &g_lua_hooks[t_current_hook];
    if (!h->original) return luaL_error(L, "umf.call_original: no original");

    uint64_t a = (uint64_t)luaL_optinteger(L, 1, 0);
    uint64_t b = (uint64_t)luaL_optinteger(L, 2, 0);
    uint64_t c = (uint64_t)luaL_optinteger(L, 3, 0);
    uint64_t d = (uint64_t)luaL_optinteger(L, 4, 0);

    typedef uint64_t (*fn4)(uint64_t, uint64_t, uint64_t, uint64_t);
    uint64_t r = ((fn4)h->original)(a, b, c, d);

    lua_pushinteger(L, (lua_Integer)r);
    return 1;
}

static int l_umf_log(lua_State* L) {
    const char* msg = luaL_checkstring(L, 1);
    UMF_INFO("[lua] %s", msg);
    return 0;
}

static int l_umf_resolve(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    /* Accept both "dll!func" and ("dll", "func"); the Studio snippet uses the
     * two-argument form, so silently ignoring arg 2 would resolve the wrong
     * module. */
    void* addr = lua_isstring(L, 2)
                     ? umf_resolve_function(name, lua_tostring(L, 2))
                     : resolve_target(name);
    lua_pushlightuserdata(L, addr);
    return 1;
}

/* ── Memory access (in-process; the runtime is injected into the target) ──
 * Addresses may be passed as integers or as the lightuserdata returned by
 * umf.resolve / umf.aob. Reads/writes are fault-guarded so a bad address
 * returns nil/false instead of crashing the game. */

#include <windows.h>

static uintptr_t lua_addr(lua_State* L, int idx) {
    if (lua_islightuserdata(L, idx)) return (uintptr_t)lua_touserdata(L, idx);
    return (uintptr_t)(uint64_t)luaL_checkinteger(L, idx);
}

static int safe_copy(void* dst, const void* src, size_t n) {
    __try { memcpy(dst, src, n); return 1; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

static int prot_write(uintptr_t a, const void* src, size_t n) {
    DWORD old = 0;
    BOOL changed = VirtualProtect((void*)a, n, PAGE_EXECUTE_READWRITE, &old);
    int ok = safe_copy((void*)a, src, n);
    if (changed) { DWORD tmp; VirtualProtect((void*)a, n, old, &tmp); }
    return ok;
}

#define UMF_LUA_READ(NAME, CTYPE, PUSH)                              \
    static int NAME(lua_State* L) {                                  \
        uintptr_t a = lua_addr(L, 1);                                \
        CTYPE v;                                                     \
        if (!safe_copy(&v, (void*)a, sizeof(v))) { lua_pushnil(L); return 1; } \
        PUSH(L, v);                                                  \
        return 1;                                                    \
    }
UMF_LUA_READ(l_read_i8,  int8_t,   lua_pushinteger)
UMF_LUA_READ(l_read_i16, int16_t,  lua_pushinteger)
UMF_LUA_READ(l_read_i32, int32_t,  lua_pushinteger)
UMF_LUA_READ(l_read_u32, uint32_t, lua_pushinteger)
UMF_LUA_READ(l_read_i64, int64_t,  lua_pushinteger)
UMF_LUA_READ(l_read_f32, float,    lua_pushnumber)
UMF_LUA_READ(l_read_f64, double,   lua_pushnumber)

#define UMF_LUA_WRITE(NAME, CTYPE, GET)                              \
    static int NAME(lua_State* L) {                                  \
        uintptr_t a = lua_addr(L, 1);                                \
        CTYPE v = (CTYPE)GET(L, 2);                                  \
        lua_pushboolean(L, prot_write(a, &v, sizeof(v)));            \
        return 1;                                                    \
    }
UMF_LUA_WRITE(l_write_i8,  int8_t,   luaL_checkinteger)
UMF_LUA_WRITE(l_write_i16, int16_t,  luaL_checkinteger)
UMF_LUA_WRITE(l_write_i32, int32_t,  luaL_checkinteger)
UMF_LUA_WRITE(l_write_i64, int64_t,  luaL_checkinteger)
UMF_LUA_WRITE(l_write_f32, float,    luaL_checknumber)
UMF_LUA_WRITE(l_write_f64, double,   luaL_checknumber)

static int l_read_bytes(lua_State* L) {
    uintptr_t a = lua_addr(L, 1);
    size_t n = (size_t)luaL_checkinteger(L, 2);
    if (n == 0 || n > (1u << 20)) { lua_pushnil(L); return 1; }
    void* tmp = malloc(n);
    if (!tmp) { lua_pushnil(L); return 1; }
    if (!safe_copy(tmp, (void*)a, n)) { free(tmp); lua_pushnil(L); return 1; }
    lua_pushlstring(L, (const char*)tmp, n);
    free(tmp);
    return 1;
}

static int l_write_bytes(lua_State* L) {
    uintptr_t a = lua_addr(L, 1);
    size_t n = 0;
    const char* s = luaL_checklstring(L, 2, &n);
    lua_pushboolean(L, n ? prot_write(a, s, n) : 0);
    return 1;
}

/* ── pointer math ───────────────────────────────────────────────────────────
 * umf.read_ptr(addr) -> pointer value or nil (fault-guarded).
 * umf.write_ptr(addr, value) -> bool.
 * umf.read_ptr_chain(base, off1, off2, ...) -> final address or nil. Each step
 * reads a pointer at the current address plus that offset; a null or unreadable
 * link ends the chain with nil, so a bad chain can never crash the worker.
 * Offsets are signed, so a negative offset is a real backward travel. */
static bool lua_offset(uintptr_t addr, lua_Integer off, uintptr_t* out) {
    return umf_ptr_add_signed(addr, (int64_t)off, out);
}

static int l_read_ptr(lua_State* L) {
    uintptr_t a = lua_addr(L, 1);
    uint64_t v = 0;
    if (!safe_copy(&v, (void*)a, sizeof(v))) { lua_pushnil(L); return 1; }
    lua_pushinteger(L, (lua_Integer)v);
    return 1;
}

static int l_write_ptr(lua_State* L) {
    uintptr_t a = lua_addr(L, 1);
    uint64_t v = (uint64_t)(lua_Integer)luaL_checkinteger(L, 2);
    lua_pushboolean(L, prot_write(a, &v, sizeof(v)));
    return 1;
}

static int l_read_ptr_chain(lua_State* L) {
    const int n = lua_gettop(L);
    if (n < 1) { lua_pushnil(L); return 1; }

    uintptr_t addr;
    if (lua_islightuserdata(L, 1)) {
        addr = (uintptr_t)lua_touserdata(L, 1);
    } else {
        int ok = 0;
        lua_Integer base = lua_tointegerx(L, 1, &ok);
        if (!ok) { lua_pushnil(L); return 1; }
        addr = (uintptr_t)base;
    }
    if (!addr) { lua_pushnil(L); return 1; }

    for (int i = 2; i <= n; ++i) {
        int ok = 0;
        lua_Integer off = lua_tointegerx(L, i, &ok);
        if (!ok) { lua_pushnil(L); return 1; }
        uintptr_t step = 0;
        if (!lua_offset(addr, off, &step) || !step) { lua_pushnil(L); return 1; }
        uint64_t v = 0;
        if (!safe_copy(&v, (void*)step, sizeof(v))) { lua_pushnil(L); return 1; }
        addr = (uintptr_t)v;
        if (!addr) { lua_pushnil(L); return 1; }
    }
    lua_pushinteger(L, (lua_Integer)addr);
    return 1;
}

/* ── nop with exact undo ────────────────────────────────────────────────────
 * umf.nop(addr, n) returns `true, originalBytes` on success. The original bytes
 * let a DISABLE script restore the site even though the pattern it searched for
 * is now gone (a NOP'd instruction no longer matches its own signature).
 * umf.restore(addr [, bytes]) writes bytes back; with no bytes it restores the
 * most recent umf.nop at that address from a small per-session undo ring. Every
 * call here runs under the Lua exec lock, so the ring needs no extra lock. */
#define UMF_NOP_UNDO_MAX 64
#define UMF_NOP_UNDO_BYTES 256
typedef struct {
    uintptr_t addr;
    bool      used;
    size_t    len;
    uint8_t   bytes[UMF_NOP_UNDO_BYTES];
} LuaNopUndo;
static LuaNopUndo g_nop_undo[UMF_NOP_UNDO_MAX];
static unsigned    g_nop_undo_next = 0;

static void nop_undo_remember(uintptr_t addr, const uint8_t* orig, size_t n) {
    LuaNopUndo* slot = &g_nop_undo[g_nop_undo_next];
    g_nop_undo_next = (g_nop_undo_next + 1) % UMF_NOP_UNDO_MAX;
    slot->addr = addr;
    slot->used = true;
    slot->len = n < UMF_NOP_UNDO_BYTES ? n : UMF_NOP_UNDO_BYTES;
    memcpy(slot->bytes, orig, slot->len);
}

static LuaNopUndo* nop_undo_find(uintptr_t addr) {
    /* Newest first: the ring advances forward, so scan backward. */
    for (int k = 0; k < UMF_NOP_UNDO_MAX; ++k) {
        unsigned i = (g_nop_undo_next + UMF_NOP_UNDO_MAX - 1 - (unsigned)k) % UMF_NOP_UNDO_MAX;
        if (g_nop_undo[i].used && g_nop_undo[i].addr == addr) return &g_nop_undo[i];
    }
    return NULL;
}

static int l_nop(lua_State* L) {
    uintptr_t a = lua_addr(L, 1);
    size_t n = (size_t)luaL_checkinteger(L, 2);
    if (n == 0 || n > UMF_NOP_UNDO_BYTES) { lua_pushboolean(L, 0); return 1; }
    unsigned char* orig = (unsigned char*)malloc(n);
    unsigned char* filled = (unsigned char*)malloc(n);
    if (!orig || !filled) { free(orig); free(filled); lua_pushboolean(L, 0); return 1; }
    /* Read the original bytes first so the caller (and the undo ring) can restore
     * them. A failed read aborts before any write. */
    if (!safe_copy(orig, (void*)a, n)) {
        free(orig); free(filled);
        lua_pushboolean(L, 0);
        return 1;
    }
    memset(filled, 0x90, n);
    int ok = prot_write(a, filled, n);
    if (ok) nop_undo_remember(a, orig, n);
    free(filled);
    if (!ok) { free(orig); lua_pushboolean(L, 0); return 1; }
    lua_pushboolean(L, 1);
    lua_pushlstring(L, (const char*)orig, n);   /* exact bytes for a DISABLE script */
    free(orig);
    return 2;
}

/* umf.restore(addr [, bytes]) -> bool. With `bytes`, writes those back (the value
 * umf.nop returned). Without, restores the most recent nop at `addr`. */
static int l_restore(lua_State* L) {
    uintptr_t a = lua_addr(L, 1);
    if (lua_isstring(L, 2)) {
        size_t n = 0;
        const char* s = lua_tolstring(L, 2, &n);
        if (!n || n > UMF_NOP_UNDO_BYTES) { lua_pushboolean(L, 0); return 1; }
        lua_pushboolean(L, prot_write(a, s, n));
        return 1;
    }
    LuaNopUndo* slot = nop_undo_find(a);
    if (!slot) { lua_pushboolean(L, 0); return 1; }
    const int ok = prot_write(a, slot->bytes, slot->len);
    if (ok) slot->used = false;
    lua_pushboolean(L, ok);
    return 1;
}

static int l_module_base(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    HMODULE h = GetModuleHandleA(name);
    if (!h) { lua_pushnil(L); return 1; }
    lua_pushinteger(L, (lua_Integer)(uintptr_t)h);
    return 1;
}

static int l_aob(lua_State* L) {
    const char* pattern = luaL_checkstring(L, 1);
    const char* module = luaL_optstring(L, 2, NULL);
    void* found = umf_aob_scan(pattern, module);
    if (!found) { lua_pushnil(L); return 1; }
    lua_pushinteger(L, (lua_Integer)(uintptr_t)found);
    return 1;
}

/* ── §ASM: code caves, assembling, and detours ──────────────────────────────
 * These give Lua the same power the tool's Auto Assembler tab has: reserve an
 * RWX cave, assemble instructions into it, and redirect game code there. */

/* Allocate RWX memory, preferring a hole within +-2GB of `prefer` so that a
 * 5-byte E9 jump can reach it; falls back to anywhere. */
static void* alloc_exec_near(uintptr_t prefer, size_t size) {
    const uintptr_t GRAN = 0x10000;
    const uintptr_t SPAN = 0x7FFF0000ULL;
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    uintptr_t minA = (uintptr_t)si.lpMinimumApplicationAddress;
    uintptr_t maxA = (uintptr_t)si.lpMaximumApplicationAddress;
    if (prefer) {
        uintptr_t lo = (prefer > SPAN) ? prefer - SPAN : minA;
        uintptr_t hi = (prefer + SPAN < maxA) ? prefer + SPAN : maxA;
        if (lo < minA) lo = minA;
        for (int dir = 0; dir < 2; ++dir) {
            uintptr_t probe = (prefer + GRAN - 1) & ~(GRAN - 1);
            while (probe >= lo && probe <= hi) {
                MEMORY_BASIC_INFORMATION mbi;
                if (VirtualQuery((LPCVOID)probe, &mbi, sizeof(mbi)) == 0) break;
                uintptr_t rbase = (uintptr_t)mbi.BaseAddress;
                if (mbi.State == MEM_FREE) {
                    uintptr_t cand = (rbase + GRAN - 1) & ~(GRAN - 1);
                    uintptr_t rend = rbase + mbi.RegionSize;
                    if (cand + size <= rend && cand >= lo && cand <= hi) {
                        void* p = VirtualAlloc((LPVOID)cand, size,
                                               MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
                        if (p) return p;
                    }
                }
                if (dir == 0) {
                    uintptr_t next = rbase + mbi.RegionSize;
                    if (next <= probe) break;
                    probe = (next + GRAN - 1) & ~(GRAN - 1);
                } else {
                    if (rbase < GRAN) break;
                    uintptr_t prev = rbase - GRAN;
                    if (prev >= probe) break;
                    probe = prev & ~(GRAN - 1);
                }
            }
        }
    }
    return VirtualAlloc(NULL, size, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
}

/* umf.alloc(size [, nearAddress]) -> address (NOP-filled RWX), or nil */
static int l_alloc(lua_State* L) {
    size_t n = (size_t)luaL_checkinteger(L, 1);
    uintptr_t prefer = (uintptr_t)(uint64_t)luaL_optinteger(L, 2, 0);
    if (n == 0 || n > (16u << 20)) { lua_pushnil(L); return 1; }
    void* p = alloc_exec_near(prefer, n);
    if (!p) { lua_pushnil(L); return 1; }
    memset(p, 0x90, n);
    lua_pushinteger(L, (lua_Integer)(uintptr_t)p);
    return 1;
}

/* umf.free(address) -> bool */
static int l_free(lua_State* L) {
    uintptr_t a = lua_addr(L, 1);
    lua_pushboolean(L, a ? (VirtualFree((LPVOID)a, 0, MEM_RELEASE) != 0) : 0);
    return 1;
}

/* umf.assemble(text [, atAddress]) -> byte string, or nil + error message.
 * `text` may hold several newline-separated instructions. Addresses matter for
 * jmp/call, so pass the address the code will live at. */
static int l_assemble(lua_State* L) {
    const char* text = luaL_checkstring(L, 1);
    uint64_t rip = (uint64_t)(uintptr_t)luaL_optinteger(L, 2, 0);
    unsigned char out[1024];
    size_t total = 0;
    char line[512], err[192];
    const char* p = text;
    int lineno = 0;
    for (;;) {
        size_t k = 0;
        while (*p && *p != '\n' && k < sizeof(line) - 1) line[k++] = *p++;
        line[k] = 0;
        lineno++;
        /* The copy stops one short of the buffer; if the next char is still part
         * of the line (not a newline or the terminator) the source line exceeded
         * the buffer. Refuse it instead of silently assembling a truncated line. */
        if (*p && *p != '\n') {
            lua_pushnil(L);
            lua_pushfstring(L, "line %d: source line exceeds %d bytes", lineno,
                            (int)sizeof(line) - 1);
            return 2;
        }
        err[0] = 0;
        size_t n = umf_asm_encode(line, rip + total, out + total,
                                  sizeof(out) - total, err, sizeof(err));
        if (!n && err[0]) {
            lua_pushnil(L);
            lua_pushfstring(L, "line %d: %s", lineno, err);
            return 2;
        }
        total += n;
        if (*p == '\n') { p++; continue; }
        break;
    }
    if (!total) { lua_pushnil(L); lua_pushstring(L, "nothing to assemble"); return 2; }
    lua_pushlstring(L, (const char*)out, total);
    return 1;
}

/* Bounded runtime ledger for raw umf.detour / umf.protect calls so fail-closed
 * runtimeUnload detects un-reverted raw Lua patches (ADR-052). */
#define UMF_LUA_PATCH_LEDGER_MAX 64
typedef struct {
    uintptr_t addr;
    size_t    len;
    bool      used;
    bool      is_protect;
} LuaRawPatchEntry;
static LuaRawPatchEntry g_raw_patch_ledger[UMF_LUA_PATCH_LEDGER_MAX];
static unsigned         g_raw_patch_next = 0;

static void raw_patch_ledger_record(uintptr_t addr, size_t len, bool is_protect) {
    LuaRawPatchEntry* e = &g_raw_patch_ledger[g_raw_patch_next];
    g_raw_patch_next = (g_raw_patch_next + 1) % UMF_LUA_PATCH_LEDGER_MAX;
    e->addr = addr;
    e->len = len;
    e->used = true;
    e->is_protect = is_protect;
}

/* umf.detour(at, dest) -> original bytes (string) or nil.
 * Writes a 5-byte E9 jump when `dest` is within range, else a 14-byte FF/25
 * indirect jump. Keep the returned string to restore the original code. */
static int l_detour(lua_State* L) {
    uintptr_t at = lua_addr(L, 1);
    uintptr_t dest = lua_addr(L, 2);
    unsigned char jmp[16], orig[16];
    size_t n = umf_asm_make_jmp((uint64_t)at, (uint64_t)dest, jmp, sizeof(jmp));
    if (!n) { lua_pushnil(L); return 1; }
    if (!safe_copy(orig, (void*)at, n)) { lua_pushnil(L); return 1; }
    if (!prot_write(at, jmp, n)) { lua_pushnil(L); return 1; }
    raw_patch_ledger_record(at, n, false);
    lua_pushlstring(L, (const char*)orig, n);
    return 1;
}

/* umf.protect(addr, size) -> previous protection flags, or nil */
static int l_protect(lua_State* L) {
    uintptr_t a = lua_addr(L, 1);
    size_t n = (size_t)luaL_checkinteger(L, 2);
    DWORD old = 0;
    if (!n || !VirtualProtect((void*)a, n, PAGE_EXECUTE_READWRITE, &old)) {
        lua_pushnil(L);
        return 1;
    }
    raw_patch_ledger_record(a, n, true);
    lua_pushinteger(L, (lua_Integer)old);
    return 1;
}

/* ── §SCAN: value scans with a cancellable handle ────────────────────────────
 * umf.scan(type, value) -> handle (lightuserdata wrapped in a userdata), or nil.
 * umf.scan_next(h, compare, value) -> remaining count.
 * umf.scan_count(h), umf.scan_value(h, i), umf.scan_cancel(h), umf.scan_free(h).
 * The handle owns an UmfScanSession; a finalizer frees it so a script that drops
 * the handle never leaks. Cancellation is real: umf.scan_cancel sets the session
 * flag another thread reads at each checkpoint. */
typedef struct {
    UmfScanSession* session;
} LuaScanHandle;

static bool lua_scan_type_is_float(UmfScanType t) {
    return t == UMF_SCAN_F32 || t == UMF_SCAN_F64;
}

/* Keep integer scans exact: Lua 5.4 has a real 64-bit integer type, so an
 * integer argument is passed as i64 rather than round-tripped through double. */
static UmfScanValueEx lua_scan_value(lua_State* L, int idx, UmfScanType type) {
    UmfScanValueEx v;
    memset(&v, 0, sizeof(v));
    if (lua_scan_type_is_float(type)) {
        v.f64 = luaL_checknumber(L, idx);
        v.i64 = (int64_t)v.f64;
    } else {
        int isnum = 0;
        lua_Integer i = lua_tointegerx(L, idx, &isnum);
        if (!isnum) i = (lua_Integer)luaL_checknumber(L, idx);
        v.i64 = (int64_t)i;
        v.f64 = (double)i;
    }
    return v;
}

/* Optional scope argument for umf.scan:
 *   nil / "all"                 every readable region (slow)
 *   "writable" / "data" / "heap" committed writable pages only (fast, typical)
 *   "re3.exe"                   one loaded module image
 *   { base = 0x..., size = N }  explicit range                                */
static UmfScanSession* lua_scoped_scan(lua_State* L, UmfScanType type,
                                       UmfScanValueEx value, int scopeIdx,
                                       const char** err) {
    *err = NULL;
    if (lua_isnoneornil(L, scopeIdx))
        return umf_scan_first_scope_ex(type, value, UMF_SCAN_SCOPE_ALL, NULL, NULL, 0);

    if (lua_isstring(L, scopeIdx)) {
        const char* s = lua_tostring(L, scopeIdx);
        if (!s || !s[0] || _stricmp(s, "all") == 0)
            return umf_scan_first_scope_ex(type, value, UMF_SCAN_SCOPE_ALL, NULL, NULL, 0);
        if (_stricmp(s, "writable") == 0 || _stricmp(s, "data") == 0 ||
            _stricmp(s, "heap") == 0)
            return umf_scan_first_scope_ex(type, value, UMF_SCAN_SCOPE_WRITABLE, NULL, NULL, 0);
        UmfScanSession* ss = umf_scan_first_scope_ex(type, value, UMF_SCAN_SCOPE_MODULE,
                                                     s, NULL, 0);
        if (!ss) *err = "module not loaded (or not a PE image)";
        return ss;
    }

    if (lua_istable(L, scopeIdx)) {
        lua_getfield(L, scopeIdx, "base");
        lua_getfield(L, scopeIdx, "size");
        int hasBase = lua_isnumber(L, -2), hasSize = lua_isnumber(L, -1);
        uint64_t base = hasBase ? (uint64_t)lua_tointeger(L, -2) : 0;
        uint64_t size = hasSize ? (uint64_t)lua_tointeger(L, -1) : 0;
        lua_pop(L, 2);
        if (!base || !size) { *err = "range table needs numeric base and size"; return NULL; }
        UmfScanSession* ss = umf_scan_first_scope_ex(type, value, UMF_SCAN_SCOPE_RANGE,
                                                     NULL, (const void*)(uintptr_t)base,
                                                     (size_t)size);
        if (!ss) *err = "invalid range";
        return ss;
    }

    *err = "scope must be nil, a module name, 'writable', or {base=,size=}";
    return NULL;
}

static int l_scan(lua_State* L) {
    UmfScanType type = (UmfScanType)(int)luaL_optinteger(L, 1, UMF_SCAN_I32);
    if (type < UMF_SCAN_I8 || type > UMF_SCAN_F64) {
        lua_pushnil(L);
        lua_pushstring(L, "type must be 0..5 (I8,I16,I32,I64,F32,F64)");
        return 2;
    }
    UmfScanValueEx value = lua_scan_value(L, 2, type);
    const char* err = NULL;
    UmfScanSession* s = lua_scoped_scan(L, type, value, 3, &err);
    if (!s) {
        lua_pushnil(L);
        lua_pushstring(L, err ? err : "scan failed (out of memory?)");
        return 2;
    }
    LuaScanHandle* h = (LuaScanHandle*)lua_newuserdata(L, sizeof(*h));
    h->session = s;
    luaL_getmetatable(L, "umf.scan");
    lua_setmetatable(L, -2);
    return 1;
}

static UmfScanSession* scan_arg(lua_State* L, int idx) {
    LuaScanHandle* h = (LuaScanHandle*)luaL_checkudata(L, idx, "umf.scan");
    return h ? h->session : NULL;
}

static int l_scan_next(lua_State* L) {
    UmfScanSession* s = scan_arg(L, 1);
    if (!s) { lua_pushinteger(L, 0); return 1; }
    UmfScanCompare cmp = (UmfScanCompare)(int)luaL_optinteger(L, 2, UMF_SCAN_EXACT);
    if (cmp < UMF_SCAN_EXACT || cmp > UMF_SCAN_DECREASED) {
        lua_pushinteger(L, umf_scan_count(s));
        return 1;
    }
    UmfScanValueEx value;
    memset(&value, 0, sizeof(value));
    int isnum = 0;
    lua_Number num = lua_tonumberx(L, 3, &isnum);
    int isinteger = 0;
    lua_Integer i64 = lua_tointegerx(L, 3, &isinteger);
    if (isinteger) {
        value.i64 = (int64_t)i64;
        value.f64 = (double)i64;
    } else {
        value.f64 = isnum ? (double)num : 0.0;
        value.i64 = (int64_t)value.f64;
    }
    lua_pushinteger(L, umf_scan_next_ex(s, cmp, value));
    return 1;
}

static int l_scan_count(lua_State* L) {
    lua_pushinteger(L, umf_scan_count(scan_arg(L, 1)));
    return 1;
}

static int l_scan_value(lua_State* L) {
    UmfScanSession* s = scan_arg(L, 1);
    int i = (int)luaL_optinteger(L, 2, 0);
    double v = 0;
    if (s && umf_scan_value_at(s, i, &v)) lua_pushnumber(L, v);
    else lua_pushnil(L);
    return 1;
}

static int l_scan_cancel(lua_State* L) {
    UmfScanSession* s = scan_arg(L, 1);
    if (s) umf_scan_cancel(s);
    return 0;
}

/* umf.scan_addr(h, i) -> address or nil. Without this a script can find a value
 * but never learn where it lives, so it cannot write to it. */
static int l_scan_addr(lua_State* L) {
    UmfScanSession* s = scan_arg(L, 1);
    int i = (int)luaL_optinteger(L, 2, 0);
    void* a = NULL;
    if (s && umf_scan_addr_at(s, i, &a) && a)
        lua_pushinteger(L, (lua_Integer)(uintptr_t)a);
    else
        lua_pushnil(L);
    return 1;
}

/* umf.scan_results(h [, max]) -> array of result addresses (1-based). */
static int l_scan_results(lua_State* L) {
    UmfScanSession* s = scan_arg(L, 1);
    int max = (int)luaL_optinteger(L, 2, 64);
    if (max < 0) max = 0;
    if (max > 4096) max = 4096;
    int n = s ? umf_scan_count(s) : 0;
    if (n < max) max = n;
    lua_createtable(L, max, 0);
    int placed = 0;
    for (int i = 0; i < max; i++) {
        void* a = NULL;
        if (!umf_scan_addr_at(s, i, &a) || !a) break;
        lua_pushinteger(L, (lua_Integer)(uintptr_t)a);
        lua_rawseti(L, -2, ++placed);
    }
    return 1;
}

/* ── per-frame callbacks ────────────────────────────────────────────────────
 * umf.on_frame(fn) -> id, umf.off_frame(id) -> bool. The host ticks them once
 * per rendered frame (the Present hook), which is the only scheduling a
 * sandbox without os/coroutine can offer. A callback that raises is removed and
 * logged once instead of repeating every frame. */

static void clear_frame_slot(lua_State* L, int slot) {
    if (!g_frame_cbs[slot].used) return;
    luaL_unref(L, LUA_REGISTRYINDEX, g_frame_cbs[slot].ref);
    g_frame_cbs[slot].used = false;
    g_frame_cbs[slot].ref = 0;
    InterlockedDecrement(&g_frame_count);
}

static int l_on_frame(lua_State* L) {
    luaL_checktype(L, 1, LUA_TFUNCTION);
    if (L != g_eval_L)
        return luaL_error(L,
            "umf.on_frame: only the interactive REPL sandbox can register a "
            "frame callback");
    int slot = -1;
    for (int i = 0; i < UMF_MAX_FRAME_CALLBACKS; i++)
        if (!g_frame_cbs[i].used) { slot = i; break; }
    if (slot < 0)
        return luaL_error(L, "umf.on_frame: all %d frame callback slots are in use - call umf.off_frame(id) to free one",
                          UMF_MAX_FRAME_CALLBACKS);
    lua_pushvalue(L, 1);
    int ref = luaL_ref(L, LUA_REGISTRYINDEX);
    g_frame_cbs[slot].used = true;
    g_frame_cbs[slot].ref = ref;
    InterlockedIncrement(&g_frame_count);
    lua_pushinteger(L, slot + 1);
    return 1;
}

/* ── time scaling (Phase D spike) ────────────────────────────────────────────
 * Inline hooks on QueryPerformanceCounter / GetTickCount64 / GetTickCount publish
 * a scaled, strictly monotonic clock. The pure math in tool/timer_scale.cpp is
 * unit-tested and mirrors this. Scaling perturbs audio and physics, so it is only
 * ever active after an explicit umf.speed(rate) call and defaults to identity. */
typedef BOOL      (WINAPI *QpcFn)(LARGE_INTEGER*);
typedef ULONGLONG (WINAPI *Gc64Fn)(void);
typedef DWORD     (WINAPI *GcFn)(void);

static QpcFn        g_qpc_orig = NULL;
static Gc64Fn       g_gc64_orig = NULL;
static GcFn         g_gc_orig = NULL;
static SRWLOCK      g_qpc_lock = SRWLOCK_INIT;
static SRWLOCK      g_gc_lock = SRWLOCK_INIT;
static int64_t      g_qpc_origin = 0, g_qpc_last = 0; static bool g_qpc_started = false;
static int64_t      g_gc_origin = 0,  g_gc_last = 0;  static bool g_gc_started = false;
static double       g_speed_qpc_rate = 1.0, g_speed_gc_rate = 1.0;
static volatile LONG g_speed_enabled = 0;
static UmfHookTarget* g_speed_qpc_target = NULL;
static UmfHookTarget* g_speed_gc64_target = NULL;
static UmfHookTarget* g_speed_gc_target = NULL;

static double rt_clamp_rate(double r) {
    if (!(r > 0.0) || r != r) return 1.0;
    if (r < 0.25) return 0.25;
    if (r > 4.0) return 4.0;
    return r;
}

/* Mirror of hx::scale_time: publish origin + (real-origin)*rate, floored at last. */
static int64_t rt_scale(int64_t real, int64_t* origin, int64_t* last, bool* started, double rate) {
    if (!*started) { *origin = real; *last = real; *started = true; return real; }
    double sc = (double)*origin + (double)(real - *origin) * rate;
    int64_t v = (int64_t)(sc >= 0 ? (sc + 0.5) : (sc - 0.5));
    if (v < *last) v = *last;
    *last = v;
    return v;
}

static BOOL WINAPI speed_qpc_hook(LARGE_INTEGER* out) {
    LARGE_INTEGER real;
    if (!g_qpc_orig || !g_qpc_orig(&real)) return FALSE;
    if (!InterlockedCompareExchange(&g_speed_enabled, 0, 0)) { out->QuadPart = real.QuadPart; return TRUE; }
    AcquireSRWLockExclusive(&g_qpc_lock);
    out->QuadPart = rt_scale(real.QuadPart, &g_qpc_origin, &g_qpc_last, &g_qpc_started, g_speed_qpc_rate);
    ReleaseSRWLockExclusive(&g_qpc_lock);
    return TRUE;
}

static ULONGLONG WINAPI speed_gc64_hook(void) {
    if (!g_gc64_orig) return 0;
    ULONGLONG real = g_gc64_orig();
    if (!InterlockedCompareExchange(&g_speed_enabled, 0, 0)) return real;
    AcquireSRWLockExclusive(&g_gc_lock);
    ULONGLONG v = (ULONGLONG)rt_scale((int64_t)real, &g_gc_origin, &g_gc_last, &g_gc_started, g_speed_gc_rate);
    ReleaseSRWLockExclusive(&g_gc_lock);
    return v;
}

static DWORD WINAPI speed_gc_hook(void) {
    return (DWORD)speed_gc64_hook();
}

/* umf.speed(rate) -> bool : install (once) and set the clock rate. */
static int l_speed(lua_State* L) {
    double rate = luaL_checknumber(L, 1);
    double clamped = rt_clamp_rate(rate);

    if (!InterlockedCompareExchange(&g_speed_enabled, 0, 0)) {
        /* First call: install the inline hooks. Each is a single C hook; the chain
         * runs it and it calls the trampoline for the real value. */
        void* qpc = umf_resolve_function("kernel32.dll", "QueryPerformanceCounter");
        void* gc64 = umf_resolve_function("kernel32.dll", "GetTickCount64");
        void* gc = umf_resolve_function("kernel32.dll", "GetTickCount");
        if (qpc) { umf_register_hook_addr(qpc, "speed_qpc", (void*)&speed_qpc_hook, 0, NULL, (void**)&g_qpc_orig);
                   g_speed_qpc_target = umf_hook_registry_find(qpc); }
        if (gc64) { umf_register_hook_addr(gc64, "speed_gc64", (void*)&speed_gc64_hook, 0, NULL, (void**)&g_gc64_orig);
                    g_speed_gc64_target = umf_hook_registry_find(gc64); }
        if (gc) { umf_register_hook_addr(gc, "speed_gc", (void*)&speed_gc_hook, 0, NULL, (void**)&g_gc_orig);
                  g_speed_gc_target = umf_hook_registry_find(gc); }
        umf_apply_pending_batch();
    }

    AcquireSRWLockExclusive(&g_qpc_lock);
    g_speed_qpc_rate = clamped;
    g_qpc_started = false;   /* re-seed the origin at the new rate */
    ReleaseSRWLockExclusive(&g_qpc_lock);
    AcquireSRWLockExclusive(&g_gc_lock);
    g_speed_gc_rate = clamped;
    g_gc_started = false;
    ReleaseSRWLockExclusive(&g_gc_lock);
    InterlockedExchange(&g_speed_enabled, 1);

    UMF_WARN("[lua] speed(%.2f) - experimental clock scaling; audio/physics may desync", clamped);
    lua_pushboolean(L, 1);
    return 1;
}

/* ── Live Trainer Parameter & Captured Pointer Store (ADR-054) ── */
#define UMF_MAX_PARAMS        64
#define UMF_MAX_CAPTURED_PTRS 32
#define UMF_PARAM_NAME_MAX    32

typedef struct {
    bool   used;
    char   name[UMF_PARAM_NAME_MAX];
    double value;
} UmfParamSlot;

typedef struct {
    bool     used;
    char     name[UMF_PARAM_NAME_MAX];
    uint64_t addr;
} UmfPtrSlot;

static SRWLOCK      g_param_lock = SRWLOCK_INIT;
static UmfParamSlot g_params[UMF_MAX_PARAMS];
static UmfPtrSlot   g_ptrs[UMF_MAX_CAPTURED_PTRS];

bool umf_param_set(const char* name, double value) {
    if (!name || !name[0]) return false;
    AcquireSRWLockExclusive(&g_param_lock);
    int freeIdx = -1;
    for (int i = 0; i < UMF_MAX_PARAMS; ++i) {
        if (g_params[i].used && _stricmp(g_params[i].name, name) == 0) {
            g_params[i].value = value;
            ReleaseSRWLockExclusive(&g_param_lock);
            return true;
        }
        if (!g_params[i].used && freeIdx < 0) freeIdx = i;
    }
    if (freeIdx >= 0) {
        g_params[freeIdx].used = true;
        strncpy_s(g_params[freeIdx].name, sizeof(g_params[freeIdx].name), name, _TRUNCATE);
        g_params[freeIdx].value = value;
        ReleaseSRWLockExclusive(&g_param_lock);
        return true;
    }
    ReleaseSRWLockExclusive(&g_param_lock);
    return false;
}

double umf_param_get(const char* name, double default_val, bool* found) {
    if (found) *found = false;
    if (!name || !name[0]) return default_val;
    AcquireSRWLockShared(&g_param_lock);
    for (int i = 0; i < UMF_MAX_PARAMS; ++i) {
        if (g_params[i].used && _stricmp(g_params[i].name, name) == 0) {
            double v = g_params[i].value;
            if (found) *found = true;
            ReleaseSRWLockShared(&g_param_lock);
            return v;
        }
    }
    ReleaseSRWLockShared(&g_param_lock);
    return default_val;
}

bool umf_capture_ptr_set(const char* name, uint64_t addr) {
    if (!name || !name[0]) return false;
    AcquireSRWLockExclusive(&g_param_lock);
    int freeIdx = -1;
    for (int i = 0; i < UMF_MAX_CAPTURED_PTRS; ++i) {
        if (g_ptrs[i].used && _stricmp(g_ptrs[i].name, name) == 0) {
            g_ptrs[i].addr = addr;
            ReleaseSRWLockExclusive(&g_param_lock);
            return true;
        }
        if (!g_ptrs[i].used && freeIdx < 0) freeIdx = i;
    }
    if (freeIdx >= 0) {
        g_ptrs[freeIdx].used = true;
        strncpy_s(g_ptrs[freeIdx].name, sizeof(g_ptrs[freeIdx].name), name, _TRUNCATE);
        g_ptrs[freeIdx].addr = addr;
        ReleaseSRWLockExclusive(&g_param_lock);
        return true;
    }
    ReleaseSRWLockExclusive(&g_param_lock);
    return false;
}

uint64_t umf_capture_ptr_get(const char* name, bool* found) {
    if (found) *found = false;
    if (!name || !name[0]) return 0;
    AcquireSRWLockShared(&g_param_lock);
    for (int i = 0; i < UMF_MAX_CAPTURED_PTRS; ++i) {
        if (g_ptrs[i].used && _stricmp(g_ptrs[i].name, name) == 0) {
            uint64_t a = g_ptrs[i].addr;
            if (found) *found = true;
            ReleaseSRWLockShared(&g_param_lock);
            return a;
        }
    }
    ReleaseSRWLockShared(&g_param_lock);
    return 0;
}

void umf_param_clear_all(void) {
    AcquireSRWLockExclusive(&g_param_lock);
    memset(g_params, 0, sizeof(g_params));
    memset(g_ptrs, 0, sizeof(g_ptrs));
    ReleaseSRWLockExclusive(&g_param_lock);
}

/* umf.param(name [, default]) -> number */
static int l_param_get(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    double def = luaL_optnumber(L, 2, 0.0);
    lua_pushnumber(L, umf_param_get(name, def, NULL));
    return 1;
}

/* umf.set_param(name, value) -> bool */
static int l_param_set(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    double val = luaL_checknumber(L, 2);
    lua_pushboolean(L, umf_param_set(name, val) ? 1 : 0);
    return 1;
}

/* umf.capture_ptr(name, addr) -> bool */
static int l_capture_ptr(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    uint64_t addr = (uint64_t)luaL_checkinteger(L, 2);
    lua_pushboolean(L, umf_capture_ptr_set(name, addr) ? 1 : 0);
    return 1;
}

/* umf.get_ptr(name) -> integer (0 if not captured) */
static int l_get_ptr(lua_State* L) {
    const char* name = luaL_checkstring(L, 1);
    lua_pushinteger(L, (lua_Integer)umf_capture_ptr_get(name, NULL));
    return 1;
}

/* umf.speed_off() -> bool : revert to a real clock. */
static int l_speed_off(lua_State* L) {
    InterlockedExchange(&g_speed_enabled, 0);
    if (g_speed_qpc_target)  { umf_queue_hook_disable(g_speed_qpc_target); }
    if (g_speed_gc64_target) { umf_queue_hook_disable(g_speed_gc64_target); }
    if (g_speed_gc_target)   { umf_queue_hook_disable(g_speed_gc_target); }
    umf_apply_pending_batch();
    g_speed_qpc_target = g_speed_gc64_target = g_speed_gc_target = NULL;
    g_qpc_orig = NULL; g_gc64_orig = NULL; g_gc_orig = NULL;
    UMF_INFO("[lua] speed_off: clock restored");
    lua_pushboolean(L, 1);
    return 1;
}

static int l_off_frame(lua_State* L) {
    if (L != g_eval_L) return luaL_error(L, "umf.off_frame: wrong sandbox");
    int slot = (int)luaL_checkinteger(L, 1) - 1;
    if (slot < 0 || slot >= UMF_MAX_FRAME_CALLBACKS || !g_frame_cbs[slot].used) {
        lua_pushboolean(L, 0);
        return 1;
    }
    clear_frame_slot(L, slot);
    lua_pushboolean(L, 1);
    return 1;
}

void umf_lua_frame_tick(void) {
    if (InterlockedCompareExchange(&g_frame_count, 0, 0) <= 0) return;
    lua_State* L = g_eval_L;
    if (!L) return;
    /* Never stall the render thread behind a long interactive eval (e.g. a
     * whole-process scan): skip this frame's tick instead of blocking Present. */
    if (!umf_lua_exec_try_lock()) return;
    for (int i = 0; i < UMF_MAX_FRAME_CALLBACKS; i++) {
        if (!g_frame_cbs[i].used) continue;
        lua_rawgeti(L, LUA_REGISTRYINDEX, g_frame_cbs[i].ref);
        if (!lua_isfunction(L, -1)) {
            lua_pop(L, 1);
            clear_frame_slot(L, i);
            continue;
        }
        int rc = umf_lua_sandboxed_pcall_budget(L, 0, 0, 0, 1);
        if (rc != LUA_OK) {
            const char* e = lua_tostring(L, -1);
            UMF_ERROR("Lua on_frame callback %d failed and was removed: %s",
                      i + 1, e ? e : "?");
            lua_pop(L, 1);
            clear_frame_slot(L, i);
        }
    }
    umf_lua_exec_unlock();
}

static int l_scan_gc(lua_State* L) {
    LuaScanHandle* h = (LuaScanHandle*)luaL_checkudata(L, 1, "umf.scan");
    if (h && h->session) { umf_scan_free(h->session); h->session = NULL; }
    return 0;
}

static int l_scan_free(lua_State* L) { return l_scan_gc(L); }

void umf_lua_setup_api(lua_State* L, UmfMod* mod) {
    lua_newtable(L);                       /* umf = {} */

    /* Push `mod` as an upvalue for the capability-aware umf.hook. */
    lua_pushlightuserdata(L, mod);
    lua_pushcclosure(L, l_umf_hook, 1);
    lua_setfield(L, -2, "hook");
    lua_pushcfunction(L, l_umf_unhook); lua_setfield(L, -2, "unhook");

    lua_pushcfunction(L, l_umf_call_original); lua_setfield(L, -2, "call_original");
    lua_pushcfunction(L, l_umf_log);           lua_setfield(L, -2, "log");
    lua_pushcfunction(L, l_umf_resolve);       lua_setfield(L, -2, "resolve");

    /* memory access */
    lua_pushcfunction(L, l_read_i8);    lua_setfield(L, -2, "read_i8");
    lua_pushcfunction(L, l_read_i16);   lua_setfield(L, -2, "read_i16");
    lua_pushcfunction(L, l_read_i32);   lua_setfield(L, -2, "read_i32");
    lua_pushcfunction(L, l_read_u32);   lua_setfield(L, -2, "read_u32");
    lua_pushcfunction(L, l_read_i64);   lua_setfield(L, -2, "read_i64");
    lua_pushcfunction(L, l_read_f32);   lua_setfield(L, -2, "read_float");
    lua_pushcfunction(L, l_read_f64);   lua_setfield(L, -2, "read_double");
    lua_pushcfunction(L, l_read_bytes); lua_setfield(L, -2, "read_bytes");
    lua_pushcfunction(L, l_write_i8);   lua_setfield(L, -2, "write_i8");
    lua_pushcfunction(L, l_write_i16);  lua_setfield(L, -2, "write_i16");
    lua_pushcfunction(L, l_write_i32);  lua_setfield(L, -2, "write_i32");
    lua_pushcfunction(L, l_write_i64);  lua_setfield(L, -2, "write_i64");
    lua_pushcfunction(L, l_write_f32);  lua_setfield(L, -2, "write_float");
    lua_pushcfunction(L, l_write_f64);  lua_setfield(L, -2, "write_double");
    lua_pushcfunction(L, l_write_bytes);lua_setfield(L, -2, "write_bytes");
    lua_pushcfunction(L, l_read_ptr);   lua_setfield(L, -2, "read_ptr");
    lua_pushcfunction(L, l_write_ptr);  lua_setfield(L, -2, "write_ptr");
    lua_pushcfunction(L, l_read_ptr_chain); lua_setfield(L, -2, "read_ptr_chain");
    lua_pushcfunction(L, l_nop);        lua_setfield(L, -2, "nop");
    lua_pushcfunction(L, l_restore);    lua_setfield(L, -2, "restore");
    lua_pushcfunction(L, l_module_base);lua_setfield(L, -2, "module_base");
    lua_pushcfunction(L, l_aob);        lua_setfield(L, -2, "aob");

    /* code caves / assembling / detours */
    lua_pushcfunction(L, l_alloc);      lua_setfield(L, -2, "alloc");
    lua_pushcfunction(L, l_free);       lua_setfield(L, -2, "free");
    lua_pushcfunction(L, l_assemble);   lua_setfield(L, -2, "assemble");
    lua_pushcfunction(L, l_detour);     lua_setfield(L, -2, "detour");
    lua_pushcfunction(L, l_protect);    lua_setfield(L, -2, "protect");

    /* value scanning with a cancellable handle */
    lua_pushcfunction(L, l_scan);         lua_setfield(L, -2, "scan");
    lua_pushcfunction(L, l_scan_next);    lua_setfield(L, -2, "scan_next");
    lua_pushcfunction(L, l_scan_count);   lua_setfield(L, -2, "scan_count");
    lua_pushcfunction(L, l_scan_value);   lua_setfield(L, -2, "scan_value");
    lua_pushcfunction(L, l_scan_addr);    lua_setfield(L, -2, "scan_addr");
    lua_pushcfunction(L, l_scan_results); lua_setfield(L, -2, "scan_results");
    lua_pushcfunction(L, l_scan_cancel);  lua_setfield(L, -2, "scan_cancel");
    lua_pushcfunction(L, l_scan_free);    lua_setfield(L, -2, "scan_free");

    /* per-frame callbacks (ticked by the host's Present hook) */
    lua_pushcfunction(L, l_on_frame);     lua_setfield(L, -2, "on_frame");
    lua_pushcfunction(L, l_off_frame);    lua_setfield(L, -2, "off_frame");

    /* experimental clock scaling (Phase D spike) */
    lua_pushcfunction(L, l_speed);        lua_setfield(L, -2, "speed");
    lua_pushcfunction(L, l_speed_off);    lua_setfield(L, -2, "speed_off");

    /* live trainer parameters & captured pointers (ADR-054) */
    lua_pushcfunction(L, l_param_get);    lua_setfield(L, -2, "param");
    lua_pushcfunction(L, l_param_set);    lua_setfield(L, -2, "set_param");
    lua_pushcfunction(L, l_capture_ptr);  lua_setfield(L, -2, "capture_ptr");
    lua_pushcfunction(L, l_get_ptr);      lua_setfield(L, -2, "get_ptr");

    /* metatable with a finalizer so a dropped handle frees its session */
    luaL_newmetatable(L, "umf.scan");
    lua_pushcfunction(L, l_scan_gc); lua_setfield(L, -2, "__gc");
    lua_pushvalue(L, -1);            lua_setfield(L, -2, "__index");
    lua_pop(L, 1);

    lua_setglobal(L, "umf");

    UMF_INFO("Lua 'umf' API installed");
}

/* Last error raised by umf_lua_run_string on this thread, for callers that want
 * to report it (evalLua returns it to Studio instead of only logging it). */
static __declspec(thread) char t_lua_error[512];

const char* umf_lua_last_error(void) { return t_lua_error; }

bool umf_lua_run_string(lua_State* L, const char* chunk) {
    /* Serialize every entry point that runs Lua against game-thread callbacks.
     * Without this, a REPL/reload chunk could interleave with a hook dispatcher
     * on the same state and corrupt the shared Lua stack. The dispatcher,
     * frame_tick and this function all hold the lock, so a background callback
     * can never run while a chunk executes. */
    umf_lua_exec_lock();
    t_lua_error[0] = '\0';

    bool ok = false;
    if (luaL_loadstring(L, chunk) != LUA_OK) {
        const char* e = lua_tostring(L, -1);
        snprintf(t_lua_error, sizeof(t_lua_error), "%s", e ? e : "load error");
        UMF_ERROR("Lua load error: %s", t_lua_error);
        lua_pop(L, 1);
    } else if (umf_lua_sandboxed_pcall(L, 0, 0, 0) != LUA_OK) {
        const char* e = lua_tostring(L, -1);
        snprintf(t_lua_error, sizeof(t_lua_error), "%s", e ? e : "runtime error");
        UMF_ERROR("Lua runtime error: %s", t_lua_error);
        lua_pop(L, 1);
    } else {
        ok = true;
    }

    umf_lua_exec_unlock();
    return ok;
}

int umf_lua_armed_count(char* detail_buf, size_t detail_size) {
    int lua_hooks = 0, speed = 0, nops = 0, raw_patches = 0;
    umf_lua_exec_lock();
    for (int i = 0; i < UMF_MAX_LUA_HOOKS; i++) {
        if (lh_active(&g_lua_hooks[i]) || g_lua_hooks[i].target != NULL) lua_hooks++;
    }
    if (InterlockedCompareExchange(&g_speed_enabled, 0, 0) != 0 ||
        g_speed_qpc_target || g_speed_gc64_target || g_speed_gc_target) {
        speed = 1;
    }
    for (int i = 0; i < UMF_NOP_UNDO_MAX; i++) {
        if (g_nop_undo[i].used) nops++;
    }
    for (int i = 0; i < UMF_LUA_PATCH_LEDGER_MAX; i++) {
        if (g_raw_patch_ledger[i].used) raw_patches++;
    }
    umf_lua_exec_unlock();
    int total = lua_hooks + speed + nops + raw_patches;
    if (detail_buf && detail_size > 0) {
        if (total == 0) detail_buf[0] = '\0';
        else snprintf(detail_buf, detail_size,
                      "%d Lua hook(s), %d speedhack, %d umf.nop, %d raw detour/protect",
                      lua_hooks, speed, nops, raw_patches);
    }
    return total;
}

void umf_lua_shutdown(void) {
    umf_lua_exec_lock();
    for (int i = 0; i < UMF_MAX_FRAME_CALLBACKS; i++) {
        if (g_frame_cbs[i].used && g_eval_L) {
            luaL_unref(g_eval_L, LUA_REGISTRYINDEX, g_frame_cbs[i].ref);
        }
        g_frame_cbs[i].used = false;
        g_frame_cbs[i].ref = LUA_NOREF;
    }
    InterlockedExchange(&g_frame_count, 0);
    if (g_eval_L) {
        lua_State* L = g_eval_L;
        g_eval_L = NULL;
        umf_lua_destroy_sandbox(L);
    }
    memset(g_nop_undo, 0, sizeof(g_nop_undo));
    g_nop_undo_next = 0;
    memset(g_raw_patch_ledger, 0, sizeof(g_raw_patch_ledger));
    g_raw_patch_next = 0;
    umf_lua_exec_unlock();
    UMF_INFO("Lua sandbox shut down cleanly");
}
