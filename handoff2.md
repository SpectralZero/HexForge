# HexForge - Current Engineering Handoff

Updated: 2026-12-01 UTC. Workspace: `C:\Users\RTX\Desktop\storm`.

## Read This First

- This opening section supersedes every earlier checkpoint below.
- The feature pipeline exists: Find Writes -> Make AOB -> Disasm -> Create Cave -> Auto Asm -> Add to Trainer -> Export. Real-game validation is still pending.
- A1/A2 hardening and the Phase 35 conservative published-cave lifetime tranche are implemented.
- **2026-12-01 tranche:** the debugger watch-release state machine was repaired so the synthetic controller suite is fully green. The unsynchronized staged-disarm/TF-release-step pathway (which issued a second unnecessary post-disarm barrier and counted disarmed slots as un-restored) was removed. The remaining native gap is a pre-acquisition debug-register baseline problem, described below. Full A3 is still NOT certified.
- Preserve all existing uncommitted work. No files have been staged, committed, pushed, reset, or reverted. Base commit remains `9f0212f`.
- Passing tests does not authorize a commit or prove absence of bugs.

## Current Verification (2026-12-01, actually executed)

Environment: existing VS 2022 `build/` Debug cache (CMake 4.4.3; no vcpkg toolchain file, explicit Debug `lua.lib`).
`CMakeLists.txt` declares **14** concrete targets, not the historical 9/8 counts.

| Gate | Latest Observed Result |
|---|---|
| `cmake --build build --config Debug` | 14/14 targets built, exit 0 |
| `hexforge_controller_test.exe` | **402 checks, 0 failed**, exit 0 (was 402/9 before this tranche) |
| `hexforge_patch_admission_test.exe` | **432 passed, 0 failed**, exit 0 |
| `hexforge_injection_test.exe` (model-only, explicit fake ops) | **151 checks, 0 failed**, exit 0 |
| `hexforge_data_test.exe` with `HX_DATA_TEST_ONLY=controller` | **402 checks, 0 failed**, exit 0 |
| `hexforge_debugger_native_test.exe` (owned non-exec child) | **9/10 runs fully green (855/0)**; ~1/10 still fails with a churn race - see A3 residual |
| Full engine `umf_test.exe` (569), encoder (168), elevated GUI `--selftest` (1,245) | NOT run in this tranche; those totals remain historical and stale |

Do not sum overlapping runs as unique coverage. The controller and admission targets use synthetic/fault-model operations only; the injection target uses explicit fake operation tables. Only the native debugger fixture attaches to its own child, and it writes only a private NX marker (no DLL injection, no executable patching).

## 2026-12-01 Debugger Stop/Retry Repair

`tool/debug_controller.cpp` release path changes:

1. Removed the per-thread TF "release acknowledgement step" and staged-disarm pathway. It produced a third debug barrier where the contract allows two, counted staged slots in `registerRestores`, and left `Dr0=0` slots that the regression measures as un-restored.
2. Restore now writes each owned thread's exact original debug registers in one pass; a confirmed terminal thread/process event discharges that thread's remote register obligation instead of leaving `restorePending` set.
3. `drain_watch_events` acquires exactly one post-disarm break barrier, verifies every owned slot against its original, then proves drain completion through the independently identified debugger-break thread's `EXIT_THREAD`, consuming queued owned `#DB` events (continuous Find-Writes hits) before declaring the drain done. The sentinel is rebound to each newly issued barrier so Retry cannot wait on a stale exited thread.
4. An exit-confirmation request survives the later detach decision: a lagging held-process signal no longer gets overwritten to "no confirmation" by an already-set `ERROR_BUSY`.
5. A failed drain resumes every owned increment whose register debt is already discharged, so Retry can make progress instead of leaking suspensions.

Evidence: the nine previously failing controller assertions now pass, including "one failed restore does not prevent independent original DR restores", "retry restores under the existing creation barrier", "wait-error retry acquires genuine pre-restore and post-disarm events", "detach requires a verified post-disarm barrier", "queued exceptions preserve known pre-restore context", "normal signal lag completes on the worker", and "a real exit-confirmation wait error stops automatic confirmation".

## A3 Baseline Implementation (2026-12-01)

Implemented a real pre-attach debug-register baseline, which the fixture requires:

- `DebugOps::baseline_registers` (optional) + `DebugRegisterBaseline`; `DebugOps::win32()` fills it.
- `native_baseline_registers` enumerates threads, suspends, reads DR0-DR3/DR6/DR7, resumes and closes; a thread that provably exits mid-enumeration is skipped, a real open/suspend/context/resume failure aborts with no partial baseline.
- `acquire_initial(captureBaseline)` is used only by `start_watch` (the only path that arms/restores DR0). `arm()` and the DR0 preflight now use the baseline as `original`, so Windows' attach-time normalization of inactive DR addresses no longer loses a parent-seeded DR1-DR3.
- The native fault-injection bridge forwards `baseline_registers` to the real table (it previously built a field-by-field table and silently dropped it - the cause of the earlier `baseline=0` flakiness).
- Reserved DR7 bit 10 is masked via `kDr7Defined = 0xFFFF23FF` so a freshly created churn thread is not misread as an unowned register change.

Release-path defects found and fixed while doing this:

1. A held suspension leak: the drain restored registers but never resumed those threads, stalling the target. A scope guard now resumes every restored, non-terminal thread on every drain exit path.
2. Forwarded owned single-steps: a `#DB` raised before the restore and delivered after disarm was continued as `DBG_EXCEPTION_NOT_HANDLED`, killing the target with `STATUS_SINGLE_STEP` (0x80000004). Late owned steps are now classified by DR6.B0 provenance, acknowledged, and never forwarded; they are not recorded as live hits.
3. Drain completion no longer depends on the sentinel's `EXIT_THREAD` being the *last* event; completion is re-evaluated once the sentinel has provably returned.
4. Post-disarm capture tolerates churn (a provably exited thread, or a thread we never armed, cannot hold our DR0 and is skipped).

## A3 Residual (native, NOT certified)

Status after the above: **9/10 runs pass 855/0; ~1/10 still fail.** The residual is a churn race in the post-disarm teardown where the held worker occasionally dies with `STATUS_SINGLE_STEP` (0x80000004), i.e., one more late `#DB` still escapes classification under aggressive thread create/exit churn. Failures are fail-closed (debt retained, no forced termination, no detach with owned recoveries).

Earlier in this tranche the fixture was 4 stable failures every run; those deterministic failures are gone. This residual is timing-dependent and **not yet fixed**, so A3 is still **not certified** and A3 publication must not start.

Historical detail of the original 4 failures (now resolved by the baseline work):

- `warm-up Find Writes/prior count watch 2 restores exact DR0/DR6/DR7 and untouched parent-seeded DR1-3`
- `warm-up Find Writes/prior count returns to genuine original-call progress and serial churn`
- `warm-up verifies actual child exit 0 ...`
- `warm-up aborts remaining native cases after unresolved OWNED cleanup`

- `tests/test_debugger_native.cpp:777-794` seeds DR0-DR3 on a parent-suspended worker before attach; `:796-808` expects the seeds preserved after release. Windows normalizes inactive debug-register addresses at `DebugActiveProcess`, so a post-attach capture alone sees zeros. This is now solved by the pre-attach baseline above.
- Failures remained fail-closed throughout (debt retained, no detach/free, no forced termination).

Note: `tests/test_debugger_native.cpp` gained additive diagnostics (`wait`/`exitOk`/`exit`/`lastErr`) on the held worker; no assertions were weakened or removed.

## Remaining Ordered Work

1. **A3 (open):** eliminate the last late-`#DB` escape under churn so the native fixture is 0 across repeated runs (target: 20/20 clean). Suggested next step: keep the watch's owned-slot provenance alive across the drain window (retain the armed address per thread until the drain fully completes, rather than a global `watchDrainPending` flag) so classification no longer depends on timing. Then stopped apply/readback/rollback and independent instruction admission on a running external fixture.
2. **A3 publication:** do not start until the native fixture is 0 on repeated runs.
3. **A4:** execute the `assert`/`aobscanmodule` fail-closed paths against a controlled module, and the pending manual rows (21.2, 22.4, 19.12, 19.18, 21.7, phases 23-30).
4. **B-F:** unchanged and blocked on A3/A4 exits per `IMPLEMENTATION_PLAN.md`. No new B-F code was added or certified.
5. Re-run engine, encoder, full data suite, and the elevated GUI self-test before any completion claim; their current numbers are stale.

## Historical Verification (pre-2026-12-01, retained)

| Gate | Then-reported Result |
|---|---|
| Full Debug build | 9/9 targets (historical count; now 14 declared) |
| Headless data/backend suite | 716 checks, 0 failed |
| Elevated GUI tool self-test | 1,245 checks, 0 failed; exit 0 |
| Full engine suite | 569 checks, 0 failed |
| Focused encoder suite | 168 checks, 0 failed |

These are not evidence for the current source and were not re-run in this tranche.

## Phase 35 Continuation - Conservative Cave Lifetime

1. `Target::alloc_exec` prepares exact-session allocation ownership before returning a cave. The backend records declared bytes, page-rounded span and Unpublished/Published/Retired state; failed ownership bookkeeping cannot silently discard a successful remote allocation.
2. Every attempted write outside owned unpublished caves marks all matching held-process caves Published before WriteProcessMemory, including NX pointer-data exports and false/zero/short/full-reported failures. A protection-preflight failure with no byte-write attempt is not publication.
3. Published/retired spans, including reservation padding, reject ordinary Target-mediated writes and raw frees before remote mutation. A second attachment or orphan recovery cannot hide them. Confirmed exit is read from each original held process handle, so reused PID/address values cannot authorize freeing another incarnation.
4. `asm_disable` restores original bytes first, then calls `Target::release_exec`: unpublished caves are checked/freed; published caves transfer into backend Retired ownership without being freed. Successful rollback after failed pointer publication also retains the cave. Retired ownership survives clearing/removing the UI/cheat undo object.
5. The shared assembler always checks backend lifetime ranges, including Check calls without a caller busy list. Trainer/App collectors include recovery-pending originals and backend lifetime spans independently of rtApplied/Freeze.
6. Trainer code cheats now distinguish Applied from RecoveryPending. Failed publication/undo and refused stale-session activation cannot display a successful ON state. NOP undo captures PID/session identity and rejects replay through another attachment. Explicit Retry controls do not re-enable Freeze on failed undo.
7. App close attempts all independent trainer, AA and Disasm byte undo before detach; runner close uses the same trainer cleanup helper. Failed owners and held handles remain for retry. AA reserves durable owner insertion before publication and moves ownership before allocating diagnostic strings.
8. Self-test scratch sites are fixture-owned native allocations, not registered production caves. Published caves follow the same retention policy for every PID. No self-PID, --selftest, or injected already-stopped exemption was added.
9. The shared suites add 143 checks: 119 deterministic/shared lifecycle cases and 24 native external-child checks. The tool adds nine further UI/helper checks, for 152 additional tool checks over Phase 34. The native child publishes a real cave pointer through NX data, undoes it, verifies retained bytes/protection/raw-write/free refusal, releases only its original suspension, confirms exact exit and checks two exact handle-balanced cycles. It does not execute a patched site or establish a production stop barrier.
10. Independent static review found two stale-session/ON-state defects in idempotent Enable and refused NOP undo. Both were corrected and covered by regressions. No game or visible-window test result is inferred.

Affected in this tranche: `tool/backend.*`, `tool/autoasm.*`, `tool/trainer.hpp`, `tool/app.cpp`, `tool/trainer_runner.cpp`, `tests/test_backend.cpp`, this handoff, `IMPLEMENTATION_PLAN.md` and the appended TEST_REPORT Phase 35. Other developers' inherited source/configuration/format changes remain intact. The standalone trainer still has no Zydis or runtime link dependency.

### Retention Cost And Limits

Published caves deliberately consume their reservations until the target exits, even after Disable restores entries. Repeated toggles can grow retained target memory; existing per-script allocation budgets remain unchanged and no new large-game memory/performance benchmark is claimed. Normal owning detach/switch/close refuses while those allocations remain; it does not force-terminate a game. Exceptional destruction keeps the already-allocated state and held handle in explicit orphan recovery.

Immutable here means refusal by the shared Target write/free APIs. The target or another external writer can still mutate/remap memory; remote mapping ABA and stable executable classification remain unproven. This is a lifetime-safety prerequisite, not atomic instruction execution or crash-persistent storage.

## Previous Checkpoint - Phase 34

1. Removed the stray second, unclosed `struct TargetOps` declaration in `tool/backend.hpp`; this was the current MSVC build blocker, not merely a missing manual test.
2. Scanner queries and history now use `ScanValue = std::variant<int64_t, double>`. Signed integer First/Next/Unknown history and relational comparisons no longer narrow through double. Exact integral forwarding and checked legacy double adapters preserve existing callers without silent overflow.
3. Shared `parse_scan_value` validates full tokens and native ranges before publishing output. Floating predicates retain their existing double query precision and 1% band. Raw F32 overflow/underflow/nonfinite queries now reject before generation/result/progress mutation; SIMD bounds avoid out-of-range float casts.
4. Scanner and Wizard input validation occurs before joining or replacing workers or resetting paging/cancel/type state. Exact Next Scan parses against the recorded result type, not the current selector. Fixed-size input reads are bounded; a native inaccessible-page test covers unterminated input.
5. Architecture detection is tri-state: Unknown/X86/X64. Check/Enable and trainer scripts require confirmed x64 on a native AMD64 Windows host; failed process/WOW64 queries and unsupported native hosts do not authorize x64 publication.
6. DebugWatch serializes start/stop and joins a finished worker before replacement. Failed attach and target-exit retries no longer assign over a joinable std::thread. Thread-creation errors are reported instead of leaving a false running state.
7. Debug DLL load-event file handles are closed. Native tests cover controlled child exit, retry, both child handles closing independently, and exact process-handle balance across two measured cycles after initialization.
8. The native child test adopts its own suspended subprocess before reporting can throw. Cleanup terminates only that fixture-owned child on timeout, never an arbitrary attached game.

Affected source: `tool/backend.*`, `tool/app.cpp`, `tool/autoasm.cpp`, `tool/trainer.*`, and `tests/test_backend.cpp`. Existing unrelated A1/A2, encoder, trainer-runner and format changes were preserved.

### Native Counter Diagnosis

The provisional cold-start assertion reported two extra handles. Repeated measurements narrowed this to the first native cycle only: headless 76 -> 78, then 78 -> 78 twice; elevated tool 124 -> 126, then 126 -> 126 twice. This was not evidence of per-watch handle growth. The fixture checks both owned child handles from the first cycle and retains exact before/after assertions for measured cycles against the warmed baseline.

A speculative private-NTDLL connection prototype did not alter this observation and was removed. No mandatory private native debugger API, new dependency, manifest weakening, forced target cleanup, or production self-test bypass is part of the final changes. General debugger stop/continuation/context failure recovery still needs the A3/C controller work below.

The checked headless baseline immediately after repairing the header was 356, not the older reported 343; 13 exact-session checks were already present before this continuation. Do not attribute those pre-existing checks to the new scanner fixes. See TEST_REPORT Phase 34 for the completed coverage and limitations.

Tagged scan history uses more memory per result than the former double-only history. Existing result/index limits remain unchanged; no new large-game memory or speed benchmark is claimed. Explicit double callers cannot recover precision already lost before reaching the API; the corrected UI/native integral paths avoid that loss in the first place.

## Next Implementation Gate - A3

Do not bind the preliminary debug callbacks in TargetOps as though they prove quiescence. Their header comments now explicitly mark them as unused scaffolding.

The researched protocol requires:

1. Prepare all originals, installed-byte/undo records, allocations and recovery capacity before publication; pin the exact held process session.
2. Use one durable debugger-affine controller for attach, event waits, continuation, detach and retries. Share a debugger reservation with Find Writes, including starting and cleanup-pending states.
3. Establish a real outstanding debug-event barrier. Attach success and an unverified first-chance breakpoint flag are not a reusable stopped-target proof.
4. Reconcile complete, error-aware thread enumeration with event records. Track each owned suspension increment and verify every live thread's context. Refuse incomplete acquisition before any publication.
5. Admit only validated instruction extents and supported entry/continuation boundaries; reread expected bytes while stopped. The thin trainer must remain Zydis-free, so a shared verified boundary/admission path is still needed.
6. Keep apply, verification, byte rollback and A2 permission/cache recovery under the same stop. Torn bytes must retain explicit RecoveryPending ownership, not resume unchecked.
7. Attempt every independent resume/continuation/detach; retire a record only after that exact release succeeds. A worker must not disappear with debugger-affine recovery debt.
8. Treat every attempted non-cave write as potential cave publication, including false/zero-reported writes and pointer-data exports. Phase 35 implements conservative Target-mediated retention/immutability until held exit; no reference-accounted reclaimable subset is proven.
9. Carry active, rollback-pending and retired ownership independently of UI Freeze/rtApplied state. Phase 35 implements lifetime ownership and caller gates in the shared tool/runner paths. Stopped-byte and debugger-release recovery must still be added without weakening those retained ranges.
10. Validate the production protocol on a controlled external code-running child. Phase 35's suspended-child NX pointer fixture proves lifetime only. Existing self-process assembler tests and this lifetime fixture are not an external publication barrier; do not add a production self-test bypass.

Current RIP or ordinary stack inspection cannot prove arbitrary caves unreachable: callee returns, callbacks, dormant fibers and saved contexts can still refer to them. Pause/menu timing and timeouts are not proofs. The protocol above is a design/acceptance gate, not a completed implementation.

Resume with the durable debugger-affine controller and shared Find Writes reservation, then independently verified restricted site admission and an external running-code fixture. Encoder line lengths, AOB uniqueness and executable-page metadata are not instruction-entry proof. Keep arbitrary/mid-instruction/control-flow sites refused by the eventual admission subset instead of silently stealing extra instructions. Do not enable a 14-byte far-detour fallback as though its inline pointer bytes were executable instruction boundaries.

## Manual Validation Still Owed

- 62 game/UI rows in TEST_REPORT phases 23-30 remain pending; this excludes their four explicitly automated rows.
- Priority: Phase 25 standalone cave-script export and Phase 29 pointer-chain export/restart/hotkey behavior, using an authorized offline game and observed gameplay.
- Older rows: 19.12, 19.18 and 21.7; requested retests also include 21.2 and 22.4. Row 19.18 requires a separate authorized x86 application, not RE3 x64.
- Later visible-window/recovery checks in phases 31-33 remain pending. Do not turn automated scratch results or old FIXED arrows into manual PASS claims.
- Lua installation/undo examples still need A4 lifecycle corrections; separate chunks cannot use installation-local variables without deliberately retaining state.

## Remaining Roadmap

| Phase | Remaining Work |
|---|---|
| A3 | Strict thread-quiescent publish/undo, durable debugger release recovery and admitted sites; conservative published-cave lifetime prerequisite is implemented |
| A4 | Expected-byte assertions, unique module-scoped AOB symbol binding, script identity, lifecycle examples and manual gate |
| B | Disk-backed pointer index, object-aware cross-session intersection, off-UI bulk revalidation and measured performance |
| C | DR0-DR3, captured registers, contextual callstacks and conditional watches |
| D | Reversible speedhack, modifier hotkeys, imports/sections, scrolling/toast/layout fixes |
| E | Struct code generation, richer analysis, XREFs/annotations and broader verified relocation |
| F | Lua REPL/history/completion, cancellable umf.scan(), packaging and CE-table UI interoperability |

## Stable Addresses And The Existing Mod EXE

Restart stability normally comes from module+RVA, a module-rooted pointer chain, or an AOB/code-resolution rule, not a permanent absolute address. HexForge already executes these common recipes, but cannot automatically extract arbitrary third-party trainer logic or guarantee game-update compatibility.

Pointer discovery is bounded: aligned 64-bit slots, nonnegative discovered offsets, depth six, eight-million-entry index and non-exhaustive parent retention. Resolver support is broader than discovery. A readable/green endpoint is not proof that it is the intended item. For concrete third-party EXE analysis, the executable path, exact game/build and cheat/item are still needed; none was supplied.

## Resume And Verify

Read `git status`, this current section, `IMPLEMENTATION_PLAN.md`, and the latest TEST_REPORT section before editing. Inspect and preserve the full working-tree diff; the base feature checkpoint is `9f0212f` on main.

Use the existing configured build and installed packages. Do not weaken the UAC manifest, add a dependency workaround, reset the worktree, or treat the old line/time/performance estimates as measured results.

```powershell
cmake --build build --config Debug
```

Run from `build\Debug`:

```powershell
.\hexforge_data_test.exe
.\umf_test.exe
.\hexforge_tool.exe --selftest
```

Run the tool self-test with its normal administrator manifest, await its actual process exit, then read the fresh `build\Debug\hexforge-selftest.txt` footer. Clear UMF_TEST_ONLY for the full engine run; `UMF_TEST_ONLY=asm` is encoder-only. Append actual evidence and leave unexecuted manual rows pending.

## Historical Plan - Superseded

The original text below is retained for history only. Its missing-feature claims, eight-target/494-check baseline, dates, scores and effort/performance estimates are not the current status or execution gate.

Verified — no import table/PE sections (exports only), and DebugWatch uses DR0 only with no register capture. Both reports are correct on those.

What actually matters
Filtering both reports against the code, plus three things neither report caught:

#	Gap	Why it really matters	Verified
A	Cave scripts can't be exported as trainer cheats	You built a working cave and cannot ship it. The tool's purpose is shareable trainers; the pipeline breaks at the final step	22.7 ✓
B	Cave relocation is unsafe ⚠️ missed by both reports	If the patch region contains a rel jmp/call/jcc, copying it into the cave silently retargets it → crash. Same family as bugs #16/#17. The engine already has a Zydis relocator to borrow	my analysis
C	Encoder can't do real cave logic	No imul, shifts, cmov, and no pushad/popad. Without register preservation every cave risks clobbering the game. You already hit this in 20.9	20.9 ✓
D	Pointer scan freezes the UI 30–60 s, caps at 100	Not "limited" — effectively unusable. No thread, no progress, no cancel, no save/load	app.cpp:1066 ✓
E	SIMD scanner	Threading + 16 MB reads are done; AVX2 is the remaining 8–32× for 8–16 GB games	✓
F	Struct dissector is a viewer	Only tab still at v0.1. No names, types, pointer-follow, or save	app.cpp:279 ✓
G	Exported trainer has no wait-for-game	Users start the trainer first. Today it just fails	report 1 ✓
H	Exported trainer can't resolve pointer chains	Raw addresses die on restart; this is what makes trainers durable	✓
Quick wins (all verified, hours each): scanner pagination (:709), structStep unused (:279), log autoscroll, toast cap, aaCode[8192], hotkeys F1–F12 only, module imports/PE sections, Disasm double-click doesn't follow call.

Deeper: DR1–DR3 multi-watch, register+callstack at hit, XREFs + persistent labels, speedhack, Lua REPL + umf.scan().

The plan
Ordered by dependency and value per hour, not by size. Every phase ends with: all 8 targets green, umf_test ≥ 494, --selftest 0 failed, and new rows appended to TEST_REPORT.md.

Phase 1 — Complete the trainer pipeline + close the cave crash class
~1 week. This is the single highest-value phase.

Task	Effort	Note
Cave script cheat (kind=2) — add script[] to Cheat, extend .hexforge format (back-compat), apply/revert via asm_enable/asm_disable in both tool and runner	~250	A — unblocks shipping caves
Relocation guard — decode the patch region with Zydis; if it holds a rel branch, either rewrite it with an absolute target in the cave or refuse with a clear message	~150	B — prevents crash class #4
Wait-for-game auto-attach in the exported runner (poll every 2 s)	~30	G
Pointer-chain cheat in the runner (resolve module+offsets at startup)	~120	H
Close pending rows 19.12 / 19.18 / 21.7	small	finishes your matrix
Why first: B is a latent crash on your machine with your workflow. A+G+H together turn "cool demo" into "shippable trainers".

Phase 2 — Make caves actually powerful
~3 days. Pairs directly with Phase 1 — exported caves are only worth as much as the encoder.

pushad/popad macros (x64 volatile set: rcx, rdx, r8–r11, xmm0–3)
imul, mul, idiv, div
shl, shr, sar, rol, ror
cmovcc family
Far jmp inside scripts (FF /25) + define() expression math
Raise aaCode to 64 KB / dynamic
Every instruction gets a Zydis round-trip and an execution test — the method that caught neg/not.

Phase 3 — Remove the two remaining walls
~1 week.

Task	Effort
Pointer scan → background thread + progress + cancel; cap 100 → 5000	~60
Pointer scan save/load .ptrmap + rescan/validate (green/red per chain after restart)	~180
AVX2 SIMD scanner (int32/float exact first), differential-tested against the scalar path on the same region	~150
Scanner pagination (500/page)	~30
Verification trick for SIMD: run both paths and assert identical result sets — makes a risky optimisation safe.

Phase 4 — Quick-win batch + speedhack
~2 days total, all small, all user-visible.

structStep wired · log autoscroll respects scroll position · toast cap 3 · hotkey modifiers (Ctrl/Alt/Shift) + press-to-bind · module imports + PE sections · Disasm double-click follows call · speedhack (hook QueryPerformanceCounter/GetTickCount64/timeGetTime + Runtime slider + umf.speed(x), ~150 lines — best value/effort in the whole backlog)

Phase 5 — Struct dissector → ReClass-lite
~1 week. The last v0.1 tab.

Named fields · per-row type override · pointer-follow (click → open sub-struct) · save/load layout JSON · RTTI class-name detection (~50 lines: [base-8] → COL → TypeDescriptor → demangle) · auto-flag pointer candidates · later: C++ codegen, array-stride detection

Phase 6 — Debugger depth
~1 week.

DR0–DR3 (4 simultaneous watches) · capture thread CONTEXT at a hit (register view) · callstack at hit · conditional breakpoints ("only if value > X")

Phase 7 — Disasm becomes an analysis tool
~1 week.

XREFs (unordered_multimap, pre-scan .text) · persistent labels/comments (hexforge-sym-<exe>.json) · Ctrl+F in-view search · function-boundary colouring · bookmarks

Phase 8 — Lua workbench
~1 week.

REPL with history · persistent VM across runs · umf.scan() returning a Lua table · error-line jump · umf. autocomplete

What I'd deliberately skip
Item	Why
UE4/UE5 GObjects, IL2CPP dumper	Months each, narrow payoff, needs constant maintenance per engine version
Kernel driver / anti-detection	You target offline games; it's explicitly out of scope and legally/technically risky. Better: a warning popup when an anti-cheat process is detected (~20 lines, Phase 4)
Graph view, decompiler integration	Huge effort, marginal over XREFs + labels
CE .CT import	Moderate value, high effort — revisit only if you want community interop
P4 online platform	Needs a real backend; nothing to build offline
Splitting app.cpp / de-godding App	Both reports suggest it. It's correct but it's churn with no user-visible gain — do it opportunistically, not as a phase
My recommendation
Phase 1 + Phase 2 together are the real unlock — roughly 10 days and they make the thing you just built shippable and genuinely capable. Everything else is improvement on a working tool; those two fix a pipeline that currently dead-ends.
