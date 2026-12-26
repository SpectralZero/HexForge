/*
 * UMF — UniversalModFramework
 * Master header — include this one file from all UMF sources.
 *
 * This header defines all public types, constants, and function
 * declarations used across the framework. Implementation files
 * include this and nothing else from include/umf/.
 */

#ifndef UMF_H
#define UMF_H

#ifdef __cplusplus
extern "C" {
#endif

/* ────────────────────────────────────────────────────────────────
 * Platform headers (always included, always lean)
 * ──────────────────────────────────────────────────────────────── */
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdlib.h>   /* malloc/calloc/realloc/free — MUST be declared, else
                       * implicit-int return truncates pointers on x64 */
#include <string.h>   /* memcpy/memset/strcmp/strchr/strncpy */

/* ────────────────────────────────────────────────────────────────
 * DLL export/import
 * ──────────────────────────────────────────────────────────────── */
#ifdef UMF_EXPORTS
#define UMF_API __declspec(dllexport)
#else
#define UMF_API __declspec(dllimport)
#endif

/* ────────────────────────────────────────────────────────────────
 * Version
 * ──────────────────────────────────────────────────────────────── */
#define UMF_VERSION_MAJOR   0
#define UMF_VERSION_MINOR   1
#define UMF_VERSION_PATCH   0
#define UMF_VERSION_STRING  "0.1.0"

/* ────────────────────────────────────────────────────────────────
 * Limits
 * ──────────────────────────────────────────────────────────────── */
#define UMF_MAX_BATCH            64
#define UMF_MAX_HOOK_TARGETS     1024   /* Will be replaced with dynamic linked list */
#define UMF_MAX_NAME_LEN         256
#define UMF_MAX_REENTRANCY_DEPTH 64
#define UMF_MAX_PROLOGUE_INSNS   16     /* Max instructions relocated into a trampoline */

/* ────────────────────────────────────────────────────────────────
 * Trampoline Pool Constants
 *
 * Tier-1 #3 fix: each slot occupies its own 4 KiB page. VirtualProtect
 * is page-granular, so packing many slots per page meant one slot's
 * RW→RX (finalize) or →NOACCESS (GC) silently changed the protection of
 * every sibling slot on that page. Giving each slot a full page makes
 * every protection transition affect exactly one trampoline.
 * ──────────────────────────────────────────────────────────────── */
#define UMF_TRAMPOLINE_SEARCH_RANGE  (1024ULL * 1024 * 1024)  /* ±1GB */
#define UMF_TRAMPOLINE_BLOCK_SIZE    (64 * 1024)               /* 64KB alloc granularity */
#define UMF_TRAMPOLINE_SLOT_SIZE     4096                      /* One page per slot      */
#define UMF_SLOTS_PER_BLOCK \
    (UMF_TRAMPOLINE_BLOCK_SIZE / UMF_TRAMPOLINE_SLOT_SIZE)     /* = 16 slots / block     */

/* ════════════════════════════════════════════════════════════════
 * §LOG — Logging
 * ════════════════════════════════════════════════════════════════ */

typedef enum {
    UMF_LOG_TRACE = 0,
    UMF_LOG_DEBUG = 1,
    UMF_LOG_INFO  = 2,
    UMF_LOG_WARN  = 3,
    UMF_LOG_ERROR = 4,
    UMF_LOG_FATAL = 5,
} UmfLogLevel;

UMF_API void  umf_log_init(const wchar_t* log_dir);
UMF_API void  umf_log_shutdown(void);
UMF_API void  umf_log_set_level(UmfLogLevel level);
UMF_API void  umf_log_write(UmfLogLevel level, const char* file, int line,
                             const char* fmt, ...);

#define UMF_LOG(level, fmt, ...) \
    umf_log_write(level, __FILE__, __LINE__, fmt, ##__VA_ARGS__)

#define UMF_TRACE(fmt, ...) UMF_LOG(UMF_LOG_TRACE, fmt, ##__VA_ARGS__)
#define UMF_DEBUG(fmt, ...) UMF_LOG(UMF_LOG_DEBUG, fmt, ##__VA_ARGS__)
#define UMF_INFO(fmt, ...)  UMF_LOG(UMF_LOG_INFO,  fmt, ##__VA_ARGS__)
#define UMF_WARN(fmt, ...)  UMF_LOG(UMF_LOG_WARN,  fmt, ##__VA_ARGS__)
#define UMF_ERROR(fmt, ...) UMF_LOG(UMF_LOG_ERROR, fmt, ##__VA_ARGS__)
#define UMF_FATAL(fmt, ...) UMF_LOG(UMF_LOG_FATAL, fmt, ##__VA_ARGS__)

/* Size-based rotation. When the active log grows past `max_bytes`, it is
 * renamed umf.log.1 (shifting .1->.2 … up to `max_backups`) and a fresh log is
 * opened. `max_bytes == 0` disables rotation — the default. */
UMF_API void umf_log_set_rotation(size_t max_bytes, int max_backups);

/* Select the on-disk format: JSON Lines (one JSON object per line) when
 * enabled, or the human-readable text format (the default) when not. */
UMF_API void umf_log_set_json(bool enabled);

/* Serialise one record as a JSON object (no trailing newline) into `out`.
 * Deterministic and allocation-free (used by the file logger and tests);
 * returns the length written, snprintf-style. */
UMF_API int  umf_log_format_json(char* out, size_t outlen,
                                 int level, const char* file, int line,
                                 unsigned long tid, double elapsed_ms,
                                 const char* msg);

/* ════════════════════════════════════════════════════════════════
 * §PLATFORM — Platform queries
 * ════════════════════════════════════════════════════════════════ */

typedef struct {
    DWORD major;
    DWORD minor;
    DWORD build;
} UmfWindowsVersion;

UMF_API bool umf_get_windows_version(UmfWindowsVersion* out);
UMF_API bool umf_check_minimum_version(void);    /* Win10 1709+ (16299) */
UMF_API bool umf_check_anticheat(void);           /* Returns true if AC detected */

/* ════════════════════════════════════════════════════════════════
 * §MITIGATIONS — Security mitigation detection
 * ════════════════════════════════════════════════════════════════ */

typedef struct {
    bool acg_enforced;       /* Arbitrary Code Guard (ProhibitDynamicCode)  */
    bool acg_audit_only;     /* ACG in audit mode (logs, does not enforce)  */
    bool hvci_active;        /* Hypervisor Code Integrity                   */
    bool cfg_enforced;       /* Control Flow Guard                          */
    bool cet_shadow_stack;   /* CET Shadow Stack                            */
    bool cet_ibt;            /* CET Indirect Branch Tracking (ENDBR64)      */
    bool xfg_present;        /* eXtended Flow Guard in target binary        */
} UmfMitigationStatus;

UMF_API void umf_detect_all_mitigations(UmfMitigationStatus* out);
UMF_API bool umf_can_write_code_page(const UmfMitigationStatus* m);

/* Strategy viability mask based on active mitigations */
typedef enum {
    UMF_STRAT_INLINE      = 0x01,
    UMF_STRAT_GAP         = 0x02,
    UMF_STRAT_VTABLE      = 0x04,
    UMF_STRAT_IAT         = 0x08,
    UMF_STRAT_EAT         = 0x10,
    UMF_STRAT_HARDWARE_BP = 0x20,
} UmfHookStrategyFlag;

typedef uint32_t UmfHookStrategyMask;

UMF_API UmfHookStrategyMask umf_viable_strategies(const UmfMitigationStatus* m);

/* CET helpers */
UMF_API bool umf_is_endbr64(const uint8_t* code);
UMF_API bool umf_pe_has_cet_compat(HMODULE module);

/* ════════════════════════════════════════════════════════════════
 * §ARCH — Architecture detection + per-arch strategy capability
 *
 * Portability groundwork. Reports the architecture this runtime was built for,
 * the architecture of any PE image, and whether the process is running
 * emulated (x86/x64 on ARM64). umf_arch_supported_strategies() states which
 * hook strategies the *current engine* can implement per architecture: the
 * full set on x64, and data-only strategies (IAT/EAT/VTABLE) elsewhere until
 * the inline relocator, trampoline/unwind, and HWBP paths are ported. This
 * lets strategy selection and the Studio reason about non-x64 targets without
 * touching the (x64) hook engine.
 * ════════════════════════════════════════════════════════════════ */

typedef enum {
    UMF_ARCH_UNKNOWN = 0,
    UMF_ARCH_X86,
    UMF_ARCH_X64,
    UMF_ARCH_ARM,
    UMF_ARCH_ARM64,
} UmfArch;

/* Architecture this runtime was compiled for. */
UMF_API UmfArch     umf_arch_current(void);

/* Architecture of a loaded PE module (IMAGE_FILE_HEADER.Machine). */
UMF_API UmfArch     umf_arch_of_module(HMODULE module);

/* Stable, non-NULL name ("x64", "x86", "arm64", "arm", "unknown"). */
UMF_API const char* umf_arch_name(UmfArch a);

/* True when the process runs under emulation (e.g. x64 on an ARM64 host). */
UMF_API bool        umf_arch_is_emulated(void);

/* Hook strategies the current engine can implement on `a` (a bitmask of
 * UmfHookStrategyFlag). Full on x64; data-only (IAT/EAT/VTABLE) elsewhere. */
UMF_API UmfHookStrategyMask umf_arch_supported_strategies(UmfArch a);

/* ════════════════════════════════════════════════════════════════
 * §TRAMPOLINE — Trampoline pool (Bug I fix: linked-list blocks)
 * ════════════════════════════════════════════════════════════════ */

typedef enum {
    UMF_SLOT_FREE,
    UMF_SLOT_ACTIVE,
    UMF_SLOT_PENDING_FREE,
    UMF_SLOT_ZOMBIE,
    UMF_SLOT_QUARANTINED,
} UmfSlotState;

/* Forward declaration — block owns slots, slot points back to block */
typedef struct UmfTrampolineBlock UmfTrampolineBlock;

typedef struct {
    uint8_t*              code;             /* Pointer into block's mapped page */
    size_t                used_size;        /* Bytes of trampoline code written */
    UmfSlotState          state;
    uint64_t              last_used_tick;   /* For GC timing                   */
    int                   gc_retry_count;
    bool                  logged_quarantine;
    RUNTIME_FUNCTION*     rt_entry;         /* For RtlDeleteFunctionTable      */
    UmfTrampolineBlock*   owner_block;      /* Back-pointer (Bug I fix)        */
} UmfTrampolineSlot;

struct UmfTrampolineBlock {
    void*                   base_address;   /* VirtualAlloc'd, page-aligned    */
    UmfTrampolineSlot       slots[UMF_SLOTS_PER_BLOCK];
    size_t                  total_slots;
    struct UmfTrampolineBlock* next;        /* Linked list (Bug I fix)         */
};

typedef struct {
    UmfTrampolineBlock*  head;           /* Linked list head                  */
    size_t               block_count;
    SRWLOCK              lock;
} UmfTrampolinePool;

UMF_API void              umf_trampoline_pool_init(UmfTrampolinePool* pool);
UMF_API void              umf_trampoline_pool_destroy(UmfTrampolinePool* pool);
UMF_API bool              umf_trampoline_pool_has_live_slots(const UmfTrampolinePool* pool);
UMF_API UmfTrampolineSlot* umf_trampoline_pool_allocate_near(
                               UmfTrampolinePool* pool,
                               void* target, size_t size_hint);
UMF_API void              umf_trampoline_pool_release(
                               UmfTrampolinePool* pool,
                               UmfTrampolineSlot* slot);
UMF_API bool              umf_trampoline_finalize(
                               UmfTrampolineSlot* slot,
                               size_t used_size,
                               bool cfg_active);
UMF_API void              umf_trampoline_gc(UmfTrampolinePool* pool);

/* ════════════════════════════════════════════════════════════════
 * §BUILDER — Instruction relocator (Zydis-backed)
 *
 * Steals the first instructions of a target function, relocates any
 * position-dependent instructions (RIP-relative memory operands and
 * relative branches/calls), appends a jump back to the continuation,
 * and records a src→dst instruction-boundary map so threads caught
 * mid-prologue during installation can have their RIP relocated.
 * ════════════════════════════════════════════════════════════════ */

typedef struct {
    uint8_t src_off[UMF_MAX_PROLOGUE_INSNS];  /* Offset of insn start in target */
    uint8_t dst_off[UMF_MAX_PROLOGUE_INSNS];  /* Matching offset in trampoline  */
    int     count;
} UmfRelocMap;

/* Returns the summed length of whole instructions covering at least
 * `min_bytes`, or 0 if decoding fails. */
UMF_API size_t umf_disassemble_prologue_length(const uint8_t* code,
                                                size_t min_bytes);

/* Builds the trampoline body into slot->code. `min_steal` is the number
 * of target bytes the inline patch will overwrite (5 or 14). On success
 * sets slot->used_size, writes the actual stolen byte count to *out_steal,
 * and (optionally) fills *out_map. Returns false if the prologue contains
 * an instruction that cannot be safely relocated or exceeds slot capacity. */
UMF_API bool   umf_build_trampoline_code(void* target,
                                         UmfTrampolineSlot* slot,
                                         size_t min_steal,
                                         size_t* out_steal,
                                         UmfRelocMap* out_map);

/* ════════════════════════════════════════════════════════════════
 * §UNWIND — Exception handling for trampolines (RtlAddFunctionTable)
 * ════════════════════════════════════════════════════════════════ */

UMF_API RUNTIME_FUNCTION* umf_register_unwind_info(void* trampoline,
                                                    size_t code_size);
UMF_API void              umf_unregister_unwind_info(RUNTIME_FUNCTION* rf);

/* ════════════════════════════════════════════════════════════════
 * §FREEZER — Thread freeze/resume
 * ════════════════════════════════════════════════════════════════ */

#define UMF_MAX_THREADS 4096

typedef struct {
    DWORD  thread_ids[UMF_MAX_THREADS];
    HANDLE thread_handles[UMF_MAX_THREADS];
    int    count;
    DWORD  owner_thread_id;   /* Thread that called freeze (excluded) */

    /* Freeze accounting. A freeze is only safe for code patching when every
     * OTHER live thread is suspended. A thread that exited while we were
     * enumerating is benign (it cannot execute anything); a live thread we
     * could not suspend is fatal, because it may run through bytes we are
     * about to overwrite. `truncated` means the snapshot exceeded capacity and
     * some live thread was never even attempted. */
    int    failed;            /* live threads that could not be frozen        */
    bool   truncated;         /* thread list exceeded UMF_MAX_THREADS         */
} UmfThreadFreezer;

/* Freeze every OTHER live thread in this process.
 *
 * Returns true only when the freeze is complete: every live thread that could
 * still execute code is suspended. Returns false if a live thread could not be
 * suspended or the thread list overflowed capacity; on false the caller MUST
 * NOT patch code, and must still call umf_resume_all_threads to release the
 * increments that were taken (the structure records exactly those).
 *
 * A thread that exits mid-enumeration is not a failure: it can no longer run.
 * The distinction is verified with the thread exit code, not assumed. */
UMF_API bool umf_freeze_all_threads(UmfThreadFreezer* freezer);
UMF_API void umf_resume_all_threads(UmfThreadFreezer* freezer);
UMF_API bool umf_any_thread_in_range(const UmfThreadFreezer* freezer,
                                      uintptr_t range_start,
                                      uintptr_t range_end);

/* ════════════════════════════════════════════════════════════════
 * §HOOKS — Hook registry and batch system
 * ════════════════════════════════════════════════════════════════ */

typedef enum {
    UMF_HOOK_INLINE = 0,
    UMF_HOOK_IAT,
    UMF_HOOK_VTABLE,
    UMF_HOOK_GAP,
    UMF_HOOK_EAT,
    UMF_HOOK_HARDWARE_BP,
} UmfHookStrategy;

/* Forward declarations */
typedef struct UmfHookEntry  UmfHookEntry;
typedef struct UmfHookTarget UmfHookTarget;
typedef struct UmfMod        UmfMod;

/* Mod kind + capability flags (see §MOD) */
typedef enum {
    UMF_MOD_NATIVE = 0,   /* a DLL exporting umf_mod_init/umf_mod_shutdown */
    UMF_MOD_LUA,          /* a sandboxed Lua script                       */
} UmfModType;

typedef enum {
    UMF_CAP_HOOK       = 0x01,   /* may install hooks            */
    UMF_CAP_READ_MEM   = 0x02,   /* may read target memory       */
    UMF_CAP_WRITE_MEM  = 0x04,   /* may write target memory      */
    UMF_CAP_OVERLAY    = 0x08,   /* may draw an overlay          */
    UMF_CAP_FILE_IO    = 0x10,   /* may touch the filesystem     */
} UmfCapability;

/* What a mod is *for*. Purely descriptive metadata: it drives presentation
 * and filtering in the manager/Studio and never gates behaviour — only
 * capabilities do that. Absent or unrecognised values stay UNSPECIFIED. */
typedef enum {
    UMF_MOD_CATEGORY_UNSPECIFIED = 0,
    UMF_MOD_CATEGORY_GAME,        /* gameplay mod / trainer            */
    UMF_MOD_CATEGORY_APP,         /* general application tweak         */
    UMF_MOD_CATEGORY_RESEARCH,    /* reverse-engineering / analysis    */
    UMF_MOD_CATEGORY_EDUCATION,   /* teaching / demo material          */
} UmfModCategory;

/* Who a mod is aimed at — advisory only, same as category. */
typedef enum {
    UMF_MOD_AUDIENCE_UNSPECIFIED = 0,
    UMF_MOD_AUDIENCE_BEGINNER,
    UMF_MOD_AUDIENCE_EXPERT,
} UmfModAudience;

struct UmfHookEntry {
    void*             hook_func;        /* User's hook function            */
    void*             original_func;    /* Trampoline or next hook in chain */
    int               priority;         /* Higher = earlier in chain       */
    UmfMod*           owner_mod;
    char              debug_name[128];
    bool              skip_original;
    bool              call_original_requested;
    void**            user_original_slot; /* Mod's "call original" pointer  */
    void**            relay_cell;       /* inline slot the detour stub jumps through;
                                         * prepare_hook writes the trampoline here before
                                         * the target is patched, so the stub's register-
                                         * free jump is always valid.                     */
    UmfHookEntry*     next;             /* Next in priority chain          */
};

struct UmfHookTarget {
    void*              resolved_address;
    char               canonical_name[UMF_MAX_NAME_LEN];
    UmfHookStrategy    active_strategy;
    UmfHookEntry*      chain_head;
    UmfTrampolineSlot* trampoline;
    RUNTIME_FUNCTION*  rt_entry;
    size_t             original_prologue_size;
    uint8_t*           original_bytes;
    bool               deferred_unhook;
    bool               module_unloaded;  /* owning module was unloaded (dead) */
    UmfRelocMap        reloc_map;        /* src→dst insn map for RIP fixups */
    SRWLOCK            chain_lock;
};

struct UmfMod {
    char           name[128];
    HMODULE        module_handle;
    bool           active;
    UmfModType     type;
    uint32_t       capabilities;   /* bitmask of UmfCapability           */
    void*          lua_state;      /* struct lua_State* for Lua mods      */
    char           version[32];
    int            priority;
    UmfModCategory category;       /* descriptive only — never gates      */
    UmfModAudience audience;
};

/* Registry */
UMF_API void           umf_hook_registry_init(void);
UMF_API UmfHookTarget* umf_hook_registry_find(void* resolved_addr);
UMF_API UmfHookTarget* umf_hook_registry_create(void* resolved_addr,
                                                  const char* dll,
                                                  const char* func);
UMF_API bool           umf_register_hook(const char* dll, const char* func,
                                          void* hook_func, int priority,
                                          UmfMod* mod);
/* Like umf_register_hook, but `original_out` (if non-NULL) is populated
 * with the pointer the hook must call to invoke the original/next hook.
 * The pointer is kept current as the chain is rebuilt. */
UMF_API bool           umf_register_hook_ex(const char* dll, const char* func,
                                            void* hook_func, int priority,
                                            UmfMod* mod, void** original_out);

/* Register a hook directly on a resolved code address (vtable slots,
 * computed addresses, non-exported functions). `name` is cosmetic. */
UMF_API bool           umf_register_hook_addr(void* target_addr,
                                              const char* name,
                                              void* hook_func, int priority,
                                              UmfMod* mod, void** original_out);

/* Like umf_register_hook_addr, plus `relay_cell`: an 8-byte writable slot (in the
 * hook's own stub page) that the inline install fills with the trampoline address
 * BEFORE the target is patched. A detour stub uses it to jump to the original with
 * a register-free `jmp [rip+cell]`, so it preserves every register and flag. */
UMF_API bool           umf_register_hook_addr_relay(void* target_addr,
                                                    const char* name,
                                                    void* hook_func, int priority,
                                                    UmfMod* mod, void** original_out,
                                                    void** relay_cell);

/* Enumerate installed hook targets (for the inspector / IPC). */
typedef struct {
    char  name[UMF_MAX_NAME_LEN];
    void* address;
    int   strategy;     /* UmfHookStrategy */
    int   chain_len;    /* hooks on this target */
    bool  installed;    /* trampoline present */
} UmfHookInfo;
UMF_API int            umf_hook_list(UmfHookInfo* out, int max);

/* Re-wire each chain entry's original_func to the next hook (or the
 * trampoline for the last entry) and refresh mod "call original" slots. */
UMF_API void           umf_rebuild_target_chain(UmfHookTarget* target);

/* Pick the best hook strategy for `addr` given active mitigations. */
UMF_API UmfHookStrategy umf_select_strategy(void* addr,
                                            const UmfMitigationStatus* m);

/* Tear down every hook target whose code lives in [base, base+size).
 * Called by the DLL watchdog when a module is unloaded: releases the
 * trampoline, drops the chain, and repoints mod "call original" pointers
 * to a safe stub so a late call returns 0 instead of faulting. */
UMF_API void           umf_registry_on_module_unload(uintptr_t base,
                                                      uintptr_t size);

/* Batch */
UMF_API void umf_queue_hook_enable(UmfHookTarget* target);
UMF_API void umf_queue_hook_disable(UmfHookTarget* target);
UMF_API bool umf_apply_pending_batch(void);

/* Remove ONE hook entry from a target's chain, matched by the `hook_func`
 * pointer that was registered (for a Lua hook, its dispatch stub). The entry is
 * unlinked and freed; if the chain still has entries the target is re-pointed at
 * the new head, otherwise the target's original bytes are restored. The caller
 * drives timing with umf_apply_pending_batch(). Returns true if an entry was
 * removed. Used by the Lua hot-reload teardown so a reloaded script never leaves
 * a chain entry pointing at a freed stub page. */
UMF_API bool umf_unregister_hook_entry(void* target_addr, void* hook_func);

/* True while the target still has an installed trampoline (dispatches through
 * the hook chain). Read under the registry lock so a caller can tell whether an
 * unhook actually restored the original bytes before reusing/freeing a stub. */
UMF_API bool umf_hook_target_installed(void* target_addr);

/* ── Lua hook inspection (Studio Hook Inspector) ──
 * Each Lua `umf.hook(target, fn)` slot records the arguments and result of its
 * most recent call. These read a snapshot for one slot; the fields are plain
 * integers written by the game thread, so a read never blocks the target. */
#define UMF_MAX_LUA_HOOKS 128

typedef struct {
    int      id;
    uintptr_t target;
    long long hitCount;      /* total calls observed since the hook was made */
    long long lastTickMsc;   /* GetTickCount64() of the last call, 0 if none   */
    long long lastArgs[4];   /* RCX, RDX, R8, R9 as spilled by the dispatch stub */
    long long lastXmm[4];    /* low 64 bits of XMM0..XMM3 at the call            */
    long long lastResult;    /* value the callback returned on the last call   */
    bool     mutate;         /* detour may write the captured argument block   */
    bool     canSkip;        /* skip-original is valid at this site            */
} UmfLuaHookHit;

/* Fills `out` for an active Lua hook slot. Returns false for an inactive slot.
 * Iterate ids 0..UMF_MAX_LUA_HOOKS-1: ids are allocated slots and may become
 * sparse after a hook is released (hot-reload), so the *active* count is not a
 * contiguous id bound. */
UMF_API bool umf_lua_hook_inspect(int id, UmfLuaHookHit* out);
/* Number of currently ACTIVE Lua hook slots (0 after every hook is released). */
UMF_API int  umf_lua_hook_active_count(void);

/* ════════════════════════════════════════════════════════════════
 * §PROFILER — Per-hook call counts + timing
 *
 * An additive, thread-safe sampling registry (it does not touch the hook
 * engine). A hook or mod interns a named slot once, then brackets its work
 * with enter()/exit() — or submits a duration straight to record() — and the
 * registry accumulates call count, total/min/max/avg nanoseconds. Timing uses
 * QueryPerformanceCounter. Disable globally to make enter/exit/record no-ops.
 * ════════════════════════════════════════════════════════════════ */

/* ════════════════════════════════════════════════════════════════
 * §TRACE — Function call tracer (ADR-034)
 *
 * Observation-only detour that records GP registers and XMM0..3 low 64 bits
 * per call into a fixed lock-free ring (16384 hits), plus RAX/XMM0 after the
 * original returns and entry/return QPC ticks. No mutation, no skip, no Lua.
 * Analysis (histograms, timing, correlation, JSON) is bounded and runs on the
 * caller's thread after the trace is stopped or on a snapshot of the ring.
 * ════════════════════════════════════════════════════════════════ */

#define UMF_TRACE_HIT_COUNT 16384

typedef struct {
    uint64_t sequence;
    uint64_t rcx, rdx, r8, r9;
    uint64_t xmm0, xmm1, xmm2, xmm3;
    uint64_t rax;           /* return value */
    uint64_t xmm0_return;   /* XMM0 low 64 after the original returns */
    uint64_t tick;          /* QPC at entry */
    uint64_t end_tick;      /* QPC after return; 0 if not yet/never returned */
} UmfTraceHit;

typedef struct {
    uint64_t lo, hi, n, retSum;
} UmfTraceCorrBin;

UMF_API bool     umf_trace_start(uintptr_t target_addr, uint32_t max_calls);
UMF_API bool     umf_trace_stop(void);
UMF_API bool     umf_trace_active(void);
UMF_API void     umf_trace_reset(void);
UMF_API uint64_t umf_trace_count(void);
UMF_API uint32_t umf_trace_valid_count(void);
#define UMF_TRACE_RING_MIN      4096u
#define UMF_TRACE_RING_DEFAULT  16384u
#define UMF_TRACE_RING_MAX      65536u
UMF_API uint64_t umf_trace_capacity(void);
UMF_API bool     umf_trace_set_capacity(uint32_t capacity);
UMF_API uint64_t umf_trace_dropped(void);
UMF_API bool     umf_trace_read(uint32_t index, UmfTraceHit* out);
/* reg: 0..3 rcx/rdx/r8/r9, 4..7 xmm0..3 low 64, 8 rax. Returns top entries. */
UMF_API int      umf_trace_histogram(int reg, uint64_t* values, uint64_t* counts, int max);
UMF_API bool     umf_trace_timing(uint64_t* min_ns, uint64_t* avg_ns, uint64_t* max_ns);
UMF_API int      umf_trace_correlation(int arg_reg, UmfTraceCorrBin* bins, int bin_count, double* r2_out);
UMF_API bool     umf_trace_write_json(char* out, size_t cap);

#define UMF_PROF_MAX_SLOTS 256

typedef struct {
    char     name[128];
    uint64_t calls;
    uint64_t total_ns;
    uint64_t min_ns;
    uint64_t max_ns;
} UmfProfStat;

UMF_API void umf_prof_reset(void);
UMF_API void umf_prof_set_enabled(bool enabled);
UMF_API bool umf_prof_is_enabled(void);

/* Intern a slot by name (stable id for a given name), or -1 if full/invalid. */
UMF_API int  umf_prof_slot(const char* name);

/* Submit one sample (nanoseconds) to a slot. */
UMF_API void umf_prof_record(int slot, uint64_t ns);

/* Scope timing: enter() returns a start token; exit() records now-start. */
UMF_API uint64_t umf_prof_enter(void);
UMF_API void     umf_prof_exit(int slot, uint64_t start_token);

/* Snapshot one slot (false if the id is invalid/unused). */
UMF_API bool umf_prof_get(int slot, UmfProfStat* out);

/* Copy up to `max` populated stats; returns the number written. */
UMF_API int  umf_prof_list(UmfProfStat* out, int max);

/* Mean nanoseconds for a slot (0 when it has no calls). */
UMF_API uint64_t umf_prof_avg_ns(int slot);

/* ════════════════════════════════════════════════════════════════
 * §RESOLVE — Function resolution (with forwarding)
 * ════════════════════════════════════════════════════════════════ */

UMF_API void* umf_resolve_function(const char* dll, const char* func);

/* ════════════════════════════════════════════════════════════════
 * §WATCHDOG — DLL load/unload notifications (crash-safe hook teardown)
 * ════════════════════════════════════════════════════════════════ */

UMF_API bool umf_dll_watchdog_start(void);
UMF_API void umf_dll_watchdog_stop(void);

/* ════════════════════════════════════════════════════════════════
 * §IAT — Import Address Table hooking (data-only; ACG-compatible)
 *
 * Overwrites a function pointer in a module's import table instead of
 * patching code. Works where inline hooks cannot: under ACG (Chromium
 * renderers), on tiny functions, and on code pages that must stay RX.
 * ════════════════════════════════════════════════════════════════ */

typedef struct {
    void**  iat_slot;   /* address of the IAT entry (holds the function ptr) */
    void*   original;   /* original resolved pointer (for "call original")   */
    bool    is_delay;   /* located in a delay-load IAT                       */
    HMODULE module;     /* importing module                                  */
} UmfIatLocation;

/* Locate the IAT slot in `module` importing `dll!func`. Matches by name via
 * the import-name table, then by the forwarder-resolved address (handles
 * kernel32→kernelbase forwarding, ApiSets, and bound imports). */
UMF_API bool umf_find_iat_entry(HMODULE module, const char* dll,
                                const char* func, UmfIatLocation* out);

/* Overwrite the IAT slot with `hook`. Pointer-sized aligned write is atomic
 * on x64, so no trampoline and no thread freeze are needed. `out_original`
 * (optional) receives the pointer to call for the original; `out_loc`
 * (optional) receives the location for a later umf_unhook_iat(). */
UMF_API bool umf_hook_iat(HMODULE module, const char* dll, const char* func,
                          void* hook, void** out_original,
                          UmfIatLocation* out_loc);

/* Restore an IAT slot previously hooked by umf_hook_iat. */
UMF_API bool umf_unhook_iat(const UmfIatLocation* loc);

/* Fallback for dynamically-resolved APIs (#4): inline-hook GetProcAddress so
 * that whenever any module resolves `target_resolved`, `hook` is returned
 * instead. Requires inline hooking to be available (non-ACG). */
UMF_API bool umf_install_getprocaddress_hook(void* target_resolved, void* hook);

/* ════════════════════════════════════════════════════════════════
 * §VTABLE — C++ virtual method hooking (data-only)
 *
 * Swaps a function pointer in a vtable. Class-wide (affects all instances
 * sharing the vtable). The hook receives the object as its first argument
 * (x64: in RCX) exactly as the virtual method would.
 * ════════════════════════════════════════════════════════════════ */

typedef struct {
    void** vtable;      /* the vtable array        */
    int    index;       /* slot index that was hooked */
    void*  original;    /* saved original pointer  */
} UmfVtableLocation;

UMF_API bool umf_hook_vtable(void** vtable, int index, void* hook,
                             void** out_original, UmfVtableLocation* out_loc);
UMF_API bool umf_hook_vtable_object(void* object, int index, void* hook,
                                    void** out_original, UmfVtableLocation* out_loc);
UMF_API bool umf_unhook_vtable(const UmfVtableLocation* loc);

/* ════════════════════════════════════════════════════════════════
 * §EAT — Export Address Table hooking (data-only)
 *
 * Rewrites an export's 32-bit RVA so future GetProcAddress-style
 * resolutions of that export return the hook. For self-resolving plugins
 * and exported DLLs that bypass the importer's IAT. When the hook lies
 * beyond the module's 4 GiB RVA window, an above-base jump stub is placed.
 * ════════════════════════════════════════════════════════════════ */

typedef struct {
    HMODULE module;
    DWORD*  eat_slot;      /* address of the DWORD RVA in the EAT */
    DWORD   original_rva;  /* saved RVA                           */
    void*   stub;          /* above-base jmp stub, or NULL        */
} UmfEatLocation;

UMF_API bool umf_hook_eat(HMODULE module, const char* func, void* hook,
                          void** out_original, UmfEatLocation* out_loc);
UMF_API bool umf_unhook_eat(const UmfEatLocation* loc);

/* ════════════════════════════════════════════════════════════════
 * §HWBP — Hardware-breakpoint hooking (no memory writes at all)
 *
 * Uses the x86-64 debug registers (Dr0–Dr3) + a vectored exception
 * handler. Nothing in the target is modified, so this is the only
 * strategy that works under HVCI+ACG when no IAT/EAT slot exists.
 * Limited to 4 simultaneous breakpoints and applied per-thread.
 *
 * Calling the original: a hooked function invokes the original by first
 * calling umf_hwbp_enter_original() and then calling the target through a
 * function pointer. The handler lets that one re-entry pass through using
 * the CPU Resume Flag, so no trampoline or code edit is required.
 * ════════════════════════════════════════════════════════════════ */

typedef struct {
    int   slot;        /* debug-register index 0..3 */
    void* target;      /* breakpoint address        */
} UmfHwbpLocation;

UMF_API bool umf_hook_hwbp(void* target, void* hook, UmfHwbpLocation* out_loc);
UMF_API bool umf_unhook_hwbp(const UmfHwbpLocation* loc);
UMF_API void umf_hwbp_enter_original(void);  /* arm a one-shot pass-through */
UMF_API int  umf_hwbp_active_count(void);

/* ════════════════════════════════════════════════════════════════
 * §XFG — eXtended Flow Guard detection + hash handling
 *
 * /guard:xfg modules store a type hash in the 8 bytes preceding each valid
 * indirect-call target and verify it at the call site. Detection uses the
 * real PE loader-config GuardFlags bit (IMAGE_GUARD_XFG_ENABLED), not a
 * heuristic. Inline-hooking an XFG target is only safe if the hook carries
 * a matching hash slot; when it cannot be guaranteed the engine refuses the
 * inline hook rather than risk a control-flow-protection fault.
 * ════════════════════════════════════════════════════════════════ */

UMF_API bool umf_module_has_xfg(HMODULE module);

/* Copy the 8-byte XFG hash preceding `target` onto the slot preceding `hook`.
 * Fails (and writes nothing) if that slot would cross a page boundary.
 * *out_did is set true only when a hash was actually written. */
UMF_API bool umf_xfg_copy_hash(void* target, void* hook, bool* out_did);

/* ════════════════════════════════════════════════════════════════
 * §AOB — Array-of-bytes (byte-pattern) scanning
 *
 * Finds code/data by byte signature instead of a fixed address, so mods
 * survive module rebuilds (the technique table-driven workflows rely on).
 * Pattern syntax: whitespace-separated tokens of 1–2 nibbles with '?'/'x'
 * wildcards. Examples:
 *     "48 8B ?? 89 05"   full-byte wildcard
 *     "4? ?F"            nibble wildcards
 *     "E9 ?? ?? ?? ??"   near jmp
 * ════════════════════════════════════════════════════════════════ */

/* First match in `module_name` (NULL or "" = main executable). */
UMF_API void* umf_aob_scan(const char* pattern, const char* module_name);

/* First match within an explicit [start, start+size) region. */
UMF_API void* umf_aob_scan_range(const char* pattern,
                                 const void* start, size_t size);

/* Collect up to `max` matches from `module_name`. Returns the count. */
UMF_API int   umf_aob_scan_all(const char* pattern, const char* module_name,
                               void** out, int max);

/* ════════════════════════════════════════════════════════════════
 * §MEM — Capability-gated memory access + region enumeration
 *
 * The scanner, trainers, and table importer build on this. Reads/writes
 * are fault-guarded (an unmapped address returns false, never crashes) and
 * gated by the active mod's capabilities: when an owner is set with
 * umf_mem_set_owner(), reads require UMF_CAP_READ_MEM and writes require
 * UMF_CAP_WRITE_MEM. A NULL owner (engine/tests) is trusted.
 * ════════════════════════════════════════════════════════════════ */

typedef struct {
    uintptr_t base;      /* region base address           */
    size_t    size;      /* region size in bytes          */
    uint32_t  protect;   /* PAGE_* protection             */
    uint32_t  state;     /* MEM_COMMIT / MEM_FREE / ...   */
    uint32_t  type;      /* MEM_IMAGE / MEM_MAPPED / ...  */
} UmfMemRegion;

/* Set the mod whose capabilities gate memory access (NULL = trusted). */
UMF_API void umf_mem_set_owner(UmfMod* mod);

/* Fault-guarded read/write. Return false on access violation or on a
 * capability denial. Write temporarily makes the page(s) writable. */
UMF_API bool umf_mem_read(const void* addr, void* out, size_t size);
UMF_API bool umf_mem_write(void* addr, const void* in, size_t size);

/* Enumerate committed regions into `out` (up to `max`). Returns the count. */
UMF_API int  umf_mem_enum_regions(UmfMemRegion* out, int max);

/* Find the region containing `addr` (committed or not). Returns false if the
 * address is not mapped at all. */
UMF_API bool umf_mem_query(const void* addr, UmfMemRegion* out);

/* ════════════════════════════════════════════════════════════════
 * §SCAN — Value scanner (first/next value scan)
 *
 * Scan for a value across committed memory, then narrow the result set as
 * the value changes. No coding required: find health, freeze it, edit it.
 * All access is fault-guarded via the §MEM layer and capability-gated.
 * ════════════════════════════════════════════════════════════════ */

typedef enum {
    UMF_SCAN_I8 = 0,
    UMF_SCAN_I16,
    UMF_SCAN_I32,
    UMF_SCAN_I64,
    UMF_SCAN_F32,
    UMF_SCAN_F64,
} UmfScanType;

typedef enum {
    UMF_SCAN_EXACT = 0,       /* == */
    UMF_SCAN_CHANGED,         /* != previous */
    UMF_SCAN_INCREASED,       /* >  previous */
    UMF_SCAN_DECREASED,       /* <  previous */
} UmfScanCompare;

typedef struct UmfScanSession UmfScanSession;

/* Exact-typed scan value. Integer scans use `i64`; float scans use `f64`. Use the
 * _ex entry points when the value is an integer wider than 2^53: the double-based
 * umf_scan_first/next round such values, so an exact i64 scan would miss matches. */
typedef struct {
    int64_t i64;
    double  f64;
} UmfScanValueEx;

/* Where a first scan looks. A whole-process scan visits every committed readable
 * region (slow on a large game); MOST useful values live in writable memory, so
 * UMF_SCAN_SCOPE_WRITABLE is the practical default for a heap value such as ammo.
 * UMF_SCAN_SCOPE_MODULE confines the scan to one loaded module's image (code and
 * static data), and UMF_SCAN_SCOPE_RANGE to an explicit [start, start+size). */
typedef enum {
    UMF_SCAN_SCOPE_ALL = 0,
    UMF_SCAN_SCOPE_WRITABLE,
    UMF_SCAN_SCOPE_MODULE,
    UMF_SCAN_SCOPE_RANGE,
} UmfScanScope;

UMF_API UmfScanSession* umf_scan_first_ex(UmfScanType type, UmfScanValueEx value);
UMF_API int  umf_scan_next_ex(UmfScanSession* s, UmfScanCompare compare, UmfScanValueEx value);
UMF_API bool umf_scan_value_at_ex(UmfScanSession* s, int i, UmfScanValueEx* out);

/* Scoped first scan. `module_name` is used only for UMF_SCAN_SCOPE_MODULE
 * (NULL/"" = main executable); `range_start`/`range_size` only for
 * UMF_SCAN_SCOPE_RANGE. Returns NULL when the scope cannot be resolved (e.g. an
 * unloaded module), never a silently empty whole-process scan. */
UMF_API UmfScanSession* umf_scan_first_scope_ex(UmfScanType type, UmfScanValueEx value,
                                                UmfScanScope scope, const char* module_name,
                                                const void* range_start, size_t range_size);

/* Begin a scan for `value` (interpreted per type). Returns a session. */
UMF_API UmfScanSession* umf_scan_first(UmfScanType type, double value);

/* Narrow the session: keep addresses matching `compare` against `value`. */
UMF_API int  umf_scan_next(UmfScanSession* s, UmfScanCompare compare,
                           double value);

/* Copy up to `max` current result addresses. Returns the count. */
UMF_API int  umf_scan_results(UmfScanSession* s, void** out, int max);
UMF_API int  umf_scan_count(UmfScanSession* s);

/* Read the current value at result index `i` (false if unreadable). */
UMF_API bool umf_scan_value_at(UmfScanSession* s, int i, double* out);

/* Get the address of result index `i` (false if out of range). Scanning is
 * pointless for a script that cannot turn a result into an address to write. */
UMF_API bool umf_scan_addr_at(UmfScanSession* s, int i, void** out);
/* Request cancellation of an in-progress first/next scan from another thread.
 * The scan stops at the next checkpoint and keeps the results gathered so far;
 * umf_scan_is_cancelled reports whether it was cancelled. */
UMF_API void umf_scan_cancel(UmfScanSession* s);
UMF_API bool umf_scan_is_cancelled(UmfScanSession* s);

UMF_API void umf_scan_free(UmfScanSession* s);

/* ════════════════════════════════════════════════════════════════
 * §CT — Partial external .CT table import
 *
 * Parses a .CT (XML) table into records: description, variable type,
 * address (with module+offset), and any aobscan/aobscanmodule patterns from
 * embedded AutoAssemblerScript blocks. This is a pragmatic subset — the original format's
 * Auto-Assembler and Lua are NOT executed; records map onto the §AOB, §MEM,
 * and hook APIs instead.
 * ════════════════════════════════════════════════════════════════ */

#define UMF_CT_MAX_ENTRIES 256
#define UMF_CT_MAX_SCANS   8

typedef struct {
    char name[128];
    char pattern[256];
    char module[64];
} UmfCtScan;

typedef struct {
    char      description[128];
    char      variable_type[32];
    char      address[64];
    char      module[64];
    uintptr_t offset;
    UmfCtScan scans[UMF_CT_MAX_SCANS];
    int       scan_count;
} UmfCtRecord;

typedef struct {
    UmfCtRecord records[UMF_CT_MAX_ENTRIES];
    int         count;
} UmfCtTable;

UMF_API int   umf_ct_parse(const char* xml, UmfCtTable* out);
UMF_API int   umf_ct_parse_file(const char* path, UmfCtTable* out);

/* Resolve a record's AOB scans to an address (first match), or NULL. */
UMF_API void* umf_ct_resolve(const UmfCtRecord* rec);

/* ════════════════════════════════════════════════════════════════
 * §LAUNCH — Launcher-side privilege + AV helpers
 *
 * The runtime runs in-process and needs no elevation. These helpers are for
 * the launcher/injector: enable SeDebugPrivilege to reach elevated targets,
 * report elevation state, and (ONLY with explicit user confirmation) add a
 * Defender exclusion. Security settings are never modified silently.
 * ════════════════════════════════════════════════════════════════ */

/* True if the current process token is elevated (admin). */
UMF_API bool umf_is_elevated(void);

/* Enable SeDebugPrivilege on the current process token. Returns false if the
 * token cannot be adjusted (typically: not elevated). */
UMF_API bool umf_enable_debug_privilege(void);

/* Build the exact PowerShell command that would add `path` to Defender
 * exclusions. Never executes anything; caller shows it to the user. */
UMF_API void umf_av_exclusion_command(const char* path,
                                      char* out, size_t outlen);

/* Add `path` to Defender exclusions — ONLY when `user_confirmed` is true.
 * Returns false (and does nothing) otherwise. This mutates a security
 * setting, so it must always be user-initiated. */
UMF_API bool umf_request_av_exclusion(const char* path, bool user_confirmed);

/* ════════════════════════════════════════════════════════════════
 * §CRASH — Crash handler, minidump, and safe mode
 *
 * Injecting a framework into someone else's process means a UMF fault would
 * otherwise look like a host crash. This installs an unhandled-exception
 * filter that writes a minidump and *arms safe mode* — a persisted marker that
 * tells the next startup to come up conservatively (skip mods/hooks/overlay)
 * so a crash loop can be broken. A clean shutdown disarms the marker.
 *
 * The marker and dumps live under a configurable directory. Writing a dump is
 * a thin wrapper over dbghelp's MiniDumpWriteDump.
 * ════════════════════════════════════════════════════════════════ */

/* Directory for dumps + the safe-mode marker (NULL/"" = current directory). */
UMF_API void umf_crash_set_dir(const char* dir);

/* Install / remove the process unhandled-exception filter. The filter writes a
 * dump, arms safe mode, then lets the default handler run. */
UMF_API bool umf_crash_handler_install(void);
UMF_API void umf_crash_handler_uninstall(void);

/* Write a minidump of this process to `path`. `exception_pointers` may be NULL
 * (a context-free dump, handy for diagnostics and tests). */
UMF_API bool umf_write_minidump(void* exception_pointers, const char* path);

/* Safe mode marker. arm() sets it (a crash is now "pending"); confirm_clean()
 * clears it after an orderly shutdown; active() reports whether it is set. */
UMF_API void umf_safe_mode_arm(void);
UMF_API void umf_safe_mode_confirm_clean(void);
UMF_API bool umf_safe_mode_active(void);

/* ════════════════════════════════════════════════════════════════
 * §DISCOVERY — RTTI/vtable scanner + symbol resolver
 *
 * Analysis tools that turn raw addresses into names. The RTTI reader decodes
 * the MSVC x64 Complete Object Locator that precedes a C++ vtable to recover
 * the class name (data-only, fault-guarded). The symbol resolver wraps dbghelp
 * so addresses map to function names (and names back to addresses) using the
 * export tables and any available PDBs. Both feed the inspector and Studio.
 * ════════════════════════════════════════════════════════════════ */

typedef struct {
    void**    vtable;         /* vtable address (first virtual slot)         */
    void*     col;            /* RTTICompleteObjectLocator address           */
    uintptr_t image_base;     /* module base recovered from the COL          */
    char      raw_name[256];  /* decorated type name, e.g. ".?AVFoo@@"       */
    char      name[256];      /* best-effort readable name, e.g. "ns::Foo"   */
    int       vfunc_count;    /* virtual functions counted after the vtable  */
} UmfRttiClass;

/* Resolve the class behind a vtable pointer via MSVC x64 RTTI. Returns false
 * when the vtable carries no valid Complete Object Locator. */
UMF_API bool umf_rtti_from_vtable(void** vtable, UmfRttiClass* out);

/* Resolve the class of a polymorphic object (reads the object's vtable ptr). */
UMF_API bool umf_rtti_from_object(const void* object, UmfRttiClass* out);

/* Scan a module image for vtables carrying RTTI; collect up to `max` classes.
 * module_name NULL/"" = main executable. Returns the count written. */
UMF_API int  umf_rtti_scan_module(const char* module_name,
                                  UmfRttiClass* out, int max);

/* Demangle a decorated RTTI type name (".?AVFoo@@") into a readable form.
 * Pure/deterministic; writes "" on an unrecognised shape. */
UMF_API void umf_rtti_demangle(const char* raw, char* out, size_t outlen);

#define UMF_SYM_MAX_NAME 512

typedef struct {
    char      name[UMF_SYM_MAX_NAME];  /* resolved symbol name (undecorated) */
    char      module[64];              /* owning module base name            */
    uintptr_t address;                 /* symbol base address                */
    uint64_t  displacement;            /* addr - symbol base                 */
} UmfSymbol;

/* Bring up / tear down the process dbghelp symbol handler. init is reference
 * counted, so paired init/cleanup calls nest safely. */
UMF_API bool umf_sym_init(void);
UMF_API void umf_sym_cleanup(void);

/* Resolve an address to the nearest known symbol. false if none is found. */
UMF_API bool umf_sym_from_address(const void* addr, UmfSymbol* out);

/* Resolve a symbol name to its address, or 0 if the name is unknown. */
UMF_API uintptr_t umf_sym_resolve(const char* name);

/* Undecorate an MSVC-decorated symbol name. Returns the length written, or 0
 * on failure. Thin wrapper over UnDecorateSymbolName (offline/deterministic). */
UMF_API int  umf_undecorate(const char* decorated, char* out, size_t outlen);

/* ════════════════════════════════════════════════════════════════
 * §PROXY — Proxy / forwarder DLL generator
 *
 * The proxy-DLL ("DLL sideloading") technique drops a DLL named like one the
 * target already loads (version.dll, dinput8.dll, …); the proxy forwards every
 * export to the renamed original while its DllMain brings UMF up. This module
 * reads a DLL's export table and emits the forwarders — either a module
 * definition (.def) file or a C source using linker /export pragmas. It only
 * generates text; it never writes or injects anything itself.
 * ════════════════════════════════════════════════════════════════ */

#define UMF_PROXY_MAX_EXPORTS 4096

typedef struct {
    char     name[256];    /* export name, or "" when exported by ordinal only */
    uint16_t ordinal;      /* biased export ordinal (OrdinalBase + index)      */
    bool     by_ordinal;   /* true when the export has no name (NONAME)        */
    bool     forwarder;    /* true when the source export is itself a forwarder */
} UmfExport;

typedef struct {
    char      module[128];                        /* source module base name   */
    uint32_t  base_ordinal;                       /* export directory Base      */
    int       count;
    UmfExport exports[UMF_PROXY_MAX_EXPORTS];
} UmfExportTable;

/* Read the export table of a loaded module (module_name is cosmetic; NULL
 * derives it from the module path) or a DLL on disk (mapped without running
 * it). Return false if the image has no export directory. */
UMF_API bool umf_exports_from_module(HMODULE module, const char* module_name,
                                     UmfExportTable* out);
UMF_API bool umf_exports_from_file(const char* dll_path, UmfExportTable* out);

/* Emit forwarders that redirect every export to `real_module` (the renamed
 * original, e.g. "version_orig"; NULL defaults to "orig"). Both return the
 * length that WOULD be written — like snprintf — and always NUL-terminate
 * what they do write, so a short buffer reports the size it needs. */
UMF_API int  umf_proxy_generate_def(const UmfExportTable* tbl,
                                    const char* real_module,
                                    char* out, size_t outlen);
UMF_API int  umf_proxy_generate_pragma(const UmfExportTable* tbl,
                                       const char* real_module,
                                       char* out, size_t outlen);

/* ════════════════════════════════════════════════════════════════
 * §OVERLAY — In-target Dear ImGui DX11 overlay
 *
 * Draws a transparent ImGui UI over a Direct3D 11 application. Hooks the
 * swapchain's Present/ResizeBuffers (vtable) and the window procedure.
 * swapchain/hwnd are passed as opaque void* to keep d3d/dxgi out of this
 * header; pass IDXGISwapChain* and HWND.
 * ════════════════════════════════════════════════════════════════ */

typedef void (*UmfOverlayFrameFn)(void);

UMF_API bool umf_overlay_dx11_init(void* swapchain, void* hwnd);
/* Universal entry: reach the shared DXGI Present vtable with a throwaway device,
 * hook it, and let the game's first Present capture its real swapchain. Use this
 * when the target creation path (and thus the swapchain) is not known ahead of
 * time. Fail-closed if the vtable page cannot be written. */
UMF_API bool umf_overlay_dx11_auto_init(void);
UMF_API void umf_overlay_dx11_shutdown(void);
UMF_API bool umf_overlay_dx11_quiesce(uint32_t timeout_ms);
UMF_API int  umf_overlay_dx11_inflight_count(void);
/* DirectX 12 overlay backend (ADR-064; zero static d3d12.dll import). */
UMF_API bool umf_overlay_dx12_is_dx12_swapchain(void* swapchain);
UMF_API bool umf_overlay_dx12_register_queue(void* swapchain, void* command_queue);
UMF_API bool umf_overlay_dx12_init(void* swapchain, void* command_queue, void* hwnd);
UMF_API void umf_overlay_dx12_on_present(void* swapchain);
UMF_API void umf_overlay_dx12_on_resize_pre(void* swapchain);
UMF_API void umf_overlay_dx12_on_resize_post(void* swapchain);
UMF_API bool umf_overlay_dx12_quiesce(uint32_t timeout_ms);
UMF_API void umf_overlay_dx12_shutdown(void);
UMF_API int  umf_overlay_dx12_inflight_count(void);
UMF_API int  umf_overlay_dx12_rendered_frames(void* swapchain);
UMF_API bool umf_overlay_dx12_is_queue_verified(void* swapchain);
UMF_API void umf_overlay_set_frame_callback(UmfOverlayFrameFn fn);
UMF_API void umf_overlay_block_input(bool block);   /* 1 = ImGui captures input */
UMF_API bool umf_overlay_is_active(void);
UMF_API void umf_overlay_set_hidden(bool hidden); /* Insert key: hide overlay completely */
UMF_API bool umf_overlay_is_hidden(void);
UMF_API void umf_overlay_apply_modern_theme(void);

/* ── Live Trainer Parameters & Captured Pointers (ADR-054) ── */
UMF_API bool     umf_param_set(const char* name, double value);
UMF_API double   umf_param_get(const char* name, double default_val, bool* found);
UMF_API bool     umf_capture_ptr_set(const char* name, uint64_t addr);
UMF_API uint64_t umf_capture_ptr_get(const char* name, bool* found);
UMF_API void     umf_param_clear_all(void);

/* Minimal draw helpers so callers never touch ImGui directly (ImGui's context
 * is a per-module global; with a static DLL-linked ImGui, out-of-module ImGui
 * calls would see a null context). The frame callback runs inside the runtime,
 * so these are safe to call from it. */
UMF_API void umf_imgui_begin(const char* title);
UMF_API void umf_imgui_text(const char* text);
UMF_API void umf_imgui_end(void);

/* ════════════════════════════════════════════════════════════════
 * §OVERLAYGDI — Layered-window GDI overlay (non-D3D fallback)
 *
 * For targets that are not Direct3D 11 (GDI/GDI+, OpenGL, D3D9/12, or plain
 * Win32), this draws into a transparent, click-through, top-most layered
 * window positioned over the target and presented with UpdateLayeredWindow
 * (per-pixel alpha). Mods describe a frame as retained draw commands
 * (rect/line/text) from a frame callback, exactly like the DX11 path.
 *
 * The shape rasteriser is a self-contained software path (umf_gdi_overlay_
 * rasterize) that needs no window, so it is deterministic and unit-testable;
 * text is composited through GDI in the windowed present path. Colours are
 * packed 0xAARRGGBB via umf_gdi_rgba().
 * ════════════════════════════════════════════════════════════════ */

/* Pack straight (non-premultiplied) 0xAARRGGBB. */
UMF_API uint32_t umf_gdi_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a);

/* Create/destroy the layered overlay window. target_hwnd is an HWND to track
 * (NULL = cover the whole virtual screen). */
UMF_API bool umf_gdi_overlay_init(void* target_hwnd);
UMF_API void umf_gdi_overlay_shutdown(void);
UMF_API bool umf_gdi_overlay_is_active(void);
UMF_API bool umf_gdi_overlay_size(int* out_w, int* out_h);
UMF_API void umf_gdi_overlay_set_frame_callback(UmfOverlayFrameFn fn);

/* Retained draw list. begin_frame clears it; the rect/line/text helpers append
 * to it; command_count reports the current length. */
UMF_API void umf_gdi_overlay_begin_frame(void);
UMF_API void umf_gdi_rect(int x, int y, int w, int h, uint32_t argb, bool filled);
UMF_API void umf_gdi_line(int x0, int y0, int x1, int y1, uint32_t argb);
UMF_API void umf_gdi_text(int x, int y, uint32_t argb, const char* text);
UMF_API int  umf_gdi_overlay_command_count(void);

/* Software-rasterise the current command list into a straight-ARGB buffer
 * (`w`*`h` pixels). Shapes are drawn directly; text is composited via GDI.
 * Needs no window, so it is safe to call headlessly. */
UMF_API bool umf_gdi_overlay_rasterize(uint32_t* out_argb, int w, int h);

/* Present one frame: begin_frame, run the frame callback, rasterise into the
 * window's surface, and blit with UpdateLayeredWindow. Returns false when the
 * overlay is not active. */
UMF_API bool umf_gdi_overlay_render(void);

/* The overlay's HWND (NULL when inactive) — for inspection/positioning. */
UMF_API void* umf_gdi_overlay_hwnd(void);

/* ════════════════════════════════════════════════════════════════
 * §MOD — Mod manifest + loader
 *
 * A mod is described by a mod.json manifest and loaded from its directory.
 * Native mods are DLLs exporting:
 *     bool umf_mod_init(UmfMod* self);      // return true on success
 *     void umf_mod_shutdown(UmfMod* self);  // optional
 * The mod calls the umf_* API directly (it imports umf_runtime). Declared
 * capabilities gate privileged operations (e.g. hook installation).
 * ════════════════════════════════════════════════════════════════ */

#define UMF_MOD_MAX_DEPS 16

typedef struct {
    char           name[128];
    char           version[32];
    UmfModType     type;
    char           entry[260];                 /* DLL or .lua filename        */
    int            priority;
    char           deps[UMF_MOD_MAX_DEPS][128]; /* dependency mod names        */
    int            dep_count;
    uint32_t       capabilities;               /* parsed capability bitmask   */
    UmfModCategory category;                   /* "category" key, advisory    */
    UmfModAudience audience;                   /* "audience" key, advisory    */
} UmfModManifest;

typedef bool (*UmfModInitFn)(UmfMod* self);
typedef void (*UmfModShutdownFn)(UmfMod* self);

/* Manifest parsing */
UMF_API bool umf_parse_manifest_string(const char* json, UmfModManifest* out);
UMF_API bool umf_parse_manifest_file(const char* path, UmfModManifest* out);

/* Category/audience metadata <-> manifest strings.
 *
 * The parse helpers accept the manifest spellings case-insensitively
 * ("game"/"app"/"research"/"education", "beginner"/"expert") and return
 * UNSPECIFIED for anything else, so an unknown value degrades to "no opinion"
 * rather than failing the load. The name helpers are the inverse and always
 * return a stable, non-NULL string ("unspecified" for the zero value). */
UMF_API UmfModCategory umf_mod_category_from_string(const char* s);
UMF_API UmfModAudience umf_mod_audience_from_string(const char* s);
UMF_API const char*    umf_mod_category_name(UmfModCategory c);
UMF_API const char*    umf_mod_audience_name(UmfModAudience a);

/* Order `n` manifests so dependencies precede dependents (DFS post-order).
 * Writes n indices to out_order; returns false on a dependency cycle. */
UMF_API bool umf_mod_topo_sort(const UmfModManifest* mods, int n, int* out_order);

/* Loading */
UMF_API bool    umf_mod_load(const char* manifest_path);   /* one mod       */
UMF_API int     umf_mod_load_dir(const char* mods_dir);    /* scan + order  */
UMF_API void    umf_mod_unload_all(void);
UMF_API UmfMod* umf_mod_find(const char* name);
UMF_API int     umf_mod_count(void);

/* Enumerate loaded mods (for the manager / IPC). */
typedef struct {
    char     name[128];
    char     version[32];
    int      type;          /* UmfModType   */
    uint32_t capabilities;
    int      priority;
    bool     active;
    int      category;      /* UmfModCategory */
    int      audience;      /* UmfModAudience */
} UmfModInfo;
UMF_API int     umf_mod_list(UmfModInfo* out, int max);

/* ════════════════════════════════════════════════════════════════
 * §IPC — JSON-RPC 2.0 server over a named pipe (UMF Studio transport)
 *
 * Listens on \\.\pipe\umf-studio-{pid} with newline-delimited JSON-RPC 2.0.
 * Methods: listHooks, listMods, getMitigations, getProcessInfo, evalLua,
 * subscribe (log events). The runtime is the server; Studio is the client.
 * ════════════════════════════════════════════════════════════════ */

UMF_API bool        umf_ipc_start(void);
UMF_API void        umf_ipc_stop(void);
UMF_API bool        umf_ipc_is_running(void);
UMF_API const char* umf_ipc_pipe_name(void);   /* \\.\pipe\umf-studio-{pid} */

/* Fail-closed runtime deactivate & verified unload (ADR-052). */
UMF_API int         umf_lua_armed_count(char* detail_buf, size_t detail_size);
UMF_API void        umf_lua_shutdown(void);
UMF_API int         umf_runtime_armed_summary(char* out_reason, size_t out_size);
UMF_API bool        umf_runtime_veh_ever_registered(void);
UMF_API void        umf_runtime_begin_deactivate_and_unload(bool allow_stage_b);

/* Called from the logger to stream a line to subscribed IPC clients. Not
 * part of the public modding surface. */
UMF_API void        umf_ipc_on_log(int level, const char* msg);

/* ════════════════════════════════════════════════════════════════
 * §LUA — Lua sandbox
 * ════════════════════════════════════════════════════════════════ */

/* Forward-declare lua_State to avoid forcing Lua headers on all consumers */
struct lua_State;

UMF_API struct lua_State* umf_lua_create_sandbox(void);
UMF_API void              umf_lua_destroy_sandbox(struct lua_State* L);
/* Bytes currently accounted to the sandbox's budgeted allocator. */
UMF_API size_t            umf_lua_memory_used(struct lua_State* L);
/* Test-support: exercises the budgeted allocator's grow/shrink/free math
 * directly (fresh alloc ignores the type-tag osize; shrink never OOMs; the
 * counter cannot wrap). Returns true if every invariant held. */
UMF_API bool              umf_lua_alloc_selftest(void);
UMF_API int               umf_lua_sandboxed_pcall(struct lua_State* L,
                                                   int nargs, int nresults,
                                                   int errfunc);
/* Same, with an explicit instruction budget in millions (1..100). Used by the
 * per-frame tick so a bad callback cannot stall a render frame for long. */
UMF_API int               umf_lua_sandboxed_pcall_budget(struct lua_State* L,
                                                          int nargs, int nresults,
                                                          int errfunc, int millions);

/* Install the `umf` Lua module (umf.hook / umf.log / umf.call_original /
 * umf.resolve) bound to `mod` (for capability checks; NULL = trusted). */
UMF_API void umf_lua_setup_api(struct lua_State* L, UmfMod* mod);

/* Compile and run a Lua chunk. Returns true on success. */
UMF_API bool umf_lua_run_string(struct lua_State* L, const char* chunk);

/* Message of the last failure on this thread, or "" if the last run succeeded.
 * Valid until the next umf_lua_run_string on the same thread. */
UMF_API const char* umf_lua_last_error(void);

/* Generate the x64 dispatch stub for a Lua hook. `mode` 0 = detour (replay the
 * original via the trampoline), 1 = force return. `tag` is the opaque dispatch
 * token the C dispatcher receives (the Lua hook passes low byte = slot id,
 * higher bits = allocation generation). The caller places the 8-byte
 * relay cell at code + UMF_LUA_RELAY_OFF (0x400) and fills it with the trampoline
 * before the target is patched. Exposed for the stub unit test. */
UMF_API size_t umf_lua_write_stub(uint8_t* code, uint64_t tag, void* dispatch, int mode);
/* Mutable variant: the dispatcher receives the wider argument block. `canSkip`
 * emits the entry-only skip path. Exposed for the stub unit test. */
UMF_API size_t umf_lua_write_stub_mutable(uint8_t* code, uint64_t tag, void* dispatch, int canSkip);

/* Persistent sandbox for interactive eval (Runtime tab / IPC evalLua). Lazily
 * created and kept alive so hooks installed from a script keep working after
 * the call returns. Lua execution is serialized with the exec lock below so an
 * eval and a hook callback (on another thread) never touch the state at once. */
UMF_API struct lua_State* umf_lua_eval_state(void);
UMF_API void umf_lua_exec_lock(void);
UMF_API void umf_lua_exec_unlock(void);
/* Non-blocking lock attempt. The per-frame tick uses this so a long interactive
 * eval (a whole-process scan) can never stall the render thread. */
UMF_API bool umf_lua_exec_try_lock(void);

/* Run the callbacks registered with Lua `umf.on_frame(fn)` once. The host calls
 * this from a per-frame tick (the Present hook). Callbacks run under the exec
 * lock with a small instruction budget; a callback that errors is removed and
 * logged rather than retried every frame. Only the persistent eval sandbox can
 * register a frame callback, so a destroyed mod state can never be ticked. */
UMF_API void umf_lua_frame_tick(void);

/* Release every Lua hook owned by `L` before its lua_State is destroyed.
 *
 * A hook installed by `umf.hook` stores the calling lua_State and stays in the
 * global hook engine until removed. Hot-reload destroys the old sandbox, so
 * without this teardown the next hit would dispatch into freed Lua memory (a
 * use-after-free). This marks each owned hook inactive (so a game thread that is
 * already past the entry check re-reads `active` and returns without touching
 * `L`), clears its registry callback, removes its chain entry, restores the
 * target or re-points the chain, and releases the dispatch-stub slot once the
 * target no longer dispatches through it. New hooks are then allocated fresh
 * from reclaimed ids. Call it while `L` is still alive, before
 * umf_lua_destroy_sandbox. Safe to call on a state that owns no hooks. */
UMF_API void umf_lua_hook_detach_state(struct lua_State* L);
/* Alias describing the same operation from the caller's point of view. */
UMF_API void umf_lua_release_hooks(struct lua_State* L);
/* Remove one hook by id. Returns true only after the target bytes are verified
 * restored; false leaves an unpublished slot reserved for a late in-flight hit.
 * The Lua binding `umf.unhook(id)` returns this boolean and never raises for an
 * inactive or out-of-range id. Ids are slot-based and reused after a hook is
 * released, so a script should clear its id variable after a true result. */
UMF_API bool umf_lua_hook_unhook(int id);

/* ════════════════════════════════════════════════════════════════
 * §LUARELOAD — Lua script hot-reload
 *
 * Watches one .lua file and, when it changes on disk, (re)loads it into a
 * brand-new sandbox. The swap is atomic from the caller's view and
 * fail-safe: a script that fails to compile or run leaves the previous good
 * sandbox live and records the error, so a bad save never takes the mod down.
 * Change detection is edge-triggered on last-write time and size.
 *
 * Note: reloading swaps the Lua state. Before the old state is destroyed the
 * watcher calls umf_lua_hook_detach_state(), so hooks the script installed are
 * removed completely (chain entry, registry callback and stub slot) instead of
 * being left dangling. The new script re-registers its hooks from scratch.
 * ════════════════════════════════════════════════════════════════ */

typedef struct UmfLuaReloader UmfLuaReloader;

/* Create/destroy a reloader for `script_path`. `owner` gates the umf API by
 * capability (NULL = trusted). Nothing is loaded until the first poll/force. */
UMF_API UmfLuaReloader* umf_lua_reload_create(const char* script_path,
                                              UmfMod* owner);
UMF_API void            umf_lua_reload_destroy(UmfLuaReloader* r);

/* True if the file changed since the last load (and before the first load). */
UMF_API bool umf_lua_reload_changed(UmfLuaReloader* r);

/* Reload if changed (poll) or unconditionally (force). Returns 1 on a reload,
 * 0 when unchanged, -1 on error (the previous sandbox is kept on error). */
UMF_API int  umf_lua_reload_poll(UmfLuaReloader* r);
UMF_API int  umf_lua_reload_force(UmfLuaReloader* r);

/* The current live sandbox (NULL before the first successful load). */
UMF_API struct lua_State* umf_lua_reload_state(UmfLuaReloader* r);

/* Count of successful (re)loads, and the last error text ("" if none). */
UMF_API int         umf_lua_reload_generation(UmfLuaReloader* r);
UMF_API const char* umf_lua_reload_error(UmfLuaReloader* r);

/* ════════════════════════════════════════════════════════════════
 * §INIT — Framework lifecycle
 * ════════════════════════════════════════════════════════════════ */

UMF_API bool umf_init(void);
UMF_API void umf_shutdown(void);
/* Exported thread entry the injector runs in the target to self-bootstrap
 * (logging + IPC). Matches LPTHREAD_START_ROUTINE: unsigned long __stdcall. */
UMF_API unsigned long __stdcall umf_runtime_start(void* param);

/* Shared framework state (defined in umf_init.c). Internal to the
 * runtime module — populated by umf_init(). */
extern UmfTrampolinePool  g_trampoline_pool;
extern UmfMitigationStatus g_mitigations;

#ifdef __cplusplus
}
#endif

#endif /* UMF_H */
