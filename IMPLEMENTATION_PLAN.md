# Hexforge Implementation Plan

Started: 2026-10-25. Latest verification: 2026-12-01. Starting checkpoint: `9f0212f`.
Current status/resume gate: `handoff2.md`. Consolidated Phases A-F: `HANDOFF.md`.

> **2026-12-01 status:** the debugger watch-release state machine was repaired;
> synthetic controller 402/0, patch admission 432/0, model-only injection 151/0,
> all 14 declared Debug targets build. The owned native debugger fixture still
> reports 4 failures rooted in a missing pre-attach debug-register baseline, so
> the A3 gates below are still open. Engine/encoder/elevated-GUI totals quoted
> later in this file are historical and were not re-run. See TEST_REPORT Phase 36.

## Execution Contract

- Preserve the external tool, standalone trainer, injected runtime, shared encoder,
  existing file formats, and their dependency boundaries.
- Do not replace a planned capability with a weaker workaround because of an
  environment limitation. Explain any necessary core or scope change before editing.
- Implement safety before expanding power. Make the smallest complete change for
  each milestone, with tests for its failure paths as well as its successful path.
- Do not erase failed undo/allocation ownership, silently truncate input, or treat
  readable memory as proof of the intended object or game version.
- Keep historical test reports and unrelated working-tree changes intact.
- Continue the phases in order without committing or pushing unless explicitly
  requested by the owner. Do not treat "continue" as Git publication permission.
- Automated checks and manual game/UI validation are separate evidence. Never
  promote an unexecuted manual row to PASS.

## Verified Baseline

The current cached Debug configuration works without a dependency installation or
core change. The full build and engine baseline were rerun before implementation;
the handoff/existing tool report supplied the 101-check baseline. Final tool
verification below uses an explicitly awaited elevated process, not a returned
GUI launch or an old report.

| Check | Result |
|---|---|
| `cmake --build build --config Debug` | All 8 targets built |
| `build\Debug\umf_test.exe` | 546 checks, 0 failed |
| Existing tool baseline | 101 checks, 0 failed; latest suite verified below |

The installed packages and Debug Lua selection are not proof that a clean-machine
or Release configuration works. Provision those configurations separately rather
than silently changing the project's dependencies.

## Execution Progress

Phase A1, A2 input/typed-write and backend recovery, Phase 34 exact scanning and
the Phase 35 conservative published-cave lifetime tranche are implemented and
verified in the working tree. Full A3 stop/site admission remains pending. The
dependency boundaries, saved formats and normal UAC requirement remain intact.
Changes have not been committed or pushed.

| Gate | Latest Observed Result |
|---|---|
| Full Debug build | All 9 targets built (8 existing plus the data-test harness) |
| Full engine suite | 569 checks, 0 failed |
| Focused encoder suite | 168 checks, 0 failed |
| Headless shared-data/backend suite | 716 checks, 0 failed |
| Elevated tool self-test | 1,245 checks, 0 failed; actual process exit code 0 |
| Diff whitespace check | Passed |

The independent review's signed-symbol and spaced/case-insensitive data-list
findings were fixed and tested by executing controlled scratch functions. A new
failed-release fixture initially asserted because Windows accepted its unaligned
release address; the fixture now uses a deterministic refused base and guards its
record access. The self-test writes each result immediately, so an interrupted
run cannot leave an old successful report masquerading as the latest result.

The A2 input tranche adds 450 tool checks: 113 shared-data cases and 337 UI/state
cases. The headless executable runs the same 113 shared cases independently; do
not count those twice as unique regressions.

Trainer/overlay/map/layout loads publish only complete validated state. Scalar
edits retain exact integer/float bytes; Struct edits use captured PID/type/address
and declared widths. Editor imports never shorten a valid stored script. File
saves stage complete data and publish by one same-directory rename. Loaded table
targets remain separate from the current attachment; mismatched automatic/manual
writes pause, and empty incoming metadata clears the preceding table's branding.

A2 backend protection/cache recovery is now implemented and verified (230 further
checks: 221 fault-model cases, eight native RX/RO-page cases and one CFG-bitmap
regression). The headless 343 are included in the tool's 839, not extra unique
coverage. Normal cleanup/switch/close APIs retain failed ownership and distinguish
confirmed process exit from an unknown query. Exceptional destruction retains
already-allocated recovery state, accessible by explicit recovery IDs.

Phase 35 adds 143 shared checks and nine additional tool/UI-helper checks over
Phase 34. Potentially published caves move into exact-held-process lifetime
ownership after undo/rollback instead of being freed. Raw Target writes/frees,
busy collectors, removal/load and fallible close/switch preserve that ownership.
RecoveryPending is separate from Applied/Freeze, and stale NOP/script sessions
cannot report successful activation or discharge another session's undo.

Full A3, A4 and Phases B-F remain pending. Live-thread quiescence, independent
instruction-site admission, remote mapping ABA proof and manual game/UI validation
are not established. Filesystem and arbitrary target fault coverage remain broader
testing work. Headless/tool and encoder/engine executions overlap; never sum them
as unique coverage.

## Phase A: Reliability Gate

### A1. Validated Patch Transactions (First Implementation)

Keep `autoasm.cpp` and the encoder dependency-free and shared by tool and runner.

- Check numeric parsing and expression/address arithmetic for overflow, underflow,
  division by zero, and invalid tokens while preserving documented number rules.
- Reject embedded NUL/truncated encoder input. Bound source to 1 MiB, expanded
  lines to 65,536, and aggregate cave reservations to 64 MiB; retain the existing
  16 MiB per-cave limit. These are explicit safety budgets, not dependency or
  feature substitutions; the current editor remains 64 KiB.
- Validate instruction/segment ranges before writes. Refuse intra-script overlaps,
  partial cave intersections, and writes outside declared allocation bounds, even
  when Windows page rounding happens to make the address writable.
- Treat active allocations as owned ranges, not only the patched entry points.
- Use the same active trainer-script ownership when checking Auto Asm and other
  patch sources; close the trainer-to-Auto-Asm overlap gap.
- Check cave initialization and preserve retryable ownership on failed cleanup.
- Test exact boundaries, adjacent/nonoverlapping patches, cross-owner conflicts,
  unchanged target bytes after rejection, successful rollback, and cleanup retry.

Acceptance: invalid plans never modify the target site; accepted scripts still
assemble/apply/revert through the shared pipeline; deterministic regressions pass;
all Debug targets and both existing test suites remain green.

### A2. Transactional Inputs And Typed Writes

- Harden HXFTRN1/2 length arithmetic, complete reads, and output publication.
- Parse `.hexforge`, `.ptrmap`, and `.hxs` into temporary state with complete token
  validation and explicit resource budgets. Publish only on complete success.
- Preserve legacy trailing fields, escaped scripts, named struct types, and each
  existing signed-hop encoding; do not redesign formats as a shortcut.
- Prevent silent script-editor truncation and false-positive save success.
- Route Scanner/Watch/Struct writes through exact checked conversions, including
  int64, booleans, pointer hex, complete vectors, and declared string lengths.
- Preserve each affected region's original protection and outstanding cache/
  protection cleanup state. The current backend's single old-protection value
  is not a transaction for writes crossing differently protected regions.

Acceptance: corrupt/truncated/oversized input leaves prior state and memory intact;
legacy fixtures still load; invalid values never narrow or write silently.

#### A2 Backend Recovery Contract (Verified)

- Keep `write()` returning a boolean. False means bytes may have changed; byte
  undo belongs to its existing caller, not the protection/cache recovery journal.
- Preflight full committed page coverage and prepare every acquisition record
  before mutation. Preserve each page's complete original protection DWORD.
- Failed acquisition performs no byte write. Independently attempt every acquired
  protection restore and the instruction-cache flush after every attempted byte
  write, including false/short/prefix results. Retain each incomplete obligation.
- Drain previous debt before new writes, allocations, frees or attachment changes;
  never recapture temporary RWX as the original protection.
- The held process handle proves Running/Exited/QueryFailed; process enumeration
  absence, PID-name changes and exit code 259 are not interchangeable with exit.
- Detach/close becomes fallible. Ordinary window destruction is refused while
  cleanup remains owned; worker cancellation/join occurs outside Target locks.
- Stable-session read leases permit reads/scans concurrently with serialized
  writes. Avoid recursive lock acquisition and holding locks while joining.
- Use per-instance immutable operation injection and deterministic failure/retry
  models. Exceptional Target destruction must not silently erase recovery state.
- Preserve the CFG call-target bitmap during temporary executable protection
  acquisition and executable restoration using `PAGE_TARGETS_NO_UPDATE`; a saved
  protection DWORD alone cannot reconstruct that bitmap.

This contract concerns permissions/cache ownership only. It is not atomic remote
instruction patching or proof that cave code has no live/saved return paths.

### A3. Thread-Quiescent Patch Lifecycle

- Design an external-target suspension/context protocol that accounts for every
  relevant thread, reports incomplete acquisition, and resumes owned suspensions
  on every exit path.
- Validate patch-site execution boundaries and cave reachability before restore
  and reclamation, including saved return paths, not only the current RIP.
- Retain/defer cave reclamation when safety cannot be established. Retry must not
  lose undo state or free potentially reachable code.
- Test concurrent execution, threads inside caves/callees, thread creation/exit,
  target exit, partial suspension failures, and cleanup recovery.

Acceptance: no partially applied instruction stream, no reachable freed cave, and
no suspended-thread leak in controlled concurrent targets. A best-effort freezer
that skips failures or only checks RIP does not satisfy this milestone.

#### A3 Debugger-Controller Integration Gate (2026-11-19)

This gate is an implementation/verification contract, not a PASS declaration.
The inspected baseline is `9f0212f` plus the preserved Phase 31-35 working-tree
changes. Agent Manager reports no active managed worker for this repository;
that observation does not grant exclusive ownership of the shared files.

1. Reserve the exact held process before starting a debugger-affine worker. Find
   Writes and patch transactions share one reservation, including Starting,
   Stopped and RecoveryPending. Numeric PID equality is not incarnation identity.
2. Perform attach, kill-on-exit policy, waits, event continuation and detach on
   that same worker. Prepare durable recovery storage before acquisition. Failed
   cleanup must not join/destroy the last worker that owns debugger-affine debt.
3. Keep the complete outstanding DEBUG_EVENT and its exact continuation status.
   A successful event wait is the barrier; attach success, timeout, a guessed
   initial breakpoint, or an already-suspended/self-test target is not one.
   Forward unrelated exceptions rather than swallowing application breakpoints.
4. Enumerate threads with explicit completion/error results while the event is
   outstanding. Reconcile event and snapshot identities, acquire held thread
   handles, account for every suspension increment, and validate every live
   context. Unknown exit, inaccessible context and incomplete enumeration refuse
   publication. Never restore another debugger's DR registers or suspend count.
5. Admit a deliberately restricted, independently verified instruction subset.
   Establish entry provenance independently of encoder lengths, require complete
   original/installed boundaries and supported continuations, and reread expected
   bytes/module identity under the stop. Refuse unproven/mid-instruction sites,
   boundary-changing NOP padding and inline-data far detours. The shared path must
   remain Zydis/runtime-free in the standalone trainer.
6. Prepare originals, installed bytes, allocations and undo capacity before any
   publication. Keep apply, installed-byte verification, rollback and A2 page/cache
   recovery within the same stop. Torn or unverified bytes retain the barrier and
   an explicit byte-recovery owner; release retry must not resume them unchecked.
7. Attempt independent release obligations without forgetting failures. Retire
   a suspension, debug-register restore, event, attachment or owned handle only
   after its exact release succeeds, or after confirmed held-process/thread exit
   discharges the relevant remote obligation. No forced game termination.
8. Preserve Phase 35 conservative publication and retained-cave ownership. Live
   RIP checks do not prove arbitrary saved returns, fibers or callbacks absent;
   potentially published caves remain immutable/retired until exact target exit.
9. Integrate fallible stop/retry into Find Writes, AA, Trainer, Disasm and normal
   close/switch. Active and recovery-pending owners remain visible independently
   of Freeze/rtApplied. Exceptional destruction exposes targeted durable recovery.
10. Execute deterministic Nth-operation failures for acquisition, context, DR
    restore, resume, continuation, detach, close and retry; cover concurrent
    reservations, target/thread exit and unknown queries. Separately execute the
    production path on a fixture-owned external process that continuously runs
    the admitted code, creates/exits threads and exercises cave/callee returns.

Milestone evidence must include actual process exits, unchanged bytes after
refusal, verified apply/undo results, retained reachable cave bytes, exact owned
suspension/handle balance and recovery IDs surviving caller lifetime. Manual
game/UI rows stay pending; controlled native execution is not gameplay evidence.
General reclamation, arbitrary ISA/site admission and remote mapping ABA remain
separate unproven capabilities, not hidden fallbacks within the admitted subset.

#### Conservative Lifetime Prerequisite (Phase 35 Verified)

- Pre-register declared/page-rounded cave ownership before returning allocation.
- Mark matching held-process caves potentially published before every attempted
  outside byte write, including failed/zero-reported NX pointer-data exports.
- Restore entry/data bytes before release; free only unpublished allocations.
  Published allocations become Retired and stay owned until confirmed held exit.
- Enforce retained-range write/free refusal in the shared Target backend, including
  other attachments and explicit destructor/orphan recovery. A reused PID/address
  cannot make the old held process handle refer to the new incarnation.
- Include backend lifetime spans and rollback-pending originals in shared busy
  collectors independently of UI flags. Failed code undo remains RecoveryPending;
  normal close retries independent owners and does not silently destroy them.
- Verify failed publication/rollback, stale provenance, exact exit, native NX
  pointer exports, retained executable bytes and repeated process-handle balance.

Published memory intentionally accumulates until target exit, so owning close or
switch can remain refused after Disable. Immutability is enforced for shared
Target-mediated writes/frees, not arbitrary external actors or remapping. The
suspended-child pointer fixture is lifetime evidence only, not concurrent code
execution or a debugger-event barrier. Full A3 acceptance remains unsatisfied.

### A4. Script Identity And Manual Retesting

- Implement actual CE assertions and unique module-scoped AOB symbol binding.
- Keep unsupported directives/relocation forms explicitly rejected until tested.
- Extend lifecycle/undo Lua examples without guessing instruction lengths or
  preservation requirements.
- Run the pending manual rows in `TEST_REPORT.md`, especially 21.2, 22.4, 19.12,
  19.18, 21.7, and Phases 23-30, on authorized offline targets.

Acceptance: mismatched bytes/ambiguous signatures fail before patching; exact
restore and target-change behavior are verified; manual results remain factual.

## Phase B: Large Pointer Maps And Measured Scanning

- Define a versioned disk-backed index with module identity/RVA roots, explicit
  memory/disk limits, interruption recovery, and snapshot metadata.
- Add cross-session intersection against a newly identified target object, not
  merely readable endpoints. Preserve alternate graph paths.
- Move bulk revalidation off the UI thread; expose cap/truncation/cancel reasons.
- Benchmark scalar and AVX2 scans before broadening types or Next Scan. Keep
  identical predicates/results, CPU/OS guards, cancellation, and memory bounds.

Acceptance: stable paths survive repeated controlled restarts; cancel/recovery
works on oversized fixtures; measured performance and resource use are reported.

## Phase C: Debugger Depth

- Support DR0-DR3 and identify the watch that fired.
- Capture registers and unwind-aware callstacks with module/symbol context.
- Add conditional/data-value filters and explicit unsupported-target diagnostics.
- Remove hardware breakpoints and detach on every stop/error/exit path without
  terminating the target.

Acceptance: four independent watches, correct hit context, bounded unwind
fallbacks, and deterministic stop/exit cleanup in a controlled test process.

## Phase D: Focused UX And Timing

- Respect manual Log scrolling, cap stacked toasts, and audit narrow tab layouts.
- Add modifier hotkeys, press-to-bind, and conflict feedback in tool and runner.
- Parse module imports/PE sections defensively; wire real `structStep` semantics.
- Implement reversible timer scaling through existing engine hooks and Lua/UI,
  preserving monotonicity and multithread consistency.

Acceptance: no lost controls or conflicting bindings; bounded PE parsing; timing
remains monotonic across speed changes. Do not promise every game's simulation
uses the hooked clocks.

## Phase E: Struct And Disassembly Analysis

- Add C++ struct codegen with safe names, padding, offsets, and assertions.
- Add typed editable offsets/arrays/nested layouts while preserving parent state.
- Add scoped XREFs and labels/comments/bookmarks keyed by module identity + RVA.
- Implement wider verified relocation/ISA forms without removing fail-closed
  behavior for unsupported semantics.

Acceptance: generated layouts match byte offsets; navigation state survives
pointer Follow/Back; new encodings have decode and execution regressions.

## Phase F: Lua Workbench And Local Packaging

- Reuse the persistent VM for REPL/history, completion, and error navigation.
- Add structured, cancellable `umf.scan()` and visual hook argument inspection.
- Build local mod packaging and scoped previewed string replacement.
- Expand CE-table UI support without claiming full compatibility prematurely.

Acceptance: callbacks retain a valid VM, scans cancel safely, packaging validates
manifests, and preview/undo ownership is preserved.

## Dependency-Ordered Implementation Exits

The 2026-11-19 source inspection found prerequisites that existing UI/API names
do not implement. Continue in A3/A4 -> B -> C -> D -> E -> F order; prepare
independent work in parallel but do not integrate/certify a dependent milestone
before its predecessor's relevant implementation and verification exits.

| Stage | Required implementation exit | Required verification exit |
| --- | --- | --- |
| A3 controller | Durable affine worker, shared exact-process reservation, real outstanding-event barrier, counted thread/DR/handle debt, targeted retry outside caller lifetime | Deterministic operation-failure matrix plus running external fixture; this component alone does not certify code admission/apply/undo |
| A3 publication | Independently verified restricted entry/boundary/continuation admission; stopped expected-byte recheck, apply/readback/rollback/undo/A2 recovery; retained published caves | Concurrent original/installed execution, callee/saved-return retention, refusal leaves entry bytes unchanged, no owned suspension/handle leaks; no self-target bypass |
| A4 | Complete pre-allocation assertion/AOB pass, fixed-origin symbol roles, one checked module snapshot, source/process/mapping identity and honest recovery state | Late assertion mismatch causes zero mutation; true in-module uniqueness despite outside duplicates; incomplete scans/refreshed mappings/source changes refuse; stale undo does not overwrite another owner |
| B1/B2 | Versioned bounded disk pointer index with module/RVA metadata, transactional publication, alternate-path graph search and object-aware cross-restart intersection | Short/truncated/disk-full/interrupted-index cases preserve prior state; ASLR restarts and readable wrong-object decoys; per-path cycles and surviving alternate paths |
| B3/B4 | Off-UI cancellable revalidation with pinned generation and immutable bounded snapshots; measured scanner baseline before further optimization | Cancellation inside each expensive stage, stale workers cannot republish, explicit complete/cancelled/truncated/error reasons; scalar/AVX identical results plus measured read volume/throughput/peak resources |
| C | Four independent hardware slots, declared filters and bounded hit contexts/callstacks with module/symbol context | Watch mutation/rearm/stop failures preserve each original DR/suspension owner; application exceptions are forwarded; real native filtering/hits, bounded unwind fallback and unsupported-target refusal |
| D1 | Bounded PE imports/sections/module data service suitable for pointer roots and annotations; consistent Log/toast and modifier-binding actions | Malformed headers/RVAs/counts/strings and short reads reject transactionally; supported/unsupported image kinds are explicit; UI-only rows require actual observation |
| D2 | Scoped checked timer hook ownership, affine raw/virtual anchors, synchronized scale changes, native raw-clock bypass, explicit unity-rate versus physical uninstall semantics | Partial install/release retains ownership; concurrent callers, nonfinite/range/wrap/overflow tests, monotonic transitions and native API fixtures; framework aging/profiling remains on real clocks |
| E | Flat struct codegen before nested/array layout growth; scoped direct/RIP-relative XREFs; annotations keyed to module identity/RVA; enumerated ISA/relocation additions | Compile generated offsetof/size assertions; layout cycle/overlap/overflow refusal; ASLR/build isolation; direct versus inferred references; decode/target/execution matrices per admitted ISA form |
| F1/F2 | Complete bounded correlated IPC and rich persistent-eval contract; exact typed cancellable runtime scan jobs with owner/VM lifetime | Oversize requests never execute truncated prefixes; stack/global/callback lifetime and disconnect/reload/shutdown; i64 adjacency, cancellation inside C scans, caps/OOM/denied owner and snapshot/free races |
| F3/F4 | Opt-in ABI-declared hook argument samples with stable generation, then validated confined local packages and managed native/Lua load/unload ownership | Concurrent capture/drain with explicit drops; argument/return preservation; traversal/reparse/collision/short-I/O and dependency failures; callbacks drain before code/VM unload |
| F5/F6 | Scoped immutable string preview/apply/undo, then transactional declared CT subset retaining symbols/pointers/groups and visible unsupported records | UTF-16/overlap/changed-preview/session/partial-undo cases; malformed balanced XML/entities/CDATA/count/number bounds and ambiguous AOB; never autoexecute unsupported CE AA/Lua |

Do not infer facilities from their names: the runtime scanner currently has no
cancel/status/history contract and collapses i64 through double; the persistent
eval VM does not own safe callback reload/unload; the hook batch does not supply
checked owner-scoped timer installation; profiler timings are not argument
samples; the current CT model lacks pointer/group/script storage; and the native
mod loader rejects Lua manifests. Tool/runner pure data helpers must not acquire
runtime/Lua/Zydis linkage to implement these exits. Native mods are not a security
sandbox, and category/audience metadata remains advisory.

## Explicitly Separate Projects

Community publishing requires accounts, signed manifests, backend infrastructure,
and a trust model. UE/IL2CPP helpers, decompilers, and architecture expansion need
separately versioned projects. Kernel/DMA and anti-cheat bypass are outside this
authorized offline-tool roadmap.

## Milestone Exit Checklist

1. Review the diff for core/dependency/format regressions and unrelated changes.
2. Build all Debug targets, then run the engine and tool suites.
3. Record actual counts, failure-path evidence, and unexecuted manual checks.
4. Update the handoff/test report without rewriting historical outcomes.
5. Move to the next milestone only after its prerequisite gate is satisfied.
