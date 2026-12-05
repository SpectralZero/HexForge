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
 * Scope: integer register arguments only (up to 4). Stack arguments and
 * floating-point arguments are not forwarded — documented limitation.
 * A single Lua state is assumed (not reentrant across threads).
 */

#include "umf/umf.h"
#include "umf/umf_asm.h"

#include <lua.h>
#include <lualib.h>
#include <lauxlib.h>
#include <string.h>

#define UMF_MAX_LUA_HOOKS 32

typedef struct {
    int          id;
    lua_State*   L;
    void*        original;     /* trampoline (call original)       */
    void*        target;       /* hooked address                   */
    uint8_t*     stub;         /* dispatch stub code               */
    UmfTrampolineSlot* stub_slot;
    bool         active;
    int          mode;         /* 0 = detour (run callback then original), 1 = force return */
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
static int       g_lua_hook_count = 0;
static SRWLOCK   g_lua_lock = SRWLOCK_INIT;
static __declspec(thread) int t_current_hook = -1;

/* Per-frame callbacks registered by Lua `umf.on_frame(fn)`. Only the persistent
 * eval sandbox may register one, so a mod state that is later destroyed can
 * never be ticked. Registration and ticking both happen under the exec lock. */
#define UMF_MAX_FRAME_CALLBACKS 8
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

/* ── C dispatcher invoked by the generated stub ──
 * `args` points at the stub's 8-qword block: [0..3] = RCX/RDX/R8/R9,
 * [4..7] = low 64 bits of XMM0..XMM3. */
static uint64_t lua_dispatch(uint64_t* args, uint64_t id) {
    if (id >= (uint64_t)UMF_MAX_LUA_HOOKS) return 0;
    LuaHook* h = &g_lua_hooks[id];
    if (!h->active || !h->L) return 0;

    /* Record the call for the Hook Inspector before running the callback, so a
     * callback that errors still leaves evidence of the arguments it saw. */
    InterlockedIncrement(&h->hitCount);
    InterlockedExchange64(&h->lastTickMsc, (LONG64)GetTickCount64());
    for (int i = 0; i < 4; ++i) {
        InterlockedExchange64(&h->lastArgs[i], (LONG64)args[i]);
        InterlockedExchange64(&h->lastXmm[i], (LONG64)args[4 + i]);
    }

    umf_lua_exec_lock();   // serialize with interactive eval / other hooks
    lua_State* L = h->L;
    push_hooks_table(L);
    lua_rawgeti(L, -1, (lua_Integer)id + 1);
    lua_remove(L, -2);
    if (!lua_isfunction(L, -1)) { lua_pop(L, 1); umf_lua_exec_unlock(); return 0; }

    for (int i = 0; i < 4; i++)
        lua_pushinteger(L, (lua_Integer)args[i]);

    int prev = t_current_hook;
    t_current_hook = (int)id;
    int rc = umf_lua_sandboxed_pcall(L, 4, 1, 0);
    t_current_hook = prev;

    if (rc != LUA_OK) {
        const char* err = lua_tostring(L, -1);
        UMF_ERROR("Lua hook %llu error: %s", (unsigned long long)id,
                  err ? err : "?");
        lua_pop(L, 1);
        umf_lua_exec_unlock();
        return 0;
    }

    uint64_t result = (uint64_t)lua_tointeger(L, -1);
    InterlockedExchange64(&h->lastResult, (LONG64)result);
    lua_pop(L, 1);
    umf_lua_exec_unlock();
    return result;
}

/* Snapshot of a hook's observed calls, for the Studio Hook Inspector. */
bool umf_lua_hook_inspect(int id, UmfLuaHookHit* out) {
    if (!out || id < 0 || id >= UMF_MAX_LUA_HOOKS) return false;
    LuaHook* h = &g_lua_hooks[id];
    if (!h->active) return false;
    out->id = id;
    out->target = (uintptr_t)h->target;
    out->hitCount = (long long)InterlockedCompareExchange(&h->hitCount, 0, 0);
    out->lastTickMsc = InterlockedCompareExchange64(&h->lastTickMsc, 0, 0);
    out->lastResult = InterlockedCompareExchange64(&h->lastResult, 0, 0);
    for (int i = 0; i < 4; ++i)
        out->lastArgs[i] = InterlockedCompareExchange64(&h->lastArgs[i], 0, 0);
    for (int i = 0; i < 4; ++i)
        out->lastXmm[i] = InterlockedCompareExchange64(&h->lastXmm[i], 0, 0);
    return true;
}

int umf_lua_hook_active_count(void) { return g_lua_hook_count; }

/* ── Generate the x64 dispatch stub ──
 *
 * Saves the four integer argument registers and the low 64 bits of XMM0..XMM3 so
 * the callback can be observed and the original can be replayed with its float
 * arguments intact.
 *
 * mode 0 (detour, the safe default): run the callback, restore the integer AND
 *   XMM argument registers, then jmp to the trampoline so the original prologue
 *   runs. Valid at ANY address, including a mid-function instruction.
 * mode 1 (force return): run the callback and ret its value, skipping the
 *   original. Valid only at a function entry, where a return address is on the
 *   stack; at a mid-function instruction the `ret` pops a non-return address and
 *   crashes the target (the reported Quick Hook crash).
 *
 * Stack: sub rsp,0x68 keeps 16-byte alignment (0x68+8 return == 0 mod 16) and
 * gives 0x20 shadow + 4 qword int args (0x20..0x3F) + 4 qword XMM (0x40..0x5F). */
static size_t write_stub(uint8_t* p, uint64_t id, void* dispatch, int mode,
                         void** originalCell) {
    size_t o = 0;
    /* sub rsp, 0x68 */
    p[o++] = 0x48; p[o++] = 0x83; p[o++] = 0xEC; p[o++] = 0x68;
    /* save integer args */
    p[o++] = 0x48; p[o++] = 0x89; p[o++] = 0x4C; p[o++] = 0x24; p[o++] = 0x20; /* rcx */
    p[o++] = 0x48; p[o++] = 0x89; p[o++] = 0x54; p[o++] = 0x24; p[o++] = 0x28; /* rdx */
    p[o++] = 0x4C; p[o++] = 0x89; p[o++] = 0x44; p[o++] = 0x24; p[o++] = 0x30; /* r8  */
    p[o++] = 0x4C; p[o++] = 0x89; p[o++] = 0x4C; p[o++] = 0x24; p[o++] = 0x38; /* r9  */
    /* save XMM0..3 low 64 bits (movq) */
    p[o++] = 0x66; p[o++] = 0x0F; p[o++] = 0xD6; p[o++] = 0x44; p[o++] = 0x24; p[o++] = 0x40; /* xmm0 */
    p[o++] = 0x66; p[o++] = 0x0F; p[o++] = 0xD6; p[o++] = 0x4C; p[o++] = 0x24; p[o++] = 0x48; /* xmm1 */
    p[o++] = 0x66; p[o++] = 0x0F; p[o++] = 0xD6; p[o++] = 0x54; p[o++] = 0x24; p[o++] = 0x50; /* xmm2 */
    p[o++] = 0x66; p[o++] = 0x0F; p[o++] = 0xD6; p[o++] = 0x5C; p[o++] = 0x24; p[o++] = 0x58; /* xmm3 */
    /* lea rcx, [rsp+0x20]  (args block: 4 int + 4 xmm) */
    p[o++] = 0x48; p[o++] = 0x8D; p[o++] = 0x4C; p[o++] = 0x24; p[o++] = 0x20;
    /* mov rdx, imm64 id */
    p[o++] = 0x48; p[o++] = 0xBA; memcpy(p + o, &id, 8); o += 8;
    /* mov rax, imm64 dispatch */
    uint64_t d = (uint64_t)(uintptr_t)dispatch;
    p[o++] = 0x48; p[o++] = 0xB8; memcpy(p + o, &d, 8); o += 8;
    /* call rax */
    p[o++] = 0xFF; p[o++] = 0xD0;

    if (mode == 1) {
        p[o++] = 0x48; p[o++] = 0x83; p[o++] = 0xC4; p[o++] = 0x68;  /* add rsp,0x68 */
        p[o++] = 0xC3;                                                /* ret */
        return o;
    }

    /* detour: restore integer args, then XMM0..3, drop our frame, jmp original. */
    p[o++] = 0x48; p[o++] = 0x8B; p[o++] = 0x4C; p[o++] = 0x24; p[o++] = 0x20; /* rcx */
    p[o++] = 0x48; p[o++] = 0x8B; p[o++] = 0x54; p[o++] = 0x24; p[o++] = 0x28; /* rdx */
    p[o++] = 0x4C; p[o++] = 0x8B; p[o++] = 0x44; p[o++] = 0x24; p[o++] = 0x30; /* r8  */
    p[o++] = 0x4C; p[o++] = 0x8B; p[o++] = 0x4C; p[o++] = 0x24; p[o++] = 0x38; /* r9  */
    p[o++] = 0x66; p[o++] = 0x0F; p[o++] = 0x6E; p[o++] = 0x44; p[o++] = 0x24; p[o++] = 0x40; /* xmm0 */
    p[o++] = 0x66; p[o++] = 0x0F; p[o++] = 0x6E; p[o++] = 0x4C; p[o++] = 0x24; p[o++] = 0x48; /* xmm1 */
    p[o++] = 0x66; p[o++] = 0x0F; p[o++] = 0x6E; p[o++] = 0x54; p[o++] = 0x24; p[o++] = 0x50; /* xmm2 */
    p[o++] = 0x66; p[o++] = 0x0F; p[o++] = 0x6E; p[o++] = 0x5C; p[o++] = 0x24; p[o++] = 0x58; /* xmm3 */
    /* add rsp, 0x68 */
    p[o++] = 0x48; p[o++] = 0x83; p[o++] = 0xC4; p[o++] = 0x68;
    /* mov rax, imm64 originalCell ; jmp [rax] */
    uint64_t cell = (uint64_t)(uintptr_t)originalCell;
    p[o++] = 0x48; p[o++] = 0xB8; memcpy(p + o, &cell, 8); o += 8;
    p[o++] = 0xFF; p[o++] = 0x20;    /* jmp qword ptr [rax] */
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
    bool allowAny = false;   /* bypass the entry heuristic for force return */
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
    }

    /* Force return `ret`s out of the target. That is only correct at a function
     * entry; at a mid-function instruction it pops a non-return address and
     * crashes. Refuse it there unless the operator explicitly allowed any site,
     * rather than silently corrupting the target (the reported Quick Hook crash). */
    if (mode == 1 && !allowAny && !looks_like_entry(target)) {
        return luaL_error(L, "umf.hook: force-return at %p does not look like a function "
                              "entry; that would corrupt the stack. Use the default detour "
                              "mode, or pass {allow_any=true} if you are certain", target);
    }

    AcquireSRWLockExclusive(&g_lua_lock);
    if (g_lua_hook_count >= UMF_MAX_LUA_HOOKS) {
        ReleaseSRWLockExclusive(&g_lua_lock);
        return luaL_error(L, "too many Lua hooks");
    }
    int id = g_lua_hook_count++;
    LuaHook* h = &g_lua_hooks[id];
    memset(h, 0, sizeof(*h));
    h->id = id; h->L = L; h->target = target; h->mode = mode;
    h->active = true;
    ReleaseSRWLockExclusive(&g_lua_lock);

    /* Persist the callback in the registry anchor table, keyed by id. */
    push_hooks_table(L);
    lua_pushvalue(L, 2);
    lua_rawseti(L, -2, (lua_Integer)id + 1);
    lua_pop(L, 1);

    /* Allocate + build the dispatch stub. The detour stub reads h->original at
     * call time, so it is valid before the trampoline address is known. */
    h->stub_slot = umf_trampoline_pool_allocate_near(
        &g_trampoline_pool, target, UMF_TRAMPOLINE_SLOT_SIZE);
    if (!h->stub_slot) return luaL_error(L, "umf.hook: no trampoline slot");

    h->stub = h->stub_slot->code;
    size_t stubLen = write_stub(h->stub, (uint64_t)id, (void*)&lua_dispatch, mode,
                                (void**)&h->original);
    h->stub_slot->used_size = stubLen;
    if (!umf_trampoline_finalize(h->stub_slot, stubLen, false))
        return luaL_error(L, "umf.hook: finalize stub failed");

    if (!umf_register_hook_addr(target, "lua_hook", (void*)h->stub,
                                priority, mod, (void**)&h->original)) {
        umf_trampoline_pool_release(&g_trampoline_pool, h->stub_slot);
        h->stub_slot = NULL;
        return luaL_error(L, "umf.hook: register failed");
    }
    umf_apply_pending_batch();

    lua_pushinteger(L, id);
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
    if (off >= 0) {
        const uint64_t add = (uint64_t)off;
        if (add > UINTPTR_MAX - addr) return false;
        *out = addr + (uintptr_t)add;
    } else {
        const uint64_t mag = (uint64_t)0 - (uint64_t)(int64_t)off;
        if (mag > addr) return false;
        *out = addr - (uintptr_t)mag;
    }
    return true;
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
    if (slot < 0) return luaL_error(L, "umf.on_frame: too many frame callbacks");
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
    t_lua_error[0] = '\0';
    if (luaL_loadstring(L, chunk) != LUA_OK) {
        const char* e = lua_tostring(L, -1);
        snprintf(t_lua_error, sizeof(t_lua_error), "%s", e ? e : "load error");
        UMF_ERROR("Lua load error: %s", t_lua_error);
        lua_pop(L, 1);
        return false;
    }
    if (umf_lua_sandboxed_pcall(L, 0, 0, 0) != LUA_OK) {
        const char* e = lua_tostring(L, -1);
        snprintf(t_lua_error, sizeof(t_lua_error), "%s", e ? e : "runtime error");
        UMF_ERROR("Lua runtime error: %s", t_lua_error);
        lua_pop(L, 1);
        return false;
    }
    return true;
}
