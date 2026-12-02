# Appendix A — `src/` per-file deep dive

This appendix contains the nine-part entry for every file under `src/`, as
required by §6.17 of `handoff3.md`. Internal implementation details are described
from each file's header comment, exported API (`include/umf/umf.h`), and the
statements in `IMPLEMENTATION_PLAN.md`. Where a behaviour was **not** re-read line
by line on 2026-12-01 it is marked **UNVERIFIED-2026-12-01**; that is a documentation
gap, not evidence of a defect.

Severity scale: CRITICAL / HIGH / MEDIUM / LOW.

---

## A.1 `src/core/hooks/umf_hook_registry.c` (315 lines)

- **Path and role.** §HOOK registry + function resolution; the single source of
  truth for "what is hooked where".
- **Contains.** `umf_hook_registry_init`, `_find`, `_create`, `umf_register_hook`,
  `_ex`, `_addr`, `umf_hook_list`, `umf_rebuild_target_chain`,
  `umf_select_strategy`, `umf_registry_on_module_unload`, queue enable/disable,
  `umf_apply_pending_batch`.
- **Why.** Hooks must be discoverable, re-targetable after module reload, and
  serialized so two hooks never race on the same address.
- **Can.** Resolve by DLL+name or address, choose a strategy by mitigation
  state, rebuild a chain, and invalidate on module unload.
- **Must never.** Hand out a target pointer that outlives its module, or apply a
  queued batch non-atomically when a prerequisite fails.
- **Weaknesses.** **MEDIUM** — SRWLOCK-protected global registry; the plan notes
  the batch does not supply checked owner-scoped timer installation. Evidence:
  `IMPLEMENTATION_PLAN.md` "Do not infer facilities from their names".
- **Why.** A caller that assumes atomic timer ownership would get partial hooks.
- **Improve.** Add an explicit batch result (`applied/rolled-back`) and a
  per-target owner token.
- **Best approach.** Keep one registry; make every mutation return a
  transaction result.
- **Tests.** `tests/test_hook_inline.c`, `test_iat.c`, `test_vtable.c`,
  `test_eat.c`, `test_hwbp.c`, `test_xfg.c` (STALE suite totals).

## A.2 `src/core/hooks/umf_hook_batch.c` (378 lines)

- **Role.** Two-phase (prepare/apply) batched enable/disable.
- **Contains.** Prepare (allocate trampoline, relocate) then apply, so a failure
  in prepare leaves nothing installed.
- **Why.** Installing several hooks that depend on each other must not leave a
  half-patched chain.
- **Can.** Prepare N hooks, apply them together, roll back on failure.
- **Must never.** Apply a subset and report success.
- **Weaknesses.** **MEDIUM** — owner-scoped timer install is absent (plan).
- **Why.** Callers may expect a capability the batch does not have.
- **Improve.** Explicit `UmfBatchResult` with per-hook status.
- **Best approach.** Keep the split; forbid direct installs outside a batch.
- **Tests.** Covered by the hook suites above.

## A.3 `src/core/hooks/umf_trampoline_builder.c` (245 lines)

- **Role.** Zydis-backed instruction relocator: steal target prologue bytes,
  fix relative branches, emit the trampoline.
- **Contains.** `umf_disassemble_prologue_length`, `umf_build_trampoline_code`.
- **Why.** Inline hooks must preserve the stolen instructions somewhere legal.
- **Can.** Measure a prologue, relocate relative control flow, build code.
- **Must never.** Split an instruction, or copy a relative branch without
  rebasing its displacement.
- **Weaknesses.** **HIGH** — relocation is inherently ISA-specific; the plan
  requires "wider verified relocation/ISA forms without removing fail-closed
  behavior". Evidence: admission plan row E and the auto-asm `verify_leaf_cave`
  gate. A silently unsupported encoding is the classic crash.
- **Why.** A wrong relocated branch corrupts control flow in the target.
- **Improve.** Add a decode/execute matrix per admitted form (plan E exit).
- **Best approach.** Enumerate admitted forms; refuse everything else.
- **Tests.** `tests/test_hook_inline.c`, `tests/test_asm.c`.

## A.4 `src/core/hooks/umf_trampoline_pool.c` (313 lines)

- **Role.** Proximity-aware trampoline allocator (linked-list blocks).
- **Contains.** `umf_trampoline_pool_init/destroy`, `_allocate_near`,
  `_release`, `umf_trampoline_finalize`, `umf_trampoline_gc`.
- **Why.** A rel32 jump needs memory within ±2 GB; a naive `VirtualAlloc` does
  not guarantee that.
- **Can.** Allocate near a target, recycle slots, finalize.
- **Must never.** Hand out a slot twice or free a block another hook references.
- **Weaknesses.** **MEDIUM** — pool lifetime and hook lifetime are coupled; a
  premature `destroy` is use-after-free. **UNVERIFIED-2026-12-01** for exact
  refcount semantics.
- **Why.** Pool teardown while hooks live crashes the host.
- **Improve.** Reference-count slots per hook; forbid destroy with live slots.
- **Best approach.** Pool outlives all hooks by construction.
- **Tests.** `tests/test_trampoline_pool.c`.

## A.5 `src/core/hooks/umf_unwind.c` (79 lines)

- **Role.** Register unwind metadata for trampolines (x64 table-based EH).
- **Contains.** `umf_register_unwind_info`, `umf_unregister_unwind_info`.
- **Why.** Without unwind info, an exception thrown through a trampoline
  unwinds incorrectly and corrupts the stack walk.
- **Must never.** Leave stale RUNTIME_FUNCTION entries after freeing code.
- **Weaknesses.** **MEDIUM** — must be paired exactly with free; a missed
  unregister leaves dangling metadata. **UNVERIFIED-2026-12-01** for the exact
  pairing guarantee.
- **Why.** Dangling unwind info crashes during exception dispatch.
- **Improve.** Tie registration to the trampoline's own lifetime object.
- **Best approach.** RAII-style ownership.
- **Tests.** Indirect via hook suites.

## A.6 `src/core/hooks/umf_thread_freezer.c` (82 lines)

- **Role.** Freeze/resume all threads around install/uninstall.
- **Contains.** `umf_freeze_all_threads`, `umf_resume_all_threads`,
  `umf_any_thread_in_range`.
- **Why.** Patching code while another thread executes it is a race.
- **Must never.** Resume a thread it did not suspend, or skip a failed suspend
  silently (the plan explicitly rejects a best-effort freezer).
- **Weaknesses.** **HIGH** — this is the engine-side analogue of the exact
  problem A3 solves in the tool; the plan states a "best-effort freezer that
  skips failures or only checks RIP does not satisfy" the milestone. Evidence:
  `IMPLEMENTATION_PLAN.md` A3 acceptance.
- **Why.** A skipped thread can execute half-written bytes.
- **Improve.** Counted increments, per-thread success, `in_range` checks, and
  refusal on any failure.
- **Best approach.** Never install without a complete freeze or a verified
  alternative.
- **Tests.** Covered indirectly by hook tests; no dedicated freezer test target
  (gap).

## A.7 `src/core/hooks/umf_iat.c` (282 lines)

- **Role.** Import Address Table hooking + GetProcAddress fallback.
- **Contains.** `umf_find_iat_entry`, `umf_hook_iat`, `umf_unhook_iat`,
  `umf_install_getprocaddress_hook`.
- **Why.** Many hooks target imported Win32/C++ functions.
- **Must never.** Write to a protected page without restoring protection, or
  hook a module that is unloading.
- **Weaknesses.** **MEDIUM** — GetProcAddress hooking changes global resolution
  behaviour and can affect unrelated callers. **UNVERIFIED-2026-12-01**.
- **Why.** Broad behavioural change is hard to undo exactly.
- **Improve.** Scope the fallback to a declared module set.
- **Best approach.** Prefer IAT slots; fallback only when explicitly requested.
- **Tests.** `tests/test_iat.c`.

## A.8 `src/core/hooks/umf_eat.c` (157 lines)

- **Role.** Export Address Table hooking (rewrite 32-bit export RVA).
- **Contains.** `umf_hook_eat`, `umf_unhook_eat`.
- **Why.** Some targets call exports internally, bypassing the IAT.
- **Must never.** Corrupt the export directory or leave a forwarder dangling.
- **Weaknesses.** **MEDIUM** — modifies module metadata; any parser (including
  the tool's `module_exports`) sees the hook. **UNVERIFIED-2026-12-01**.
- **Why.** Metadata mutation can confuse other tools.
- **Improve.** Record the original RVA and verify before restore.
- **Best approach.** Minimal, reversible EAT writes only.
- **Tests.** `tests/test_eat.c`.

## A.9 `src/core/hooks/umf_vtable.c` (61 lines)

- **Role.** C++ virtual-method hooking.
- **Contains.** `umf_hook_vtable`, `umf_hook_vtable_object`,
  `umf_unhook_vtable`.
- **Why.** Some methods are only reachable virtually.
- **Must never.** Modify a shared vtable that other objects use without saying so.
- **Weaknesses.** **MEDIUM** — global vtable edit affects every instance;
  **UNVERIFIED-2026-12-01** for per-object support depth.
- **Why.** Unexpected global behaviour change.
- **Improve.** Prefer per-object vtables where the ABI allows.
- **Best approach.** Document scope per call.
- **Tests.** `tests/test_vtable.c`.

## A.10 `src/core/hooks/umf_hwbp.c` (200 lines)

- **Role.** Hardware-breakpoint hooking via DR0-DR3 + VEH.
- **Contains.** `umf_hook_hwbp`, `umf_unhook_hwbp`, `umf_hwbp_enter_original`.
- **Why.** Works without modifying code bytes; useful for read/write watchpoints.
- **Must never.** Steal a DR slot another owner uses, or swallow an application
  `#DB` it did not cause.
- **Weaknesses.** **HIGH** — exactly the same provenance problem as the tool's
  watch (§9): distinguishing "our slot" from "application single-step" is what
  prevents `STATUS_SINGLE_STEP`. **UNVERIFIED-2026-12-01** whether this file has
  the same forwarding hole.
- **Why.** Same crash class; worth auditing with the §9 fix.
- **Improve.** Per-slot owner tagging + DR6.Bn provenance.
- **Best approach.** One DR ownership registry for both tool and engine.
- **Tests.** `tests/test_hwbp.c`.

## A.11 `src/core/hooks/umf_xfg.c` (81 lines)

- **Role.** XFG/CET detection + hash handling (`/guard:xfg`).
- **Contains.** `umf_module_has_xfg`, `umf_xfg_copy_hash`.
- **Why.** Indirect-call protection rejects an untyped call target.
- **Must never.** Claim XFG support when the hash was not copied.
- **Weaknesses.** **LOW** — detection is straightforward; support is narrow.
- **Why.** A false positive leads to a call that faults.
- **Improve.** Return explicit "supported/unsupported" per target.
- **Best approach.** Refuse rather than guess.
- **Tests.** `tests/test_xfg.c`.

## A.12 `src/core/hooks/umf_profiler.c` (157 lines)

- **Role.** Per-hook call counts + timing.
- **Contains.** `umf_prof_*` family.
- **Why.** Observability for hook overhead.
- **Must never.** Claim to sample hook arguments (plan: "profiler timings are
  not argument samples").
- **Weaknesses.** **MEDIUM** — naming can mislead; no argument capture.
- **Why.** Users may infer data that is not there.
- **Improve.** Rename/document; add a separate argument-sampling API (Phase F3).
- **Best approach.** Keep counters cheap and independent.
- **Tests.** `tests/test_profiler.c`.

## A.13 `src/core/hooks/umf_dll_watchdog.c` (102 lines)

- **Role.** Module load/unload notifications.
- **Contains.** `umf_dll_watchdog_start/stop`, registry unload hook.
- **Why.** Hooks must be dropped when their module unloads.
- **Must never.** Keep a target pointing into a freed module.
- **Weaknesses.** **MEDIUM** — notification gaps (e.g. manual mapping) are not
  covered. **UNVERIFIED-2026-12-01**.
- **Why.** Dangling hook target = crash.
- **Improve.** Verify target module still mapped before every dispatch.
- **Best approach.** Defense in depth: watchdog + per-call validation.
- **Tests.** `tests/test_dll_watchdog.c`.

---

## A.14 `src/mem/umf_mem.c` (110 lines)

- **Path and role.** §MEM: capability-gated, fault-guarded memory access; the
  foundation for scanner, trainer values and CT tables.
- **Contains.** `umf_mem_set_owner`, `umf_mem_read` and the guarded access
  primitives used by `umf_scan.c`/`umf_aob.c`.
- **Why.** A scanner that dereferences a bad address faults the host; this layer
  converts faults into "unreadable".
- **Can.** Read with capability/owner gating and fault recovery.
- **Must never.** Fault the host on a bad target address, or bypass the owner
  gate.
- **Weaknesses.** **MEDIUM** — fault-guard design limits throughput (SEH per
  read). **UNVERIFIED-2026-12-01** for the exact fast path.
- **Why.** Speed vs. safety trade-off; a "fast path" that skips the guard would
  reintroduce host crashes.
- **Improve.** Batch reads with one guard per region.
- **Best approach.** Keep the guard; optimise by region, not by skipping checks.
- **Tests.** `tests/test_mem.c`.

## A.15 `src/mem/umf_scan.c` (153 lines)

- **Path and role.** §SCAN: value scanner (first/next).
- **Contains.** First/next scan over committed regions using `umf_mem`.
- **Why.** Core trainer feature.
- **Can.** Find a value, refine it.
- **Must never.** Collapse 64-bit integers through floating point, or claim a
  cancellation contract it does not have.
- **Weaknesses.** **MEDIUM/HIGH** — the plan states explicitly: "the runtime
  scanner currently has no cancel/status/history contract and collapses i64
  through double". Evidence: `IMPLEMENTATION_PLAN.md`, "Do not infer facilities
  from their names". **UNVERIFIED-2026-12-01** whether this changed.
- **Why.** Precision loss produces wrong addresses; no cancel means an
  uninterruptible UI-blocking scan.
- **Improve.** Typed integer compare path; job object with cancel/status.
- **Best approach.** One predicate implementation shared with the tool's
  scanner, tested for identical results.
- **Tests.** `tests/test_scan.c`.

## A.16 `src/mem/umf_aob.c` (194 lines)

- **Path and role.** §AOB: byte-pattern scanning with wildcards.
- **Contains.** `umf_aob_scan`, `umf_aob_scan_range`, `umf_aob_scan_all`.
- **Why.** Signatures survive module rebuilds better than absolute addresses.
- **Can.** Scan a module or a range; return first or all.
- **Must never.** Return a match outside the declared module/range.
- **Weaknesses.** **MEDIUM** — uniqueness is the caller's responsibility here;
  the tool's `aob_find_code_site` enforces it, the engine API does not.
- **Why.** A generic signature silently resolves to the wrong site.
- **Improve.** Add an explicit `require_unique` variant.
- **Best approach.** Make uniqueness the default for code sites.
- **Tests.** `tests/test_aob.c`.

## A.17 `src/mem/umf_asm.c` (844 lines)

- **Path and role.** The self-contained x64 encoder behind `umf_asm_encode`.
- **Contains.** Instruction encoders for the practical trainer subset, fixed-size
  rel32 branches, `umf_asm_make_jmp`, `umf_asm_jmp_len`.
- **Why.** The tool, the runtime and the standalone trainer must encode code
  without linking an external assembler; a fixed-size branch model makes a
  two-pass assembler trivial.
- **Can.** Encode instructions, build 5- or 14-byte absolute jumps.
- **Must never.** Emit bytes for an unsupported form (returns 0 + message), or
  choose a variable-length branch encoding.
- **Weaknesses.** **MEDIUM** — coverage is deliberately partial; every new form
  needs a decode-and-execute test (plan E).
- **Why.** A wrong encoding is a silent target crash.
- **Improve.** Grow the admitted form list with Zydis round-trip + execution
  regressions per form.
- **Best approach.** Refuse unknown forms forever; never "best guess".
- **Tests.** `tests/test_asm.c` (STALE 168) round-trips against Zydis.

## A.18 `src/mem/umf_ct.c` (212 lines)

- **Path and role.** §CT: partial Cheat Engine `.CT` import.
- **Contains.** A bounded XML reader for the supported subset.
- **Why.** Users have existing CT tables.
- **Can.** Import the declared subset.
- **Must never.** Auto-execute unsupported AA/Lua from a table, or claim full CE
  compatibility (plan F6).
- **Weaknesses.** **MEDIUM** — the model lacks pointer/group/script storage
  (plan). **UNVERIFIED-2026-12-01**.
- **Why.** A table that imports "successfully" but drops structures misleads.
- **Improve.** Surface unsupported records visibly; never silently drop.
- **Best approach.** Transactional import with an explicit unsupported list.
- **Tests.** `tests/test_ct.c`.

---

## A.19 `src/sandbox/umf_lua_sandbox.c` (231 lines)

- **Path and role.** Lua 5.4 sandbox.
- **Contains.** Removes `os`, `io`, `debug`, `package`, `ffi`, `coroutine`;
  replaces file/system access with safe stubs.
- **Why.** Mods must not be able to touch the filesystem or escape the VM.
- **Can.** Run scripts with a restricted global table.
- **Must never.** Leave a path to `os.execute`, raw `load`, or the C debug API.
- **Weaknesses.** **MEDIUM** — sandbox escapes are subtle; a new library
  registration can reopen one. **UNVERIFIED-2026-12-01** for the exact allowlist.
- **Why.** One escape defeats the sandbox.
- **Improve.** Centralize library registration; assert the forbidden set is
  absent in a test.
- **Best approach.** Whitelist, never blacklist.
- **Tests.** `tests/test_lua_hook.c`, `tests/test_lua_reload.c`.

## A.20 `src/sandbox/umf_lua_hook.c` (548 lines)

- **Path and role.** Lua↔C hook bridge.
- **Contains.** `l_umf_hook` (:159), `l_umf_call_original` (:227),
  `l_read_bytes` (:314), `l_write_bytes` (:326), `l_alloc` (:413),
  `l_detour` (:467), `prot_write` (:276), `umf_lua_setup_api` (:492),
  `umf_lua_run_string` (:536).
- **Why.** Lets a script install and manage hooks with the engine's ownership
  rules.
- **Can.** Hook a function, call the original, read/write memory, allocate a cave,
  detour.
- **Must never.** Patch without protection restore, or keep a Lua callback alive
  across VM teardown.
- **Weaknesses.** **HIGH** — callback lifetime across reload/unload is the known
  hard case ("the persistent eval VM does not own safe callback reload/unload",
  plan F1/F2). **UNVERIFIED-2026-12-01**.
- **Why.** A stale callback pointer after reload = arbitrary code execution at a
  freed address.
- **Improve.** Generation-stamped callbacks; drain before unload.
- **Best approach.** Callback registry owned by the VM, verified on dispatch.
- **Tests.** `tests/test_lua_hook.c`.

## A.21 `src/sandbox/umf_lua_reload.c` (145 lines)

- **Path and role.** Fail-safe hot reload of one `.lua` file.
- **Contains.** Watch by last-write time + size; reload on change.
- **Why.** Iteration speed without restarting the target.
- **Can.** Detect change and reload.
- **Must never.** Reload mid-callback, or lose the previous script on a syntax
  error.
- **Weaknesses.** **MEDIUM** — reload during an active callback can invalidate a
  running closure. **UNVERIFIED-2026-12-01**.
- **Why.** Mid-callback reload corrupts the VM stack.
- **Improve.** Defer reload to a safe point.
- **Best approach.** Queue reload; apply between callbacks.
- **Tests.** `tests/test_lua_reload.c`.

---

## A.22 `src/ipc/umf_ipc.c` (367 lines)

- **Path and role.** JSON-RPC 2.0 server over `\\.\pipe\umf-studio-<pid>`.
- **Contains.** Named-pipe accept/read/dispatch/write, log notifications.
- **Why.** The only control surface between Studio and the runtime.
- **Can.** Serve requests, stream logs.
- **Must never.** Execute a truncated request prefix, or allow a method that
  bypasses ownership.
- **Weaknesses.** **HIGH** — this is a security boundary. The plan requires
  "oversize requests never execute truncated prefixes" (F1). **UNVERIFIED-2026-12-01**
  for the exact size check.
- **Why.** A partial request interpreted as valid can perform an unintended
  mutation.
- **Improve.** Framed length + reject-on-overflow; explicit method allowlist.
- **Best approach.** Treat every byte from the pipe as hostile.
- **Tests.** `tests/test_ipc.c`.

---

## A.23 `src/mods/umf_manifest.c` (245 lines)

- **Path and role.** §MOD: minimal flat JSON manifest parser.
- **Contains.** String/number/array-of-string parsing with bounds.
- **Why.** Mods need declarative metadata.
- **Can.** Parse the supported flat object.
- **Must never.** Accept malformed JSON as valid, or recurse unboundedly.
- **Weaknesses.** **LOW** — deliberately minimal; nested objects unsupported.
- **Why.** Silent misparse of an unsupported manifest.
- **Improve.** Explicit "unsupported key" reporting.
- **Best approach.** Refuse rather than ignore unknown shapes.
- **Tests.** `tests/test_manifest.c`.

## A.24 `src/mods/umf_mod_loader.c` (283 lines)

- **Path and role.** §MOD: native mod registry + loader.
- **Contains.** Load DLLs exporting `umf_mod_init`/`umf_mod_shutdown`.
- **Why.** Allow native extensions.
- **Can.** Load/unload native mods.
- **Must never.** Act as a security sandbox (plan: "Native mods are not a
  security sandbox"), or load Lua manifests (plan: "the native mod loader
  rejects Lua manifests").
- **Weaknesses.** **MEDIUM** — user-visible expectation mismatch.
- **Why.** A user may assume sandboxing where none exists.
- **Improve.** Explicit capability warning in the manifest/UI.
- **Best approach.** Document trust model; keep it advisory.
- **Tests.** `tests/test_mod_loader.c`.

## A.25 `src/overlay/umf_overlay_dx11.cpp` (234 lines)

- **Path and role.** §OVERLAY: in-target ImGui D3D11 overlay.
- **Contains.** Device/swapchain hook, ImGui init, frame draw.
- **Why.** In-game UI without an external window.
- **Can.** Draw over a D3D11 app.
- **Must never.** Break the app's device on failure (must fail silent), or hook
  a device it cannot restore.
- **Weaknesses.** **MEDIUM** — present-hook lifetime; device reset handling.
  **UNVERIFIED-2026-12-01**.
- **Why.** A broken present hook crashes the app.
- **Improve.** Test device-lost/recreate paths.
- **Best approach.** Minimal hook, full teardown on any error.
- **Tests.** `tests/test_overlay_dx11.cpp`.

## A.26 `src/overlay/umf_overlay_gdi.c` (321 lines)

- **Path and role.** §OVERLAYGDI: layered-window GDI overlay (non-D3D fallback).
- **Contains.** Transparent click-through top-most window + GDI drawing.
- **Why.** Targets without D3D11.
- **Can.** Draw a simple overlay.
- **Must never.** Capture input or fail to destroy the window on unload.
- **Weaknesses.** **LOW/MEDIUM** — visual fidelity and DPI handling.
- **Why.** Cosmetic and lifetime issues, not corruption.
- **Improve.** DPI-aware sizing; explicit destroy on shutdown.
- **Best approach.** Fallback only.
- **Tests.** `tests/test_gdi_overlay.c`.

## A.27 `src/proxy/umf_proxy.c` (188 lines)

- **Path and role.** §PROXY: proxy/forwarder DLL generator.
- **Contains.** Reads a DLL's exports and emits forwarders.
- **Why.** Lets a drop-in proxy load the runtime.
- **Can.** Generate forwarder source/data.
- **Must never.** Generate a forwarder for an export it could not parse.
- **Weaknesses.** **LOW** — the plan explicitly separates distribution/trust.
- **Why.** A wrong forwarder is a load failure, not corruption.
- **Improve.** Validate round-trip of generated forwarders.
- **Best approach.** Generate only from verified export tables.
- **Tests.** `tests/test_proxy.c`.

## A.28 `src/discovery/umf_discovery.c` (325 lines)

- **Path and role.** §DISCOVERY: RTTI/vtable scanner + symbol resolver.
- **Contains.** RTTI walk, vtable discovery, symbol resolution.
- **Why.** Puts names on raw addresses (struct dissector input).
- **Can.** Find class names/vtables.
- **Must never.** Fault on malformed RTTI, or trust a class name as an address.
- **Weaknesses.** **MEDIUM** — malformed/optimized RTTI is common; robustness
  depends on guarded reads. **UNVERIFIED-2026-12-01**.
- **Why.** A crash during analysis is a host fault.
- **Improve.** Bound every structure walk; refuse on inconsistency.
- **Best approach.** All reads through `umf_mem`.
- **Tests.** `tests/test_discovery.cpp`.

## A.29 `src/mitigations/umf_mitigations.c` (245 lines)

- **Path and role.** Detect ACG, HVCI, CFG, CET (shadow stack + IBT).
- **Contains.** Pure query functions + `umf_can_write_code_page`,
  `umf_viable_strategies`, `umf_is_endbr64`, `umf_pe_has_cet_compat`.
- **Why.** Strategy selection must know what the target permits.
- **Can.** Report mitigation state and viable hook strategies.
- **Must never.** Mutate anything (pure queries), or report "writable" without
  evidence.
- **Weaknesses.** **LOW** — detection is best-effort by nature.
- **Why.** A wrong "viable" answer leads to a failing install, which is refused.
- **Improve.** Return confidence per mitigation.
- **Best approach.** Detect → select → verify at install time.
- **Tests.** `tests/test_mitigations.c`.

## A.30 `src/launcher/umf_launcher.c` (70 lines)

- **Path and role.** §LAUNCH: minimal elevated launcher front-end.
- **Contains.** Launcher-side helpers (`umf_launch.c`) demo.
- **Why.** Some targets need elevation.
- **Can.** Start a target with helpers.
- **Must never.** Elevate silently or persist.
- **Weaknesses.** **LOW** — demo-grade front-end.
- **Why.** Predictable privilege behaviour.
- **Improve.** Explicit consent prompt.
- **Best approach.** Keep it minimal; elevation is user-initiated.
- **Tests.** `tests/test_launch.c`.

## A.31 `src/umf_init.c` (91 lines)

- **Path and role.** Framework lifecycle + shared runtime state.
- **Contains.** Process-global init/shutdown of the two shared objects.
- **Why.** One owner for global state.
- **Can.** Initialize and tear down the runtime.
- **Must never.** Initialize twice, or tear down while hooks exist.
- **Weaknesses.** **MEDIUM** — global lifetime vs. hook/callback lifetime.
  **UNVERIFIED-2026-12-01**.
- **Why.** Teardown ordering is the classic shutdown crash.
- **Improve.** Dependency-ordered shutdown with explicit refcounts.
- **Best approach.** Shutdown in reverse of init.
- **Tests.** Indirect across suites.

## A.32 `src/util/umf_log.c` (263 lines)

- **Path and role.** Thread-safe file + debug-output logger.
- **Contains.** `umf_log_init/shutdown/set_level/write`, rotation, JSON mode.
- **Why.** Diagnostics without a debugger.
- **Can.** Rotate, format JSON, filter by level.
- **Must never.** Deadlock under SRWLOCK, or write unbounded data.
- **Weaknesses.** **LOW/MEDIUM** — logging from a crash handler is unsafe.
- **Why.** Re-entrancy in `umf_crash.c`.
- **Improve.** Async/best-effort crash logging.
- **Best approach.** Never allocate in the crash path.
- **Tests.** `tests/test_log.c`.

## A.33 `src/util/umf_crash.c` (122 lines)

- **Path and role.** §CRASH: unhandled-exception filter, minidump, safe mode.
- **Contains.** Exception filter, dump writing, safe-mode flag.
- **Why.** A fault inside the injected framework must not be indistinguishable
  from a game crash.
- **Can.** Capture and persist a dump.
- **Must never.** Recurse into itself, or claim to recover a corrupted process.
- **Weaknesses.** **MEDIUM** — minidump on a heavily corrupted process can fail.
- **Why.** Diagnostics loss.
- **Improve.** Pre-allocate dump buffers; avoid locks in the handler.
- **Best approach.** Best-effort only, clearly labelled.
- **Tests.** `tests/test_crash.c`.

## A.34 `src/util/umf_arch.c` (103 lines)

- **Path and role.** §ARCH: architecture detection + per-arch capabilities.
- **Contains.** `umf_arch_current`, `umf_arch_of_module`, `umf_arch_name`,
  `umf_arch_is_emulated`, `umf_arch_supported_strategies`.
- **Why.** x86 vs x64 changes what can be hooked.
- **Can.** Detect and report.
- **Must never.** Report x64 on a failed query.
- **Weaknesses.** **LOW**.
- **Why.** Wrong arch ⇒ wrong encoding.
- **Improve.** Keep fail-closed default.
- **Best approach.** Unknown is not x64.
- **Tests.** `tests/test_arch.c`.

## A.35 `src/util/umf_platform.c` (96 lines)

- **Path and role.** Windows version + anti-cheat detection.
- **Contains.** `umf_get_windows_version` (RtlGetVersion),
  `umf_check_minimum_version` (Win10 1709+), `umf_check_anticheat`.
- **Why.** Behaviour depends on OS features; AC detection is awareness/refusal.
- **Can.** Report version and AC presence.
- **Must never.** Bypass or evade AC.
- **Weaknesses.** **LOW** — detection lists age.
- **Why.** False negatives are possible.
- **Improve.** Refresh signatures; document limitations.
- **Best approach.** Refuse, never evade.
- **Tests.** `tests/test_mitigations.c` (shared).

## A.36 `src/util/umf_launch.c` (89 lines)

- **Path and role.** §LAUNCH: launcher privilege + AV helpers.
- **Contains.** Elevation helpers; runtime needs no admin itself.
- **Why.** Some targets require elevation to open.
- **Can.** Request elevation explicitly.
- **Must never.** Elevate implicitly.
- **Weaknesses.** **LOW**.
- **Why.** Privilege must be user-visible.
- **Improve.** Explicit consent.
- **Best approach.** Keep as a helper, not a default.
- **Tests.** `tests/test_launch.c`.
