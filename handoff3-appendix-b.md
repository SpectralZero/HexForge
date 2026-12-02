# Appendix B — `src/` per-function deep dive

Companion to §7 of `handoff3.md`. Each row gives signature, contract,
preconditions, postconditions, failure modes, and whether the function is
fail-closed or best-effort. Signatures are taken from `include/umf/umf.h`; bodies
were read at header level on 2026-12-01, and rows marked
**UNVERIFIED-2026-12-01** need a line-level read before you rely on the exact
ordering.

---

## B.1 Hook registry — `src/core/hooks/umf_hook_registry.c`

| Function | Contract | Pre | Post | Failure | Policy |
|---|---|---|---|---|---|
| `void umf_hook_registry_init(void)` | Create the global SRWLOCK-protected registry exactly once. | Runtime init. | Registry empty and usable. | Idempotent by design; double-init must not leak. **UNVERIFIED-2026-12-01**. | Fail-closed (init failure aborts hooks). |
| `UmfHookTarget* umf_hook_registry_find(void* resolved_addr)` | Look up an existing target by resolved address. | Registry initialized. | Pointer or NULL. | NULL if not found. | Best-effort query (no side effects). |
| `UmfHookTarget* umf_hook_registry_create(void* resolved_addr, ...)` | Create or return the target for an address. | Registry initialized. | Stable target pointer; chain rebuildable. | NULL on allocation failure. | Fail-closed for install callers. |
| `bool umf_register_hook(const char* dll, const char* func, ...)` | Resolve and register a named hook. | Module loaded. | Hook installed; listed by `umf_hook_list`. | false + no install on resolution failure. | Fail-closed. |
| `bool umf_register_hook_ex(...)`, `umf_register_hook_addr(void*, ...)` | Same, with explicit options / address. | As above. | As above. | As above. | Fail-closed. |
| `void umf_rebuild_target_chain(UmfHookTarget*)` | Recompute the original→hook chain after reload. | Target valid. | Chain consistent. | Must not drop the original pointer. **UNVERIFIED-2026-12-01**. | Fail-closed (a broken chain must disable, not guess). |
| `UmfHookStrategy umf_select_strategy(void* addr, ...)` | Choose a strategy from mitigation/arch state. | Mitigations queried. | One strategy or "unsupported". | Returns unsupported rather than a guess. | Fail-closed. |
| `void umf_registry_on_module_unload(uintptr_t base, ...)` | Drop/invalidate hooks owned by an unloaded module. | Registry initialized. | No target points into the freed range. | Must run before the module memory is reused. | Fail-closed. |
| `void umf_queue_hook_enable/disable(UmfHookTarget*)`; `bool umf_apply_pending_batch(void)` | Queue then apply atomically via `umf_hook_batch`. | Targets valid. | All applied or none. | false and no partial apply. | Fail-closed (per plan). |

## B.2 Hook batch — `src/core/hooks/umf_hook_batch.c`

| Function | Contract | Failure | Policy |
|---|---|---|---|
| prepare phase (internal) | Allocate trampoline, relocate prologue, reserve unwind info — no target bytes written. | Any failure aborts before writes. | Fail-closed. |
| apply phase (internal) | Write prepared patches under a freeze. | Any write failure rolls back prepared set. | Fail-closed. |
| `umf_apply_pending_batch(void)` | Drive prepare→apply for all queued targets. | Returns false if any target fails; must not report success for a partial set. **UNVERIFIED-2026-12-01** for rollback completeness. | Fail-closed. |

## B.3 Trampoline builder/pool/unwind — `src/core/hooks/umf_trampoline_{builder,pool,unwind}.c`

| Function | Contract | Pre | Post | Failure | Policy |
|---|---|---|---|---|---|
| `size_t umf_disassemble_prologue_length(const uint8_t* code, ...)` | Longest instruction-boundary-safe steal length for a 5-byte detour. | Readable code. | Length ≥ 5 ending on an instruction boundary. | 0 on undecodable input. | Fail-closed. |
| `bool umf_build_trampoline_code(void* target, ...)` | Relocate stolen instructions and append a jump back. | Prologue length known; pool slot allocated. | Executable trampoline. | false, no partial trampoline published. | Fail-closed. |
| `void umf_trampoline_pool_init/destroy(UmfTrampolinePool*)` | Create/tear down the allocator. | — | Empty pool / all memory freed. | Destroy with live slots must be refused. **UNVERIFIED-2026-12-01**. | Fail-closed. |
| `UmfTrampolineSlot* umf_trampoline_pool_allocate_near(...)` | Allocate within rel32 reach of a target. | Pool initialized. | Slot inside ±2 GB. | NULL if no hole. | Fail-closed (no far fallback for a 5-byte detour). |
| `void umf_trampoline_pool_release(...)`; `umf_trampoline_gc(...)` | Release/collect slots. | Slot owned. | Slot free; no live hook references it. | Must not collect a referenced slot. | Fail-closed. |
| `RUNTIME_FUNCTION* umf_register_unwind_info(...)`; `umf_unregister_unwind_info(...)` | Attach/detach EH metadata. | Trampoline address known. | Metadata matches code lifetime. | Unregister must pair exactly with free. | Fail-closed. |

## B.4 Thread freezer — `src/core/hooks/umf_thread_freezer.c`

| Function | Contract | Failure | Policy |
|---|---|---|---|
| `bool umf_freeze_all_threads(UmfThreadFreezer*)` | Suspend every thread and record each increment. | false on any failure; must not leave a partially frozen set without a record. | Fail-closed (plan rejects best-effort freezers). |
| `void umf_resume_all_threads(UmfThreadFreezer*)` | Resume exactly the increments taken. | Must never over-resume. | Fail-closed. |
| `bool umf_any_thread_in_range(const UmfThreadFreezer*, ...)` | Detect a thread whose RIP is inside a patch/cave range. | Conservative: unknown ⇒ true. | Fail-closed. |

## B.5 Hardware breakpoints — `src/core/hooks/umf_hwbp.c`

| Function | Contract | Failure | Policy |
|---|---|---|---|
| `bool umf_hook_hwbp(void* target, void* hook, UmfHwbpLocation* out)` | Claim a free DR slot and install a VEH dispatch. | Must refuse if DR6 indicates a foreign slot or the slot is occupied. | Fail-closed. |
| `bool umf_unhook_hwbp(const UmfHwbpLocation*)` | Restore the exact original DR values for that slot. | Must not restore another owner's slot. | Fail-closed. |
| `void umf_hwbp_enter_original(void)` | Arm a one-shot pass-through for the next hit. | Must clear itself. | Fail-closed. |

Note: the tool-side watch (§9) shares this provenance problem; audit this file
with the same DR6.Bn reasoning.

## B.6 IAT/EAT/vtable/XFG — `src/core/hooks/umf_{iat,eat,vtable,xfg}.c`

| Function | Contract | Failure | Policy |
|---|---|---|---|
| `bool umf_find_iat_entry(HMODULE, const char*, ...)` | Locate the exact IAT slot. | false if absent/ambiguous. | Fail-closed. |
| `bool umf_hook_iat(...)` / `umf_unhook_iat(...)` | Replace/restore one slot with protection fixups. | false + no change if the slot moved. | Fail-closed. |
| `bool umf_install_getprocaddress_hook(void*, void*)` | Intercept resolution. | Must be explicitly requested; affects all callers. | Best-effort with documented global effect. |
| `bool umf_hook_eat(...)` / `umf_unhook_eat(...)` | Rewrite/restore an export RVA. | false if the directory is malformed. | Fail-closed. |
| `bool umf_hook_vtable(...)` / `umf_hook_vtable_object(...)` / `umf_unhook_vtable(...)` | Replace/restore a virtual slot. | false if index out of range. | Fail-closed. |
| `bool umf_module_has_xfg(HMODULE)`; `bool umf_xfg_copy_hash(void*, void*, bool*)` | Detect/copy XFG hash. | false ⇒ caller must refuse the hook. | Fail-closed. |

## B.7 Profiler / watchdog — `src/core/hooks/umf_{profiler,dll_watchdog}.c`

| Function | Contract | Failure | Policy |
|---|---|---|---|
| `int umf_prof_slot(const char*)` | Intern a slot name. | -1 if full. | Best-effort. |
| `uint64_t umf_prof_enter(void)` / `void umf_prof_exit(int, uint64_t)` | Bracket a call. | No throw; must not allocate. | Best-effort. |
| `bool umf_prof_get/list(...)` | Read stats. | false/0 on empty. | Best-effort. |
| `bool umf_dll_watchdog_start(void)` / `void umf_dll_watchdog_stop(void)` | Subscribe/unsubscribe load/unload notifications. | Must be idempotent. | Fail-closed for lifecycle. |

## B.8 Memory / scan / AOB / CT — `src/mem/`

| Function | Contract | Failure | Policy |
|---|---|---|---|
| `void umf_mem_set_owner(UmfMod*)` | Scope capability owner. | NULL clears owner. | Fail-closed (reads denied for wrong owner). |
| `bool umf_mem_read(const void*, void*, size_t)` | Guarded read that never faults the host. | false on unreadable. | Fail-closed. |
| first/next scan (internal, exposed via CT/Lua paths) | Find/refine a value. | Returns 0 hits on refusal. | Best-effort search; **no cancel contract** (plan). |
| `void* umf_aob_scan(const char*, const char*)` | First match within a module. | NULL if absent. | Best-effort. |
| `void* umf_aob_scan_range(...)`; `int umf_aob_scan_all(...)` | Range/all matches. | 0/NULL on failure. | Best-effort. |
| `size_t umf_asm_encode(...)` | Encode one instruction. | 0 + message for unsupported. | Fail-closed. |
| `size_t umf_asm_make_jmp(uint64_t at, uint64_t dest, ...)` | 5- or 14-byte absolute jump. | 0 if cap too small. | Fail-closed. |
| CT import (internal) | Parse the supported subset. | Refuse the whole table on malformed XML. | Fail-closed (transactional per plan). |

## B.9 Lua — `src/sandbox/`

| Function | Contract | Failure | Policy |
|---|---|---|---|
| `void umf_lua_setup_api(lua_State*, UmfMod*)` | Register the restricted API. | Must not expose forbidden libs. | Fail-closed. |
| `bool umf_lua_run_string(lua_State*, const char*)` | Run a chunk and surface errors. | false + Lua error; never host crash. | Fail-closed. |
| `l_umf_hook` / `l_umf_call_original` | Install/call a hook. | Lua error on bad target. | Fail-closed. |
| `l_read_bytes` / `l_write_bytes` / `l_nop` / `l_protect` | Guarded memory ops. | Return false/nil on refusal. | Fail-closed for writes. |
| `l_alloc` / `l_free` / `l_detour` | Cave allocation/detour. | Refuse if out of rel32 range. | Fail-closed. |
| reload watcher (internal) | Reload on file change. | Keep previous script on syntax error. | Fail-closed. |

## B.10 IPC / mods / overlays / discovery / mitigations / util

| Function | Contract | Failure | Policy |
|---|---|---|---|
| `umf_ipc` dispatch (internal) | Parse a full framed request, then dispatch. | Reject oversize/partial; explicit allowlist. | Fail-closed (security boundary). |
| manifest parse (internal) | Parse a flat JSON object. | Refuse malformed. | Fail-closed. |
| `umf_mod_loader` load/unload (internal) | Call `umf_mod_init`/`shutdown`. | Unload only after callbacks drained. **UNVERIFIED-2026-12-01**. | Fail-closed. |
| DX11 present hook (internal) | Draw overlay; never break the device. | Silently disable on failure. | Best-effort (must fail silent). |
| GDI overlay (internal) | Draw layered window. | Destroy window on unload. | Best-effort. |
| `umf_discovery` RTTI walk (internal) | Resolve names/vtables through guarded reads. | Refuse inconsistent structures. | Fail-closed. |
| `umf_detect_all_mitigations`; `umf_can_write_code_page`; `umf_viable_strategies` | Report state/strategy. | Conservative: unknown ⇒ not viable. | Fail-closed. |
| `umf_log_write` | Thread-safe logging. | Drop on failure; never block forever. | Best-effort. |
| crash filter (internal) | Persist a dump. | Best-effort; no allocation recursion. | Best-effort. |
| `umf_arch_*` | Report arch/capabilities. | Unknown ≠ x64. | Fail-closed. |
| `umf_get_windows_version` / `umf_check_minimum_version` | Version gate. | false on query failure. | Fail-closed. |
| launcher helpers | Request elevation explicitly. | No implicit elevation. | Fail-closed. |

---

## B.11 Functions that must never be "simplified"

- `umf_freeze_all_threads` / `umf_resume_all_threads` — counted increments.
- `umf_hook_hwbp` / `umf_unhook_hwbp` — DR slot provenance.
- `umf_aob_scan` when used for code — uniqueness must be enforced by the caller
  (tool does; engine API does not).
- Anything in `umf_ipc` — hostile input boundary.
- The Lua write/detour path — every mutation must stay behind `prot_write`.
