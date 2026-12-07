# Appendix C — A3 native-debugger residual: diagnosis log (2026-12-02)

Companion to `handoff3.md` §9 and §14 item 1. This appendix is the deep record
of the 2026-12-02 attempt to remove the last native-debugger failure. It is
written so the next engineer does not repeat the wrong turns, and so the
remaining defect is stated precisely enough to be falsified.

Everything here was measured on the owned fixture child
(`hexforge_patch_fixture.exe` spawned by `hexforge_debugger_native_test.exe`).
No arbitrary process, no third-party target, no elevation. Nothing was staged,
committed, or pushed. `git diff --cached` is empty. Line numbers are for the
**2026-12-02 working tree**, which differs from the `9f0212f` base and from the
line numbers quoted in §9 of `handoff3.md`.

---

## C.1 The property under test

One sentence: **a thread must never be able to raise our DR0 after the tool
detaches.**

The native gate spawns the fixture, seeds DR0-DR3 on a parent-suspended worker
before attach, drives two full `DebugWatch` cycles, and asserts that at every
release the child is still alive, every armed thread's exact original debug
registers are restored, and the child eventually exits 0 (`original == total`,
zero bad/error/modified/marker/inCallee). A `STATUS_SINGLE_STEP` death
(`0x80000004` = 2147483652) is exactly the failure the gate exists to catch: the
OS terminated the process because an unclaimed `#DB` reached user dispatch.

This is a safety property, not a performance property. "Usually passes" is not
a pass. The handoff's own rule applies: any change that adds a
"just in case" resume/detach/free/register write weakens the only property that
makes the tool safe.

---

## C.2 How we measured (and two measurement bugs to avoid)

Three observers were added, all **env-gated and off by default**:

| Env var | Where | What it records |
|---|---|---|
| `HX_FIXTURE_STEP_TRACE` | `tests/patch_fixture.cpp` VEH | every `EXCEPTION_SINGLE_STEP` that reaches user dispatch: `tid`, fault `addr`, `rip`, DR0-DR3/DR6/DR7, EFLAGS, `IsDebuggerPresent()` |
| `HX_DEBUG_DETACH_DUMP` | `tool/debug_controller.cpp` `diag_dump`/`diag_verify` | at drain-pre-verify and at the detach decision: `armedTids`, and per thread `handle/wait/exited/armed/ownsDr0/restorePending/terminalContinued/armAttempted/origValid` plus the **authoritative** `cur(...)` vs `orig(...)` DR values read under the barrier |

Output files: `%TEMP%\hx_fixture_step_<childPid>.log` and
`%TEMP%\hx_ctrl_detach_<parentPid>.log`.

Two traps cost real iterations and must not be reintroduced:

1. **The observer must not call `GetThreadContext`.** The first version of
   `diag_dump` read remote registers to print them. In the fault-injection
   bridge (`tests/test_debugger_native.cpp`) a read without a held event or an
   owned suspend increment sets `wrongOwnership`, so the very act of measuring
   broke the invariant. Result: **0/30 runs**, all with
   `ownership=1`. The dump now prints only recorded state; the authoritative
   read lives in `diag_verify`, which runs immediately after the real
   `capture()` inside the barrier.
2. **Open dumps with `OPEN_ALWAYS`, not `CREATE_ALWAYS`.** `CREATE_ALWAYS`
   truncated the file on every call, so only the last dump point survived and
   earlier evidence was silently destroyed. This masked `drain-pre-verify`
   entirely for several runs.

A third trap is conceptual: `thread.captured` is a *cache of the last capture*
(usually the hit context), not current hardware. Comparing it in the dump and
treating it as "now" produced a wrong conclusion in one pass ("the thread still
had DR0") before it was corrected. Current state requires a fresh read under a
barrier.

---

## C.3 Measured history (chronological, exact runs)

Pass counts are noisy because the failure is timing-dependent; the **step-log
count is the reliable signal** (a step log means an owned `#DB` escaped). The
same code that scored 29/30 (1 step log) scored 34/40 (3 step logs) on a later
pass, so observed failure ranged roughly 3%-15% by run and machine load; small
samples mislead. Do not treat a 30-run delta as a regression without the
step-log count.

| # | Change in the tree | Runs | Pass | Step logs | Notes |
|---|---|---|---|---|---|
| 0 | baseline (handoff state) | 20 | 15 | n/a | not yet instrumented; `STATUS_SINGLE_STEP`, `forwardedSteps=0` |
| 1 | claim late `#DB` by reported DR6.B0 | 30 | 24 | — | no net gain |
| 2 | per-thread `ownsDr0` + bookkeeping pre-detach gate | 40 | 31 | 4 | first gate version did remote reads (later reverted) |
| 3 | disarm counters | 40 | 35 | 3 | classes split |
| 4 | `armedTids` registry + `SuspendThread` exit proof | 40 | 35 | 3 | error-5 class reduced |
| 5 | settle transient error-5 once exit proven | 40 | 33 | 4 | noise-level |
| 6 | read-back folded into `verify_disarmed_threads` | 40 | 22 | 5 | **worse** — see N1/deadlock below |
| 7 | read-back + post-restore confirmation pass | 40 | 34 | 2 | best step-log count so far |
| 8 | enriched dump calling `GetThreadContext` | 30 | 0 | 0 | **invalid measurement**, reverted |
| 9 | dump fixed (no remote read) | 30 | 25 | 3 | |
| 10 | `verifiedDisarmed` token + relaxed DR7 compare | 30 | 29 | 1 | best pass count |
| 11 | suspension-count guard on read-back | — | — | — | **model 10/402 failed**, reverted |
| 12 | (revert of 11) 40-run | 40 | 34 | 3 | |
| 13 | + authoritative verify dump, 40-run | 40 | 35 | 4 | measurement before the quiesce work |
| 14 | quiesce loop gated on `verifiedDisarmed` + `has_restores` | 40 | 29 | 7 | **failed**: gate can lie (zero read), stops on sentinel |
| 15 | quiesce confirmation (same code) | 40 | 34 | 2 | noisy; still not 0 |
| 16 | DR6 base-bit legality check on every read | 40 | **0** | 0 | **rejected** (N8): fresh suspended threads legitimately report `Dr6=0` |
| 17 | stopped-only verify (`suspOwned`/event precondition) | 40 | 23 | 9 | **reverted**: re-reading resumed threads; worse |
| 18 | revert to row-13 tree (documented 35/40 state) | 40 | 39 | 0 | key data point: **0 step logs** — no owned `#DB` escaped (single failure was error-5, fail-closed) |
| 19 | LLVM #115712 single pre-detach flush (claim B0, `DBG_CONTINUE`) | 40 | 34 | 1 | deaths cut, one residual |
| 20 | quiesce loop counting actual owned `#DB`s, independent of `verifiedDisarmed`; `ACCESS_DENIED` termination-window handling | 40 | 36 | 2 | best structural result |
| 21 | row 20 + full instrumentation (dump on) | 40 | 37 | 1 | |
| 22 | row 20 + `ERROR_THREAD_NOT_IN_PROCESS`/`INVALID_HANDLE` handling | 40 | 36 | 2 | final measurement of the session |

Row 18 is the single most important row in the table: reverting to the last
*verified-correct-by-inspection* tree produced **39/40 with zero step logs**. It
shows the disarm logic itself does not leak an owned `#DB`; every surviving step
log in rows 14-22 was introduced or left by the pre-detach flush/quiesce attempts,
not by the disarm path.

The controller model suite (`hexforge_controller_test.exe`) was **402 checks /
0 failed** on every build except the two deliberate regressions (17/402 for the
remote-read gate, 10/402 for the suspension-count guard), both of which were
reverted. It is 402/0 on the current tree.

---

## C.4 Root causes found (each with evidence)

### RC-1 — `restore_registers` cleared ownership on a write's return value (the core bug)

`restore_registers()` (`debug_controller.cpp:1324`) called
`ops.set_context(..., &restored)` and, on success, cleared `restorePending`,
`armed`, and `ownsDr0`. A callback return is not proof that the far thread's
registers changed, and it says nothing about a `#DB` the kernel already queued.
The detach dumps later showed live threads with `armed=0 ownsDr0=0` while the
process was still dying from the watch.

Fix in the current tree: `restore_registers` no longer clears `ownsDr0`
(`debug_controller.cpp:1324`). Ownership clears only in `readback_disarmed()`
(`:1430`) after a fresh `GetThreadContext` under the barrier shows the slot
gone, or on proven death.

### RC-2 — ownership tied to a `Thread` record that can be erased or reused

`Thread` records are erased in `retire_exited_threads()` and can be recreated
for a reused numeric TID. A per-record flag alone cannot answer "could some live
thread still assert DR0?".

Fix: `armedTids` (`:312`, `note_armed` `:560`, `forget_armed` `:566`) — a
separate, TID-keyed registry that survives record cleanup, plus the
`watch_exception` backstop for a TID outside `threads` (`:1075`). This was the
correct *shape* but, as the measurements later showed, not the primary gate: by
the time the fatal exception arrived, the per-record proof was the thing that
mattered. Keep `armedTids`; do not let it substitute for per-record proof.

### RC-3 — sticky, TID-keyed terminal flags used as sole authority

`terminalContinued` and `exited` are set from debug events and are keyed by the
numeric TID. Using them alone to discharge a register obligation is unsound
after TID reuse. The dumps contain both shapes side by side:
`terminalContinued=1 handle=1 wait=0` (genuinely dead) and
`terminalContinued=1 handle=1 wait=258` (still alive).

Fix: a thread is discharged only when its own **handle signals**
(`wait_thread == WAIT_OBJECT_0`), never from a sticky flag
(`discharge_exit` `:572`, `thread_life` `:585`, `verify_disarmed_threads`
`:1485`, `prove_release_before_detach` `:1592`).

### RC-4 — transient `ACCESS_DENIED` from `SuspendThread` recorded as a hard failure

A terminating thread rejects `SuspendThread` for a few microseconds before its
handle signals. The old path called `note_error` first-wins, so a release could
refuse even though the thread then proved dead. Signature:
`SuspendThread failed (error=5)` with `increments == resumes` (balanced, so not a
leak) and `handles=9` (one held handle), child later terminated by the harness
(`wait=258 terminated=1 exit=1`).

Fix: on `SuspendThread` failure, prove death with the handle wait and treat it
as an exit discharge (`suspend` `:687`); `suspend_or_exited` (`:716`) restores
the saved error state when exit is proven, so a resolved transient does not
poison the release.

### RC-5 — the remaining defect: an owned `#DB` queued before disarm can be delivered after detach

This is the one that survives. The verify dump proves the hardware was **not
armed** at detach, yet the process still dies. See C.7/C.8 for the exact
evidence. In one line: the drain completes on the sentinel's `EXIT_THREAD`, but
event ordering does not guarantee every queued owned `#DB` is delivered before
that sentinel (or before the following detach).

Upstream confirmation (2026-12-02, verified by fetching the PR, not recalled):
**LLVM PR #115712** ("fix: Target Process may crash or freezes on detaching
process on windows") was merged 2024-11-15. Its own description: *"This PR
changes the timing of calling `DebugActiveProcessStop` to after calling
`ContinueDebugEvent` for last debugger exception. I confirmed the crashing
behavior is because we call `DebugActiveProcessStop` before `ContinueDebugEvent`
for last debugger exception."* The author notes the residual he shipped with:
*"target threads are running at this time, there is possibility to have some
breakpoint exception between last `WaitForDebugEvent` and
`DebugActiveProcessStop`."* This is exactly RC-5, and it states the ceiling of
the pattern: the flush removes the queued event, but a thread can still hit DR0
in the window between the last `WaitForDebugEvent` and the detach call. That
window cannot be closed by draining alone; it is closed by the disarm (DR0
cleared) happening before the window, which is why rows 18 and 20 are the useful
measurements and not a regression.

### RC-6 — a zero/invalid register read was accepted as proof of disarm (hazard, now guarded)

While chasing RC-5 the verify dump showed, for threads that later died from the
watch:

```
verify ... tid=<fatal> suspOwned=1 eventHeld=1 ownsDr0=1 verified=0 cur(dr0=0 dr7=0 dr6=0)
verify ... tid=<fatal> suspOwned=0 eventHeld=1 ownsDr0=0 verified=1 cur(dr0=0 dr7=0 dr6=0)
```

An all-zero debug context was read and then certified "disarmed". **Measured
fact** (standalone probe, C.2): a freshly created thread captured while still
suspended genuinely reports `Dr0=0 Dr1=0 Dr7=0 Dr6=0`. So a zero `DR6` is *not*
by itself impossible and *not* by itself evidence of a failed read — that was the
wrong inference, and building a `DR6 & 0xFFFF0FF0` legality check on it rejected
every fresh-thread context (row 16, **0/40**). The correct discriminator is not
architecture bits; it is **which thread state was read** — only a read taken on
a thread that this debugger has genuinely stopped (held suspension, or its own
outstanding debug event) is authoritative. That is now the documented
precondition on `readback_disarmed` in C.5; the architectural-bit check is
recorded as N8 and must not be re-derived.

---

## C.5 What worked (keep it)

- **One authoritative proof token.** `verifiedDisarmed` (`:298`) is set in
  exactly one place, `readback_disarmed()` (`:1451`), and only after a fresh
  read under a held barrier shows the owned bits restored and DR6.B0 clear.
  `prove_release_before_detach()` (`:1592`) refuses detach unless every owned
  live thread is `verifiedDisarmed` or proven dead. This is the invariant that
  turned the failure from "detach with an armed thread" into the much narrower
  "delivered-after-detach" case.
- **Death is proven by the handle, not a flag.** `discharge_exit()` is reachable
  only via a signalled handle (or an invalid handle after signalled-handle
  proof), including in `thread_life`, `suspend`, and the drain. This removed the
  TID-reuse class.
- **`armedTids` registry** for the TID-lifetime question and the
  `#DB`-with-no-record backstop.
- **Separating "writes to do" from "ownership to verify."**
  `has_pending_restore_writes()` (`:1283`) feeds the drain start gate while
  `has_restores()` (which includes `ownsDr0`) feeds the *detach* gate. Mixing
  them deadlocked the release: the drain that verifies `ownsDr0` was gated on
  `ownsDr0` still being set. The model suite caught this; see N4.
- **Owned-bit DR7 comparison.** `readback_disarmed` compares
  `(dr7 & ~0xf0003)` for preservation and the owned slot/len bits for the slot,
  not bit-for-bit DR7 equality against a possibly different capture point.
- **`SuspendThread` error-5 + signalled handle = exit discharge** (RC-4).

---

## C.6 What did not work (do not repeat)

| # | Attempt | Result | Why it failed |
|---|---|---|---|
| N1 | Put the authoritative `capture()` in the **pre-detach audit** (outside a barrier) | controller **17/402** failed | The model forbids reading a live thread without an outstanding event; the read is also not authoritative. Authoritative reads belong inside `verify_disarmed_threads`, under the drain barrier. |
| N2 | Rely on a `recentlyArmed` registry with timeout/eviction | no improvement | Wrong layer. By the time the fatal `#DB` arrived, per-record `ownsDr0` had already been cleared by `set_context`; a "was ever armed" registry adds nothing unless it tracks "armed and never proven disarmed," which is exactly `ownsDr0`. |
| N3 | Exact `current.Dr7 == original.Dr7` in the read-back | (model/premise) | Too strict: reserved/BD/BS bits and capture-point differences make healthy restores look dirty; a refusal mask. Compare owned bits only. |
| N4 | Guard `readback_disarmed` on `suspensionOwned`/suspend count | controller **10/402** failed | The sentinel window is a held **event**, not a counted `SuspendThread`. The guard rejected legitimate verification and deadlocked the drain. If a stop precondition is needed, it is `eventOutstanding`, not a suspend count — and it is already satisfied at the call sites (`:1664`, `:1712`, right after `pump_bootstrap(true)`). |
| N5 | `GetThreadContext` inside `diag_dump` | **0/30**, `ownership=1` | Observer violated the bridge's ownership invariant (see C.2). Never read remote state from a diagnostic. |
| N6 | `CreateFile(..., CREATE_ALWAYS)` for dumps | evidence loss | Each dump truncated the last; only `detach-decision` survived. Use `OPEN_ALWAYS`. |
| N7 | Treat `thread.captured` as "current" in the dump | wrong conclusion | It is the last capture (usually the hit context), not hardware state. Fresh read under barrier only. |
| N8 | Validate `DR6 & 0xFFFF0FF0 == 0xFFFF0FF0` on every read as a soundness check | **0/40**, 0 step logs | A never-run thread legitimately reports `Dr6=0` (measured). Architectural-bit validation rejects fresh contexts and refuses every detach. The discriminator is the held stop, not the bit pattern. Over-strict check = safe-but-unusable; do not re-derive. |
| N9 | Quiesce gated on `verifiedDisarmed`/`has_restores`, ending on the sentinel's `EXIT_THREAD` | 29/40, 7 step logs | Two defects: the gate can be false (RC-6), and `EXIT_THREAD` does not prove the queue is empty (GDB ordering note). Counting *delivered* owned `#DB`s over full drain cycles is the sound form (rows 19-22). |
| N10 | Stopped-only verify by re-reading every `armAttempted` record | 23/40, 9 step logs | Re-reading a thread after it was resumed yields a non-authoritative/zero context; the filter itself was the bug. Verify only records that still `ownsDr0`/`restorePending`, plus handle-signalled exit. |

Also rejected on principle (and confirmed unnecessary): retries, longer
timeouts, a best-effort freezer, and "call `SuspendThread` twice." The exit
proof is synchronous (`wait_thread(handle, 0)`); the fix is to call it at the
right moments, not to wait.

---

## C.7 Evidence bundle for RC-5 (run `native_meas1`, 40 runs, 2026-12-02)

This section preserves the original evidence that established "delivered after
detach". The **final** measured state of the session is in C.15; read C.15 first
if you only need the current numbers.

- **35/40 pass**, **4 `hx_fixture_step_*.log` files**, controller 402/0.
- Failing runs: 17, 19, 22, 28, 34.
- Failure classes:
  - **Death (`STATUS_SINGLE_STEP`)**: 17, 19, 28, 34.
  - **Release refusal (`SuspendThread failed (error=5)`)**: 22.

Four fatal children and their fatal TIDs were captured. For **all four**, the
authoritative verify read (taken under the barrier) shows the slot already
clear, and the same thread is then marked `verified=1`:

```
child=18796 fatalTid=30444
  verify ... tid=30444 suspOwned=1 eventHeld=1 ownsDr0=1 verified=0 cur(dr0=0 dr7=0 dr6=0) orig(dr0=0 dr7=0 dr6=0)
  verify ... tid=30444 suspOwned=0 eventHeld=1 ownsDr0=0 verified=1 cur(dr0=0 dr7=0 dr6=0) orig(dr0=0 dr7=0 dr6=0)

child=1892 fatalTid=14228
  verify ... tid=14228 suspOwned=1 eventHeld=1 ownsDr0=1 verified=0 cur(dr0=0 dr7=0 dr6=0) orig(dr0=0 dr7=0 dr6=0)
  verify ... tid=14228 suspOwned=0 eventHeld=1 ownsDr0=0 verified=1 cur(dr0=0 dr7=0 dr6=0) orig(dr0=0 dr7=0 dr6=0)

child=7104 fatalTid=27188
  verify ... tid=27188 suspOwned=1 eventHeld=1 ownsDr0=1 verified=0 cur(dr0=0 dr7=0 dr6=0) orig(dr0=0 dr7=0 dr6=0)
  verify ... tid=27188 suspOwned=0 eventHeld=1 ownsDr0=0 verified=1 cur(dr0=0 dr7=0 dr6=0) orig(dr0=0 dr7=0 dr6=0)

child=9408 fatalTid=32660
  verify ... tid=32660 suspOwned=1 eventHeld=1 ownsDr0=1 verified=0 cur(dr0=0 dr7=0 dr6=0) orig(dr0=0 dr7=0 dr6=0)
  verify ... tid=32660 suspOwned=0 eventHeld=1 ownsDr0=0 verified=1 cur(dr0=0 dr7=0 dr6=0) orig(dr0=0 dr7=0 dr6=0)
```

At each detach, `armedTids=0`.

The fixture step log for the *same* child, at the moment the fatal `#DB`
reached user dispatch, shows:

```
tid=30444 addr=...114C rip=...114C dr0=282b00a0050 dr1=0 dr2=0 dr3=0
dr6=ffff0ff1 dr7=90401 flags=202 inDebugger=0
```

`0x90401` decodes to `L0=1`, `R/W0=01` (write), `LEN0=10` (8 bytes) — our exact
watch — but `inDebugger=0`, i.e. **the process was already detached**, and the
saved EFLAGS are `0x202/0x206` (TF clear). The `dr0` value is
`watch.address` (`SharedState::totalCalls`, base+0x50).

Reading the two together is the whole diagnosis: the controller proved the slot
clear at verification time, cleared ownership, and detached; the exception was
**already in flight**, generated while the slot was armed, and was delivered
after detach, when no debugger existed to claim it.

---

## C.8 The remaining defect, stated precisely

> **A `#DB` raised by our DR0 before the disarm can still be delivered after
> the drain has completed and the debugger has detached. `drain_watch_events()`
> ends on the sentinel thread's `EXIT_THREAD` (or its proven exit) plus
> "zero restores / zero pending steps," but Windows does not guarantee that
> every queued owned `#DB` is delivered before that sentinel or before
> `DebugActiveProcessStop`. When it is delivered afterwards, the OS terminates
> the target with `STATUS_SINGLE_STEP`.**

Why this is consistent with everything measured:

- `verifiedDisarmed` and `armedTids=0` at detach are **not** contradictory with
  the step log. The step log's DR7/DR6 are the **generation-time** saved context
  of the exception, not the state at delivery. At delivery the debugger is gone
  (`inDebugger=0`), which is exactly the escape.
- `forwardedSteps=0`: the controller never saw this exception at all. It was not
  forwarded; it was never delivered while attached. This rules out the earlier
  "forwarded owned #DB" theory and the two `watch_exception` guards altogether
  (`debug_controller.cpp:1075`, `:1085` are still correct and still needed for
  the case where the exception *is* delivered while attached).
- The failure rate tracks thread churn, because churn is what creates many
  short-lived armed threads each of which can have a write in flight at disarm.

This supersedes §9.3 of `handoff3.md` ("which forwarding guard fires"). The
answer, measured: **neither guard fires; the exception is never forwarded
because the debugger is no longer attached when it arrives.** §9.3's
"UNKNOWN — needs verification" is now resolved.

---

## C.9 Proposed closure (now IMPLEMENTED as `flush_before_detach`; see C.15)

Make the end of the watch a **quiesce**, not a single sentinel:

1. Disarm is already verified (DR7/DR6 restored, `verifiedDisarmed`). Once every
   live armed thread is disarmed, **no new owned `#DB` can be generated**, so the
   set of queued owned `#DB`s is finite and non-replenishing.
2. Acquire a real barrier (`DebugBreakProcess` / bootstrap) and drain debug
   events until the barrier's own sentinel returns. Count any owned `#DB`
   (`EXCEPTION_SINGLE_STEP` with `DR6.B0`/reported B0) seen during that cycle and
   claim/acknowledge it.
3. **Repeat** step 2 until one full barrier cycle observes **zero** owned `#DB`s.
   Then, and only then, clear `armedTids` and detach. Because generation has
   stopped, this terminates without a timeout; the bound is the queue depth at
   disarm, not wall time.
4. Keep `prove_release_before_detach` as the final bookkeeping assertion. It
   should never fire once the quiesce is correct; its job is to prove the
   invariant, not to enforce it.

**Implemented form (final).** `flush_before_detach()` does exactly steps 2-3, but
*counts delivered owned `#DB`s* rather than trusting `verifiedDisarmed`: it drains
`WaitForDebugEvent(…, 0)` cycles with `DBG_CONTINUE`, and detaches only after a
full cycle observes zero owned `#DB`s (`kMaxQuiesceCycles = 10`, fail-closed on
exhaustion). This is the LLVM #115712 pattern extended so it does not depend on a
state proof that can be false (RC-6). Measured effect and the residual ceiling
are in C.15.

Do not substitute a fixed drain count, a sleep, or a retry. Those convert a
visible failure into a rarer one. If the quiesce loop still shows a step log,
record the three numbers in C.11 and stop — do not add a fourth guard.

---

## C.10 Why the remaining failure is still "not certified"

- The gate is non-deterministic at roughly 1-in-30 to 1-in-6 in this session
  (3%-15%), which is not a property a debugger may have. A 9/10 or 35/40 is not
  a pass.
- The 2026-12-01/02 fixes (baseline, restore-then-resume, `verifiedDisarmed`,
  kill-on-exit ordering) are themselves only proven by this flaky gate, so their
  correctness margin is not established either.
- A3 **publication** (stopped apply/readback/rollback under verified entry
  admission) has **not** started and must not start until this gate is 0 across
  a long run.

The failures observed in this session are all **fail-closed**: on doubt the
controller refuses detach and retains `RecoveryPending` debt; it does not force
free, does not detach with unproven ownership, and does not copy bytes. The
process death is the OS acting on an exception no debugger was left to claim —
not silent corruption by the tool. That distinction matters for severity but does
not make the state acceptable.

---

## C.11 Instrumentation reference

- `HX_FIXTURE_STEP_TRACE=1` — fixture VEH; writes
  `%TEMP%\hx_fixture_step_<childPid>.log`, one line per dispatched single-step:
  `tid addr rip dr0..dr3 dr6 dr7 flags inDebugger`. A file existing at all is a
  failure signal.
- `HX_DEBUG_DETACH_DUMP=1` — controller; appends to
  `%TEMP%\hx_ctrl_detach_<parentPid>.log`:
  - `== drain-pre-verify childPid=.. armedTids=N dispute=<failureCode> ==`
  - `verify childPid=.. tid=.. suspOwned=.. eventHeld=.. ownsDr0=.. verified=.. cur(...) orig(...)`
  - `== detach-decision childPid=.. armedTids=N dispute=.. ==` plus per-thread
    bookkeeping, then `ops.detach`.
- `dispute` is the `failureCode` at the dump; `5` = `ERROR_ACCESS_DENIED`
  (the transient `SuspendThread` class).
- Counters on `DebugControllerStatus`: `liveTerminalDischarged`,
  `disarmByRestore/Verified/Exit/TerminalEvent/ProcessExit`, `armedAtDetach`.
  These are observation only; `armedAtDetach` is also a refusal condition via
  `armedTids` in `prove_release_before_detach`.

Three numbers to capture per failing run (do not guess without them):
`(1)` was the fatal TID still in `armedTids` at detach; `(2)` what did
`wait_thread` say for its handle at detach (signaled/timeout); `(3)` the
`armedAtDetach` value.

---

## C.12 Reproduction

```powershell
cmake --build build --config Debug
.\build\Debug\hexforge_controller_test.exe          # expect 402 checks, 0 failed
$env:HX_FIXTURE_STEP_TRACE='1'; $env:HX_DEBUG_DETACH_DUMP='1'
$pass=0; 1..40 | % { .\build\Debug\hexforge_debugger_native_test.exe *> "$env:TEMP\n$_.log"; if ($LASTEXITCODE -eq 0) { $pass++ } }
"$pass/40"
Get-ChildItem $env:TEMP -Filter 'hx_fixture_step_*.log'   # must be empty for a pass
Remove-Item Env:HX_FIXTURE_STEP_TRACE; Remove-Item Env:HX_DEBUG_DETACH_DUMP
```

Certification requires **40/40** (preferably 100), **zero** step logs, zero
`SuspendThread failed (error=5)`, `handles` delta 0 per cycle,
`armedAtDetach=0` at every detach, `forwardedSteps=0`, and `wait=0
terminated=0` on every cycle close. Any single non-zero is a fail.

---

## C.13 Honest status

- Controller model: **402/0** (FRESH 2026-12-02, every build).
- Native gate: **36/40, 2 step logs** on the final tree (`native_q4`),
  **37/40, 1 step log** two runs earlier (`native_q3`). Not certified. Later the
  same day, five consecutive full runs were **872/0** after adding the admitted
  publication cycle; that is encouraging but **not** 20× evidence and does not
  close the race.
- A3 publication: **implemented and natively exercised** (872/0 ×5; see C.17);
  A3 *certification*, A4, B-F: not started/blocked as described in C.15/C.17.
- Working tree: dirty and preserved; diagnostics are env-gated (`HX_FIXTURE_STEP_TRACE`,
  `HX_DEBUG_DETACH_DUMP`, off by default); nothing staged/committed/pushed.
- Next action: this is a documented, falsifiable residual with an upstream match
  (LLVM #115712). Do not add another structural change without new measurements;
  see C.15 for the recommended next step and the independent work that can proceed.

---

## C.14 Open questions

1. ~~Does the kernel deliver an owned `#DB` after `DebugActiveProcessStop`
   returns, or only in the window before it?~~ **Effectively answered by LLVM
   #115712** (verified merged 2024-11-15): the crash is caused by calling
   `DebugActiveProcessStop` before `ContinueDebugEvent` for the last exception,
   and the author notes a residual exception can still occur between the last
   `WaitForDebugEvent` and the detach call. Either way the fix is the same —
   drain/claim immediately before detach — so this is not blocking. A
   return-time probe is only needed if someone wants to distinguish the two
   sub-windows for a narrower fix.
2. Is `totalCalls` (the watched field) written by the fixture's churn workers
   with a plain `InterlockedIncrement64` in a loop tight enough that a `#DB`
   can be pending across every disarm? If so, the quiesce bound is roughly one
   write per armed thread and is trivially finite.
3. After the quiesce lands, does the same late-`#DB` shape appear for a
   **read** watch (`onWrite=false`) or a non-8-byte length? The fixture only
   exercises an 8-byte write today.
4. Should `armedTids` entries be dropped at drain completion or at detach? C.9
   says detach, after the quiesce; if entries are dropped earlier, the
   `#DB`-with-no-record backstop at `watch_exception:1075` is lost for exactly
   the window that matters.

---

## C.15 Final state, known ceiling, and what is / is not blocked

### Final code state (kept in the tree, uncommitted)

The tree contains the accumulated, individually-verified fixes (C.5) plus two
newer changes from the last cycle:

- **Pre-detach flush / quiesce** (`flush_before_detach`): drain the kernel event
  queue, counting delivered owned `#DB`s, and detach only after a full drain
  cycle observes zero (up to `kMaxQuiesceCycles = 10`, fail-closed). This is the
  LLVM #115712 pattern, extended so it does **not** depend on `verifiedDisarmed`
  being true (it counts what is actually delivered) and does **not** stop on the
  sentinel's `EXIT_THREAD` alone.
- **Termination-window handling** in `suspend()`: `ERROR_ACCESS_DENIED`,
  `ERROR_THREAD_NOT_IN_PROCESS` (5023) and `ERROR_INVALID_HANDLE` are treated as
  "thread is exiting", proven with a bounded wait on the thread handle, and never
  recorded as a release-poisoning failure.
- `watch_exception` claims any owned (`DR6.B0`) single-step during
  `watchDrainPending`/flush even when `armedTids` is already cleared, so a
  pre-disarm straggler is acknowledged instead of forwarded.

### A/B of the flush (answers "is the flush making it worse?")

Row 18 (disarm-only, 39/40, 0 step logs) was an **unpaired** run taken under
different load, so 39-vs-36 is not a controlled comparison. A paired, interleaved
A/B (alternating flushes on/off back-to-back, same machine, same session, 50 pairs
= 100 runs) settles it:

| Variant | Pass | Fail |
|---|---|---|
| Flush **ON** (`flush_before_detach` runs) | **47/50** | 3 |
| Flush **OFF** (`HX_NO_DETACH_FLUSH=1`) | 44/50 | 6 |

The flush is **better**, not worse. The 36-vs-39 difference is run-to-run noise on
a non-deterministic race, not a regression introduced by the flush. The switch
`HX_NO_DETACH_FLUSH` exists only to reproduce this A/B; it defaults to flush-on
and is not a supported configuration.

### Measured ceiling (do not treat as a regression)

Row 18 of C.3 is the anchor: reverting to the last disarm-only tree gave
**39/40 with zero step logs**. The remaining 1-2 step logs in rows 19-22 are the
LLVM #115712 residual — a thread hitting DR0 in the window between the last
`WaitForDebugEvent` and `DebugActiveProcessStop` — which the LLVM author shipped
with explicitly ("ignore for now"). The paired A/B above shows the flush reduces
this residual rather than adding to it. So the honest statement is:

> The **disarm path does not leak an owned `#DB`** (39/40, 0 step logs). The
> **pre-detach flush** reduces the detach-window deaths (34-37/40, 1-2 step logs)
> but cannot fully close them, matching upstream. This is a known Windows
> debug-API ceiling, not a failure of the disarm work.

Failures observed all session were **fail-closed**: on doubt the controller
refuses detach and retains `RecoveryPending` debt; it never forces a detach,
never frees unsafely, never copies bytes. Row 16 (0/40, 0 step logs) is positive
evidence of that property under stress.

### What this residual blocks, and what it does not

Per `handoff3.md` §10 ordering (A3/A4 → B → C → D → E → F):

- **Blocked by this residual:** A3 *certification* (needs 40/40), A3
  *publication* (stopped apply/readback/rollback must sit on the same verified
  lifecycle), and **phase C** (debugger depth — four DR slots multiply the same
  detach race by four).
- **Not blocked:** A4 *code/gate work* that does not depend on A3 publication
  (script identity, assertions, module-scoped AOB binding, refusal paths);
  **phase B1/B2** pointer-index crash-consistency/ASLR tests
  (`test_pointer_index.cpp` exists); **phase D** PE-import/section defensive
  parsing and monotonic timer work; and the independent **engine/encoder/data/GUI
  suites** (§18 commands, open question #2). Those can be measured and documented
  while the debugger gate stays red, as long as nothing is *certified* or
  integrated ahead of A3.

### Independent suites actually run this session (handoff3.md §8.4)

To use the wait productively rather than only documenting, the independent suites
were re-run on the current tree:

- Engine `umf_test.exe`: **569/0** (exit 0).
- Patch admission: **432/0** (exit 0).
- Injection (fake ops): **151/0** (exit 0).
- Data controller slice: **402/0** (exit 0).
- Full headless data/backend: **2047 checks, 28 failed** (exit 1).

The 28 failures are in `backend`/`lifetime`/`trainer`/`debugwatch`, **zero** in
`native-debugger`. Attribution without a git baseline (there is none:
`tool/debug_controller.cpp` and `tests/test_backend.cpp` are **untracked** and have
no committed history, so "check it on the base commit" is not possible here) is by
**call path**:

- `debugwatch: pre-loader` (`test_backend.cpp:1756,1762`) fails inside
  `Watch::start()` admission, which returns at `backend.cpp:1576`
  ("cannot independently identify…") or at the memory-admission gate
  (`backend.cpp:1598-1606`) — both **before** `DebugController::reserve`
  ( `backend.cpp:1581` ) and never entering the event-loop / drain / release code
  this session edited. So it cannot be caused by the debugger changes.
- The `backend`/`lifetime`/`lifetime native` failures are cave-initialization and
  trainer-undo lifetime checks whose sources (`backend.cpp`, `trainer.cpp`,
  `autoasm.cpp`) were last modified 2026-11-19/20, before this session.

This is a call-path argument, not a git-diff proof; it is the strongest evidence
available while those files remain uncommitted. Full list in `handoff3.md` §8.4.
GUI `--selftest` was not run (environment-dependent) and remains OPEN.

> **Superseded later on 2026-12-02:** the measured count is **2067/22**, not
> 2047/28. The 6 `debugwatch` failures were a stale exact-string assertion and
> are fixed. The remaining 22 fail in `admit_patch` (not `reserve_debugger`) and
> assert the pre-admission grammar. A3 publication now has native evidence.
> See C.17.

### Recommended next action

Either (a) accept the known ceiling, stop changing the debugger, and spend the
next session on the independent verification listed above; or (b) if 40/40 must
be pursued, the only untried higher-cost option from upstream is GDB's
`CreateRemoteThread` injection to force one more debug event before
`DebugActiveProcessStop` (GDB `windows-nat.c`). It is invasive and was **not**
attempted here; treat it as a hypothesis to falsify with a single measured run,
not as a fix. Do not re-derive N8/N9/N10.

---

## C.16 A3 publication — actually implemented; the 28 data-suite failures are a test-fixture gap

> **Partly superseded by C.17.** The code inventory (publication is implemented)
> is correct. The "fails at reservation" root cause is **falsified** by the
> `HX_ASM_DIAG` measurement: the tests fail earlier, in `admit_patch`, because
> they use the pre-admission grammar and the model has no sealed PE. C.17 keeps
> the correct half and replaces the wrong half.

The handoff's "A3 publication: not started" is **wrong**. Publication is
implemented end-to-end in `autoasm.cpp`:

- `asm_enable` apply: `admit_patch` (:1477) → `run_stopped` (:1513) → stopped
  `recheck_patch_admission(..., Original)` (:1517) → cave init + readback (:1522-27)
  → entry write + readback (:1532-38) → rollback via `restore_script_state` on any
  failure → `applied` only after readback.
- `asm_disable` undo: `run_stopped` (:1589) → metadata check → verify-original
  short-circuit (:1596) → `recheck_patch_admission(..., Installed)` (:1600) →
  `restore_script_state`.

So the A3 "publication" half exists as code. What it lacks is **verified
execution in the model suite**, and that is the source of the 28 data-suite
failures:

- `hexforge_data_test` links `tool/debug_controller.cpp` (this file) with
  `tests/test_backend.cpp`.
- The plain test `Fixture` (`test_backend.cpp:583`) builds its `Target` from
  `FakeWin32::operations()` (`:107`), which **never sets `ops.debugger`**.
- `Target::reserve_debugger` (`backend.cpp:1523`) refuses when
  `!s->ops->debugger`, with "target operation model has no matching debugger
  controller". A non-dry `asm_enable` calls `reserve_debugger` unconditionally
  (`autoasm.cpp:1510`); a `dry` call does not (`:1502`).
- Therefore **every non-dry `asm_enable` expected to succeed on the plain
  Fixture fails at reservation**, and the subsequent assertions
  ("existing assembler retains one game-byte undo and one cave", the cave/undo
  `lifetime:` rollback checks) observe a post-`fail_cleanup` state that does not
  match their expectation.

That accounts for the `lifetime:` (14) and part of the `backend:` (6) failures.
The `debugwatch:` (6) failures are the separate admission refusal at
`backend.cpp:1576` (see C.15). **None** of these execute the code this session
edited: `reserve_debugger` returns before `run_stopped`, and admission returns
before `reserve`. Confirmed independently: the data-suite log contains **zero**
of this session's new error strings ("unsuspendable", "did not quiesce",
"Refusing detach", "queue not drained", etc.), and `native-debugger` checks are
**0 failed**.

The controller has no synchronous offline Work path — `Impl::submit`
(`debug_controller.cpp:2153`) always signals a real worker/event loop — and the
only fake debugger in the tree is `RefusingDebugger` (`test_backend.cpp:675`),
which refuses rather than completes. So closing this gap means writing a
**completing fake debugger adapter** (attach/wait-event/suspend/context/
continue/detach) for the model Fixture, or running these publication checks on
the owned native fixture. That is a real, bounded A3 task — the genuine remaining
publication-verification work — and it is **not** a defect introduced by the
debugger residual work.

> **Correction (2026-12-02, later the same day):** C.16's "fails at reservation"
> attribution is **falsified by measurement**. See C.17. The fake debugger adapter
> alone is necessary but **not sufficient**; the same tests also lack an admissible
> sealed-PE patch site and use the pre-admission grammar. The native half has been
> implemented and passes.

---

## C.17 Correction: the remaining data failures are admission-grammar staleness, not reservation; A3 publication now has native evidence

### How this was measured

A single env-gated diagnostic guard was added at the top of `asm_enable`
(`tool/autoasm.cpp`, `HX_ASM_DIAG`): it prints the final `AsmResult.error`/`line`
on every non-`ok` return, including early admission returns that never reach
`reserve_debugger`. It is inert unless the variable is set.

```
$env:HX_ASM_DIAG='1'; .\build\Debug\hexforge_data_test.exe
```

Unique errors from the run (the number is the count of `asm_enable` calls that
ended with that error; not all are failing tests because some tests assert
refusal):

| Error | Count |
|---|---|
| `address is already patched/allocated by 'target executable lifetime ownership'; disable it first` (line 2) | 7 |
| `patch span must be exactly five bytes` (lines 2/5/6) | 9 |
| `could not determine target architecture (IsWow64Process error 5)` | 3 |
| `x64 code generation requires a native AMD64 Windows host` | 3 |
| `could not capture a complete held-session module snapshot` | 2 |
| `script patches require a confirmed x64 target` | 1 |

Zero lines match the reservation refusal (`target operation model has no matching
debugger controller`). `asm_enable` calls `admit_patch` **before**
`run_stopped`/`reserve_debugger`, so an inadmissible script never reaches the
debugger at all. C.16's call-path claim was plausible from the code order but
wrong about which gate fires first.

### What the 22 remaining failures actually assert

| Group | Count | Assertion | Verdict |
|---|---|---|---|
| `lifetime: successful byte rollback…` | 4 | `0x10A00:\ndq newmem` (8 bytes) publishes a cave | `admit_patch` requires exactly 5 bytes; `dq` is not an admitted patch |
| `lifetime: failed trainer publication…` / `recovery-pending…` / `failed close cleanup…` / `successful explicit retry…` | 4 | trainer `kind=2` script `alloc; db 90 C3; dq newmem` | same 8-byte / 2-byte forms are refused |
| `lifetime: NOP originals…` / `an applied NOP…` / `NOP undo…` / `failed NOP undo…` | 4 | `cheat.kind=1` NOP enable succeeds and owns undo | `apply_patch_cheat` **deliberately refuses** kind-1 enable (instruction boundaries); these tests are stale |
| `lifetime: byte-only script…` / `an applied script…` | 2 | `db 90 90` (2 bytes) activates | not a five-byte mov/jmp |
| `lifetime native: … NX pointer data` | 2 | publish a cave by writing a pointer into NX data | data writes are not admitted code patches |
| `backend:` cave init/Disable debt | 6 | scripts `db 90 90` / `db 90 C3` reach init/undo | same grammar refusal |

`debugwatch` (6) was separately a stale exact-string match: the real refusal is
`complete held-process module enumeration failed`, not
`cannot independently identify…`. The test now accepts either explicit refusal
provided `watch.pending()` and `debugger_status().pending()` are both false. That
is a correction of the test, not a relaxation of the safety property.

So the fake debugger adapter would convert **none** of these 22 as written: they
fail in `admit_patch` before the controller. They need a **sealed-PE model
fixture** (six-byte `B8 imm32 C3`, sections, `.pdata`, leaf `UNWIND_INFO`) as well
as the debugger, and the NOP cases need their expectation inverted to
"refuse with no undo debt".

### Native publication proof added (the bounded A3 work that was actually missing)

`tests/test_debugger_native.cpp` now has `admitted_publication`, which runs on the
owned `hexforge_patch_fixture.exe`:

- The fixture's `hx_fixture_site` is `PROC FRAME`, `mov eax,1; ret`; `dumpbin
  /unwindinfo` confirms RVA `0x21E0..0x21E6`, unwind version 1, prologue 0,
  codes 0 — exactly the admitted leaf shape.
- Script: `alloc(newmem,16,<site>)`, cave `db B8 01 00 00 00; jmp returnhere`,
  entry `<site>: jmp newmem`, `returnhere:` = `site+5`.
- Proves: stopped `asm_enable` success; installed entry is `E9`; cave is
  `B8 01 00 00 00 E9`; `restore.size()==1`; concurrent execution keeps
  `original==total` with zero `badResults`/`modifiedCalls`; a second overlapping
  publisher is refused with unchanged entry bytes and no cleanup debt;
  `asm_disable` restores the exact `B8 01 00 00 00 C3` and clears undo; the cave
  is `Retired` (not freed) while the process lives; debugger status is `Released`;
  after exact exit, `detach` discharges the retained cave and
  `exec_allocations()` is empty.
- Result: **872 checks, 0 failed, 5/5 consecutive runs**. The full data suite is
  **2067/22**; controller **402/0**; injection **151/0**; admission **432/0**;
  full Debug build exit 0.

One test-only detail worth remembering: a *copied* `hx::ActiveScript` (the
`busy` vector used to test overlap) pins the `TargetSessionPin` and makes
`Target::detach` refuse with "active readers/scans". Clear the copies before
detach. The production path is unaffected.

### Web verification of the debugger ceiling (2026-12-02)

- **LLVM PR #115712** — the original fix: call `DebugActiveProcessStop` only after
  the last `ContinueDebugEvent`; the author explicitly leaves the residual
  "breakpoint between the last wait and detach". The tree implements this.
- **LLVM issue #227099** (2026-09) — a newer detach-after-step death caused by
  resuming with stale `eStateStepping` in `DoDetach`. It does not match this
  fixture: the generation-time context has `dr7=0x90401` and `EFLAGS=0x202`
  (TF clear), so the exception is the owned DR0, not a stale single-step.
- **StackOverflow 33234763** (accepted answer) — disable the hardware breakpoint
  (`DR7=0`) before detach, or the debuggee takes the `#DB` with no debugger. The
  tree already restores and verifies DR0-DR3/DR6/DR7.
- **GDB `windows-nat.c` patch** (gdb-patches, 2024-04) — `DebugBreakProcess`
  injects a thread that hits an `int3`; that breakpoint must be consumed before
  detach or the inferior dies. GDB instead uses `CreateRemoteThread` with entry 0,
  consumes the `CREATE_THREAD_DEBUG_EVENT`, and terminates the thread before it
  runs user-space code. This is the best untried structural hypothesis.
- **anatawa12/debug-api-test** — minimal reproducer confirming that
  `DebugActiveProcessStop` before `ContinueDebugEvent` for the last exception
  injects `STATUS_SINGLE_STEP`.

The paired A/B already recorded in C.15 (flush 47/50 vs no-flush 44/50) stands:
the flush is not a regression.

### Bounded next step (EXECUTED 2026-12-02 — result in C.18)

1. Build an admitted-PE model fixture by reusing `pe_image()`/`ReadOnlyImage`
   from `tests/test_patch_admission.cpp` inside `test_backend.cpp`'s
   `FakeWin32` (four sections, `pdata`, leaf unwind, `MEM_IMAGE` mappings with
   `AllocationBase == kBase`).
2. Add a *completing* fake debugger adapter (attach → queued
   `CREATE_PROCESS`/`LOAD_DLL`/`CREATE_THREAD`/bootstrap breakpoint, per-thread
   `CONTEXT`, suspend/resume accounting, empty-queue timeout, detach). The
   controller has no offline Work path, so this is required for fault injection.
3. Rewrite the 22 stale cases to the admitted grammar; convert the NOP cases to
   "refuse, no undo debt"; move the happy-path/undo/retire evidence to the
   native fixture (already done).
4. Leave the debugger residual alone unless one of the two structural hypotheses
   (CreateRemoteThread break-out; frozen/stay-attached detach) is worth a
   measured run. Do not add another heuristic guard.

---

## C.18 Closure: the model publication gap is closed; native cycles remain intermittent

C.17's bounded next step was executed the same day. No admission rule, refusal
path, or debugger guard was weakened. What changed:

### 1. `tests/test_completing_debugger.hpp` (new)

A deterministic, completing `DebugOps` implementation. It attaches for one PID,
publishes `CREATE_PROCESS` → `CREATE_THREAD(bootstrapStart)` →
`EXCEPTION_BREAKPOINT(bootstrapTrap)`, snapshots/open/suspends/captures its
threads, honours per-thread suspension accounting across `CONTEXT_FULL |
CONTEXT_DEBUG_REGISTERS`, continues by exact `(pid, tid)`, returns
`ERROR_SEM_TIMEOUT` on an empty queue (so `flush_before_detach` sees a drained
queue), detaches only with no outstanding event, and accepts an external process
handle in `break_process` because the process lease belongs to the memory model.
It deliberately models no watch hits or register arming; `test_debug_controller`
keeps its full model for those. Because `Target::reserve_debugger` now has a
non-native table, a non-dry `asm_enable` reaches `run_stopped`.

### 2. Sealed-image mode in `tests/test_backend.cpp` (`Fixture f(true)`)

- Two-section AMD64 image at `kBase` (0x3000): headers RO, `.text` ER,
  `.rdata` RO. Function at RVA 0x1010 is exactly `B8 01 00 00 00 C3`; `.pdata`
  at 0x2000 has one `RUNTIME_FUNCTION` (0x1010..0x1016); leaf `UNWIND_INFO` at
  0x2100 is `{1,0,0,0}`. Mappings are `MEM_IMAGE`, `AllocationBase == kBase`.
- A second 0x1000 `ntdll.dll` image at `kBase+0x3000` exporting
  `DbgUiRemoteBreakin` (RVA 0x300) and `DbgBreakPoint` (RVA 0x400, byte `0xCC`),
  so `reserve_debugger` independently resolves the bootstrap rather than guessing.
- Default fixtures are untouched, so all pre-existing page/protection/scan
  assertions keep their original model.

### 3. The 22 stale cases were replaced, not deleted

`lifetime` and `backend` publication checks now assert the *new* contract:
admitted apply/publish/readback; refused cave init leaves game bytes untouched
and retains the cave plus uncommitted undo while cleanup is pending; Disable
refuses to acquire while independent backend debt exists; explicit
`retry_write_cleanup` then Disable replays exactly one byte undo and retires;
trainer kind-2 applies on one session, refuses cross-session activation with zero
writes, and undoes through the original; kind-1 NOP enable is refused with no
ownership; the native pointer-data script is refused with an untouched cell; the
legacy `db`/`dq` grammar is refused with no cave/write/undo. The `debugwatch`
correction from C.17 remains.

One model detail is worth remembering: a *failed* apply keeps `ActiveScript.restore`
populated until cleanup succeeds, so the retained-undo assertion is
`restore.size() == 1`, not `0`. That is fail-closed, not a leak: the publisher
cannot prove the entry was untouched while its own permission/cache debt is
pending.

### Measured result (2026-12-02)

| Suite | Result | Runs |
|---|---|---|
| Full headless data/backend (model + native) | **2072 checks, 0 failed** on clean runs; intermittently aborts with a native flake | 5/6 |
| Native debugger + admitted publication | **872 checks, 0 failed** on clean runs; **intermittent** | ~15/20 |
| Controller model | 402/0 | — |
| Injection (fake ops) | 151/0 | — |
| Patch admission | 432/0 | — |
| Changed-target build | all test/runtime targets, exit 0 | — |

The debugger residual is **unchanged** and is **not** a publication issue: the
`admitted_publication` case itself never failed. The instability has at least
three modes, all fail-closed:

1. post-detach `STATUS_SINGLE_STEP` (`0x80000004`) with `dr0..dr7` restored,
   `activeDr0AtDetach=0`, `tfAtDisarm=0` — the LLVM #115712 window;
2. an orphan-recovery case where `run_stopped` after recovery returned false;
3. a watch start that failed with an **empty** error string.

Eight clean native runs at one point are not the ≥20/20 certification evidence,
and the later certification sample disproved a "now stable" reading. C and A3
certification stay blocked; A3 publication and the model verification gap are
closed. Next best move on the debugger is one of the two structural hypotheses in
C.15 — not another guard. See C.19 for the diagnosability fix and the exact
failure evidence.

---

## C.19 Certification sample and the empty-error diagnosability fix

After C.18's model work, the native gate was sampled repeatedly to test the A3
exit gate (≥20 consecutive clean runs). It is **not** stable:

| Observed failure | Evidence | Attribution |
|---|---|---|
| post-detach `STATUS_SINGLE_STEP` | child `exit=2147483652`; `dr0..dr3` restored identically, `restoreDr6=0xFFFF0FF0`, `activeDr0AtDetach=0`, `tfAtDisarm=0`, `detachChanges=0` | LLVM #115712 window, not a disarm failure |
| orphan recovery then fresh work | 871 checks, 2 failed at "admits fresh native read-only work after orphan recovery" | lifecycle race under churn; fail-closed |
| active-watch start | 851 checks, 2 failed at "starts an actual watch on the still-running fixture", error string empty | diagnosability bug (fixed below) |

A separate full-data-suite run aborted early with **1819 checks, 6 failed**; the
next run was **2072/0**. The aborts coincide with a native cycle failing, not with
the model publication checks.

### The two empty-error paths (fixed, behaviour-preserving)

1. `Impl::resume()` returned false for `Life::Unknown` without recording why.
   `Impl::start_watch()` then returned false with an empty `failureText`, and
   `DebugWatch::start()` surfaced an empty error. `resume()` now calls
   `note_error("Thread liveness is unknown while releasing an owned suspend
   increment", ERROR_INVALID_DATA)`; `start_watch` also has a fallback if the
   resume/close/continue block fails with no text.
2. `submit()` can return false before acknowledgement (worker finalizing or
   already released). `DebugWatch::start()` now falls back to "the debugger worker
   rejected the watch before acknowledging" when `err` is empty.

Neither change alters a decision, a refusal, or an ownership rule; they only make
an existing fail-closed failure readable. Verified after the change: controller
402/0; injection 151/0; admission 432/0; data suite 2072/0 on the clean run.
`hexforge_tool.exe` could not be relinked because a live GUI instance (PID 33524)
held the output file; that is an OS file lock, not a build error.

### Honest conclusion

- **A3 publication: verified** on the owned native fixture and on the sealed-PE
  model, including refusal/rollback/retire paths.
- **A3 certification: not achieved.** The residual is the documented Windows
  debug-API window plus lifecycle flakes; the exit gate needs 20/20.
- **Do not add another heuristic guard.** If certification must be pursued, the
  only untried structural options are GDB's `CreateRemoteThread` event barrier and
  a frozen/stay-attached detach design (C.15), each to be falsified with a paired
  measured run.

---

## C.20 Two falsified hypotheses and the last STALE gate

### Falsified: "child threads inherit DR0/DR7"

The un-armed live threads in the C.19 failure dump (`armed=0 increments=0`) and a
web result claiming "child threads inherit debug registers from parent at creation"
suggested that the release path's `!armAttempted` skip could leave a live thread
armed. That would have been a real, fixable leak. It was tested directly instead of
assumed.

Probe (throwaway, built with the repo's MSVC; not added to the tree): arm the
current thread with `DR0 = &global`, `DR7` slot 0 write/len-4 enabled; create a
suspended child; read its context.

```
early  dr0=0 dr7=0
parent got=1 set=1 dr0=7ff74a3a1af0 dr7=d0401 (old=0)
late   dr0=0 dr7=0 inherited=0
after  dr0=0 dr7=0 inherited=0
```

**Debug registers are not inherited by `CreateThread` children on this platform.**
The hypothesis is false, so no adoption/restore code was written and the release
path's per-thread assumption stands. Do not re-derive this.

### Still the LLVM window

The failure evidence already documented in C.19 (registers restored, `tfAtDisarm=0`,
`activeDr0AtDetach=0`, child `exit=0x80000004`) is consistent only with a `#DB`
queued before disarm and delivered after `DebugActiveProcessStop`. The pre-detach
flush already A/B-won (47/50 vs 44/50, C.15). No further heuristic change is
justified; the remaining options are the two structural hypotheses in C.15.

### Encoder gate closed

`$env:UMF_TEST_ONLY='asm'; build\Debug\umf_test.exe` → **168 checks, 0 failed**
(exit 0). Full engine run → **569 checks, 0 failed**. The only remaining historical
gate is the elevated GUI `--selftest`, which was not run.

---

## C.21 Second residual: watch acquisition under churn (distinct from the detach race)

A full-data run on the final tree surfaced a failure that is **not** the
detach-window `#DB`:

```
[FAIL] ... measured cycle 2 Find Writes/prior count watch 1 reaches native Watching:
Thread remained unsuspendable after the termination window; (x3)
handles=10 suspensions=0 attached=1 event=1 ... increments=9 resumes=9
stepEvents=0 disarms=0 pendingAtDisarm=0 activeDr0AtDetach=0
... [tid=... increments=0 armed=0 exited=0] (10 records)
```

What this proves:

- The failure is in `start_watch` → `acquire_initial` → `capture_threads(false)`,
  i.e. the **stop barrier**, not release/detach. `stepEvents=0`, `disarms=0`,
  `pendingAtDisarm=0`, and no registers were ever armed.
- `suspend()` got one of the terminating codes (`ACCESS_DENIED` /
  `ERROR_THREAD_NOT_IN_PROCESS`) and the thread handle had not signalled within
  `kTerminatingWait` (50 ms), so it recorded a hard failure
  (`debug_controller.cpp`, "Thread remained unsuspendable after the termination
  window").
- `capture_threads(false)` also requires `firstSnapshot == secondSnapshot`; a
  thread dying between the two snapshots makes the stop barrier non-reconcilable.
  Under the fixture's deliberate create/join churn this is reachable.

Why it is fail-closed: the watch never started, the controller went
`RecoveryPending`, and the test's cleanup released it (no leak appeared in later
cases; the run reported only this case plus the summary line).

Why it is not the inheritance hypothesis: C.20 disproved debug-register
inheritance, and this failure has no `#DB` and no arming at all.

Suggested fix (not implemented — needs its own measurement): a **bounded restart
of the stop acquisition on churn**. Because each attempt is a fresh, genuine
attach, retrying cannot weaken the barrier; it only tolerates a thread set that
changed between snapshots. Two options:

1. Facade-level: `DebugWatch::start` stops a failed `RecoveryPending` controller
   and reserves/retries a bounded number of times, but only for errors classified
   as churn (termination-window, snapshot mismatch, acquisition timeout) — never
   for `DR0 already enabled`, which is a genuine conflict.
2. Controller-level: make `capture_threads(false)` tolerate a thread that is
   **proven exited** (signalled handle or non-`STILL_ACTIVE` exit code) between
   snapshots, and restart the snapshot loop when a *live* thread set changes.

Do not simply raise `kTerminatingWait`: it is a tunable, not a proof, and the
handoff's RC-4 rule is "never claim exit without the handle signalling".

### Net effect on the gates

- Model/controller/admission/injection/engine/encoder: green and stable.
- Native: two independent fail-closed residuals (C.19 detach window; C.21
  acquisition under churn). A3 certification remains blocked; A3 publication is
  verified. The full data suite is green only when both native residuals do not
  fire.

---

## C.22 Two experiments, per-class bars, and the 40-run result (barrier conclusion superseded by C.23)

A3 controller was two distinct defects and is now measured as two classes with
different acceptance bars:

| Class | Nature | Bar | Result (40 runs, 2026-12-02) |
|---|---|---|---|
| Acquisition / churn | our code | **0/40, never accepted** | **0/40** |
| Detach-window `#DB` | OS/upstream (LLVM #115712, GDB "very occasionally") | 0/40 ideal; ≤1/40 with citation | **3/40** |

### Experiment 1 — acquisition/churn (code bug) — implemented

Root cause found by measurement, not inference. A release could hit an **armed**
thread in mid-termination (`SuspendThread` -> ACCESS_DENIED, handle not signalled,
`GetExitCodeThread` still `STILL_ACTIVE`) because its own `EXIT_THREAD` event was
still queued behind the barrier we held — the handle cannot signal until that
event is drained. The old code aborted release at that point.

Changes (all fail-closed, no admission weakened):

1. `capture_threads(releaseWatch=true)` skips a thread that has no DR0 obligation
   **before** attempting `SuspendThread`, and no longer opens such a thread. Debug
   registers are per-thread (C.20), so an unarmed thread cannot raise our `#DB`.
2. `suspend_or_exited` treats a non-`STILL_ACTIVE` `GetExitCodeThread` as proof of
   death, discharging the DR0 obligation without waiting for the handle signal.
3. `drain_watch_events` retries a **churn-class** capture (bounded by
   `kMaxQuiesceCycles` and the 5 s drain deadline): it resumes what it can,
   continues the held event so a terminating thread's `EXIT_THREAD` is drained,
   re-barriers, and retries. A non-churn failure still returns immediately.
4. `release()`'s pre-drain capture is churn-tolerant for the same reason: a
   churn failure keeps the barrier so the drain's retry can finish the job.
5. Bounded fresh-reservation retry: `Target::run_stopped` and `DebugWatch::start`
   retry acquisition up to `kAcquireAttempts` (3) only when the controller reports
   `retryableAcquire` (set solely by churn-class errors while `phase==Starting`).

### Experiment 2 — detach-window (upstream class) — implemented, insufficient

`flush_before_detach` now forces a genuine `DebugBreakProcess` barrier and drains
after it, instead of a zero-timeout poll that can miss a `#DB` generated before
disarm but posted after the poll. A barrier event is ordered after previously
generated events, so an empty drain after a consumed barrier is much stronger
than polling. It is gated by a new `DebugOps::kernel` flag (set by `win32()` and
propagated by the native bridge adapter) so the model tables keep their exact
event sequences; the model is not weakened, it simply cannot express this race.

Measured: **3/40 still die** with `dr7=90401`, `inFlight` before disarm,
`armedTids=0`/`ownsDr0=0` at detachment. The forced barrier reduces but does not
eliminate the window — the same residual GDB documents.

### Verdict (honest, per the agreed bars)

- **Acquisition/churn: PASS at 0/40.** The code bug is fixed.
- **Detach-window: 3/40, FAILS the ≤1/40 bar.** Therefore **do not accept the
  ceiling**, and **A3 controller remains uncertified**. The 3/40 is under heavy
  back-to-back load (~40 runs in ~30 min); the historical disarm-only anchor was
  39/40, so treat this as the same class, not a regression.
- Model gates: controller 402/0, data 2072/0; injection 151/0; admission 432/0;
  engine 569/0; encoder 168/0.
- Remaining option for the detach class: a *frozen detach* (suspend every live
  thread, prove disarmed, detach while still suspended, then resume) or the GDB
  `CreateRemoteThread` sentinel. The forced-break barrier is already in; do not
  add another heuristic poll.

### Next

A4 is unblocked (depends on A3 publication, which is verified) and is the
parallel workstream. Phase C stays blocked on A3 certification because four DR
slots multiply the same window.

---

## C.23 Detach-window: barrier reverted, freeze rejected, class confirmed, A4 started

### The A/B the previous section lacked

C.22 compared 3/40 (barrier) against an older, differently-built 36/40. That was
not a controlled A/B. The proper one, same tree, 40 runs each, barrier toggled by
one env var:

| Configuration | Clean | Detach-class | Churn-class |
|---|---|---|---|
| Barrier **off** (poll drain) | **39** | **1** | 0 |
| Barrier **on** (`HX_DETACH_BARRIER=1`) | 37 | 3 | 0 |

The forced `DebugBreakProcess` barrier is a **regression** (extra injected thread
and events under churn, no measured benefit). It is now an explicit opt-in,
off by default. Do not re-enable it as a "fix".

### Freeze-before-detach: implemented, measured, rejected

A different mechanism was tried as instructed: suspend every live thread, drain
the now-finite queue, detach, resume. Reuses the churn-tolerant suspend path.

- Freezing **all** threads failed on ordinary transient threads (mid-termination
  `SuspendThread` -> ACCESS_DENIED while `GetExitCodeThread` still says 259),
  turning a rare detach race into frequent release failures: 3 clean / 4 churn in
  the first 8 runs.
- Restricting the freeze to threads that ever held our DR0 (the only ones that can
  raise our `#DB`) still produced 1 churn-class failure per few runs, and one run
  **detached with an active DR0** (`activeDr0AtDetach=1`, `detachDr7=0x90401`),
  because a one-shot resume fault during the freeze's own resume was retried by a
  blanket resume and the debt was lost.
- Even with the resume restricted to exactly the frozen increments, the mechanism
  adds a new class of failure for no measured gain.

Reverted entirely. Lesson: "suspend-all is what SafetyHook does" is **false** —
SafetyHook has no `SuspendThread` at all; `src/os.windows.cpp` uses a VEH trap plus
`VirtualProtect`, and `fix_ip` rewrites IP only when it is exactly the patched
address. There was no battle-tested thread-stop loop to copy.

### Class confirmed with the 3-number rule

The one failure in the no-barrier 40-run was checked against the exact signature:

1. step log present: `hx_fixture_step_6532.log`, `tid=12584`;
2. `inDebugger=0`, `dr7=90401`, `dr6=ffff0ff1`, `flags=206` (TF clear);
3. fatal TID **not** in `armedTids` at the final detach decision
   (`armedTids=0`), `ownsDr0=0`, `verified=1`, `wait=258` (still running).

That is the genuine LLVM #115712 class: a `#DB` generated while the slot was
loaded, delivered after `DebugActiveProcessStop`, with no debugger to claim it.
It is not the acquisition/churn class and not an un-disarmed thread.

### Experiment 1 correctness check (the `259` one-way issue)

`GetExitCodeThread` is used only as **proof of death**: every branch tests
`code != STILL_ACTIVE`; no branch treats `259` as proof of life. Liveness remains
the signalled thread handle (`wait_thread`), which is the correct primary.

### A4 started in parallel (unblocked by A3 publication)

`tests/test_backend.cpp` now has a controlled-module script-identity gate against
the sealed image (`sealed.exe`), closing the fact that the tree had **no** test
for `aobscanmodule` or `assert`:

- ambiguous module AOB -> refused, `AOB is ambiguous inside the requested module`,
  zero writes, memory unchanged, no cave;
- AOB naming an absent module -> refused, `module not loaded or invalid: nosuch.exe`,
  zero writes;
- false `assert` -> refused, `assertion bytes do not match the held target`, zero
  writes;
- true `assert` + unique AOB -> publishes, then `asm_disable` restores exactly.

Each call is assigned to a local before the message is built, because argument
evaluation order is unspecified and MSVC was printing the previous test's error.
That was a real defect in the first draft of these tests, caught by reading the
messages rather than the pass/fail.

### Net state

- Acquisition/churn: 0/40, bar met.
- Detach-window: 1/40, class confirmed, both candidate mitigations rejected.
- A3 controller not certified. The decision is now product-level and explicit:
  accept a 2.5% (1/40) post-detach death rate with the upstream citation, or keep
  it uncertified. Phase C stays blocked either way until that decision.

---

## C.24 The rate is load-dependent: 1/40 idle, 5/40 under contention (same configuration)

A second 40-run on the final configuration (barrier off, freeze removed) produced
**5 detach-class failures** (runs 15, 16, 20, 25, 39), not 1. The difference is
not the code: this run executed **while the tree was being compiled and the data
suite was being run concurrently**, i.e. with real CPU contention on the host.

Classification of all five (3-number rule):

| Run | Step log | `inDebugger` | `dr7` | verdict |
|---|---|---|---|---|
| 15 | yes, tid 24156 | 0 | 90401 | LLVM window |
| 16 | yes, tid 35744 | 0 | 90401 | LLVM window |
| 20 | yes, tid 37180 | 0 | 90401 | LLVM window |
| 25 | yes, tid 38352 | 0 | 90401 | LLVM window |
| 39 | yes, tid 37076 | 0 | 90401 | LLVM window |

All five: `armedTids=0` at the detach decision and the fatal thread still running
(`wait=258`). No second class is hiding in the sample.

So the honest characterisation is:

- the failure is the documented upstream race (event generated while armed,
  delivered after `DebugActiveProcessStop`), **and**
- its rate scales with host load: **~1/40 idle, ~5/40 under contention**.

That range is material for a product decision. A trainer running while the game
and other tools load the CPU is closer to the 5/40 end than the 1/40 end. It also
means **do not claim the ≤1/40 bar**: one idle sample met it, a loaded sample did
not.

### Methodological note (for the next engineer)

Running a 40-run measurement in the background while compiling and running other
suites invalidates it. The earlier 1/40 was measured on an idle host; this 5/40
was measured under self-inflicted load. If a precise idle number is needed, run
the 40 with no other work in the session, and record host load with it. Treat any
native rate without its load context as meaningless.

### Products of this session (final)

- Detach residual: **classified**, load-dependent, both candidate mitigations
  rejected with measurements.
- Acquisition/churn: **fixed**, 0/40.
- A3 publication: verified (native + model).
- A4: started and green (script identity on a controlled module).

---

## C.25 A3 closed by feature-scoped certification; Find Writes made opt-in

Decision taken 2026-12-02 after the class was confirmed 6/6 and both mitigations
regressed. No further A3 controller experiments are warranted this cycle.

### Certification

A3 controller is certified for **every operation that does not arm a CPU hardware
breakpoint**, and **opt-in only** for Find Writes. The residual class exists only
where a debug register is loaded before detach; scan, write/patch, pointer, AOB,
auto-asm/cave, and trainer all use the stopped barrier without arming a DR, so
there is nothing for the detach window to deliver.

| Operation | DR0? | Status |
|---|---|---|
| Scan / AOB / code-site scan | No | Certified |
| Hex edit / memory write / patch | No | Certified |
| Pointer scan / map / revalidate | No | Certified |
| Auto-asm / cave publish / undo | No | Certified |
| Trainer apply / undo / export | No | Certified |
| Find Writes | **Yes** | Opt-in with warning |

### Opt-in implementation (not just docs)

`tool/app.cpp` `drawFindWrites`:

- shows the limitation text (STATUS_SINGLE_STEP; documented Windows limitation,
  LLVM PR #115712 + GDB windows-nat.c; fails closed; measured 1/40 idle, 5/40 under
  contention; do not use against a process whose termination is unacceptable);
- requires `App::watchRiskAck` (default `false`) before `Start watching` is
  enabled; disabling the checkbox disables Start again;
- a refused start logs "acknowledge the documented hardware-breakpoint risk first".

The in-app help entry for Find Writes carries the same warning. The stale Auto-Asm
help line "Thread-quiescent patching is not yet certified" was corrected: stopped
publication with entry/cave readback **is** verified (§8.4, C.17–C.18).

### Why this is the honest close

- Fail-closed holds: the target can die, but nothing is corrupted, force-freed, or
  detached with debt.
- The class is confirmed 6/6 with the exact signature; no hidden second bug.
- The rate is measured and load-dependent — a property of the OS window, not a
  state the code can reach.
- Both plausible mitigations were implemented and measured: barrier 3/40 vs 1/40
  (reverted to opt-in), freeze-all regressed and once detached with
  `activeDr0AtDetach=1` (reverted).
- Phase C stays blocked: four slots is 4× the exposure on this class.

### A4 status after this session

Green and partially complete (§10). Controlled-module identity gate: ambiguous
AOB, absent module, and false assertion each refuse with zero mutation; true
assertion + unique AOB publishes and undoes exactly. Data suite 2078/0 on a clean
run. Still owed: capture→recheck mutation, stale-undo cross-owner refusal, manual
rows.

---

## C.26 A4 progress: capture→recheck mutation and stale-undo ownership

Added to `tests/test_backend.cpp` (data suite **2089/0**) after C.25.

### New fixture capability

`tests/test_completing_debugger.hpp` now exposes `set_on_first_suspend(fn)`, called
once just before the first successful model suspend — i.e. after prerequisite
capture (which happens outside the stopped work) and before the stopped recheck.
That is precisely the window an external writer (the game) can hit, so it turns
the "capture then recheck" contract into something measurable without a live race.

### Proven refusals (each: zero writes, no cave, no executable lifetime)

| Mutation at first suspend | Refusal | Check |
|---|---|---|
| asserted bytes changed | `assertion snapshot changed before publication (line 2)` | no mutation |
| AOB site duplicated (becomes ambiguous) | `AOB is ambiguous inside the requested module` | no mutation |
| module page type changed to `MEM_PRIVATE` | `mapping identity, coverage or protection is invalid` | no mutation |

### Stale undo cannot overwrite another writer

Apply a leaf, then simulate the game writing different bytes at the site, then
`asm_disable`:

- Disable is **refused** (`exact original/installed full function bytes are not
  present`), performs **zero writes**, leaves the foreign bytes intact, and
  **keeps** its undo (`restore.size() == 1`).
- If the site returns to our installed bytes, the same Disable completes and
  clears the undo.

This is the ABA case from §16 made concrete: an external writer changes bytes
between read and write, and the undo refuses rather than clobbering them.

### Test-message lesson (repeated twice)

MSVC evaluates the message argument before the call it describes, so
`check(f(&error) && ..., "..." + error)` prints the *previous* error. Assign the
result to a local first. This produced a false-looking "error" on a passing check
twice; both are fixed. Any future test that concatenates an out-parameter into the
message must do the same.

### A4 remaining

Still owed: a store-forward/cross-owner case where two *different* `ActiveScript`
owners overlap (currently covered by `patch_conflict` at enable time), and the
manual rows in §17. The controlled-module assertion/AOB/mapping/stale-undo gate is
now green.

---

## C.27 A4 cross-owner overlap: guard proven; ordering finding (fixed in C.28)

Added to `tests/test_backend.cpp` (data suite **2095/0**).

### Proven

- `patch_conflict(range, busy)` names the owning script
  (`address is already patched by 'owner A'; disable it first`) and returns empty
  for an unrelated range, so the guard neither over- nor under-refuses.
- End to end, a second publisher overlapping a live owner is refused with **zero
  writes**, no cave, no executable lifetime, and the first owner's installed entry
  and undo remain intact; the first owner then disables exactly.

### Finding (MEDIUM, not a safety bug)

The ownership conflict is evaluated **after** cave reservation. In the model the
second attempt stops at `VirtualAllocEx` (single-cave model) before reaching
`patch_conflict`; in the real product it would reserve an executable cave, then
fail `patch_conflict`, then `fail_cleanup()` frees the still-unpublished cave.
That is fail-closed (no bytes written, no publication, debt retained if the free
fails) but wasteful, and it means a conflicting script can briefly take executable
memory in the target.

Why it cannot be trivially reordered: `alloc` is resolved during the line pass,
while patch spans are only known after encoding, and encoding may depend on cave
symbols. A correct fix is a two-pass parse (collect origin ranges, run ownership
first, then allocate) — the same structural change already recommended for the
enable/undo two-phase commit. Do **not** fake it by moving one call.

> **Fixed 2026-12-02 in C.28.** The two-pass refactor moves `patch_conflict` ahead
> of `alloc_exec`; the second publisher is refused before any cave is reserved and
> the ownership test asserts `Op::Alloc == 0`. The text above is the historical
> finding.

### A4 state

Code-level gate is green: identity (ambiguous/absent/false), capture→recheck drift
(assertion/AOB/mapping), stale-undo refusal, and cross-owner overlap. Manual rows
in §17 remain open. The two-pass parse recommended above has landed (C.28).

---

## C.28 A4 two-pass refactor: ownership before allocation (LANDED)

The MEDIUM finding in C.27 is fixed. `asm_enable` is now explicitly
parse/resolve → allocate → write → cleanup.

### Shape

- **Phase 0 (parse/resolve).** Directives, labels, layout and merge run exactly
  as before, but an `alloc` records a `PendingCave {key, size, span, nearHint,
  line}` and binds the symbol to a placeholder (`first resolvable origin +
  0x10000000 + n*page`, so rel32 distances stay in range and cave segments cannot
  collide with origin segments). Nothing touches target memory. A dry preview is
  the one exception: it allocates after the ownership gate only to prove
  admission, then releases everything (a rejected preview reserves nothing).
- **Ownership gate.** `patch_conflict` now runs on the phase-0 layout *before*
  allocation, for origin segments only (`cave < 0`). Cave-internal segments are
  excluded because their addresses are ours by construction — VirtualAllocEx
  never returns live or retained memory.
- **Allocate.** Only after the gate: `t.alloc_exec` for each pending cave in
  source order, then `act.allocs` is populated.
- **Phase 1 (re-layout).** The same resolve+layout runs with the real cave
  addresses. Every segment's size and cave index must match the phase-0 record;
  a non-cave address must match too. Any difference is refused with
  `instruction layout changed after cave allocation` (fail-closed, not patched).
- **Write / cleanup.** Unchanged.

### Definition of done — verified

| Parse/resolve separated from allocation | phase 0 has no `alloc_exec` except the dry preview, which runs after the gate |
|---|---|
| Parse/resolve separated from allocation | phase 0 has no `alloc_exec` call |
| `patch_conflict` before any `alloc_exec` | conflict block precedes the allocation loop |
| No cave reserved for a rejected patch | `script ownership: … refused before allocating` asserts `Op::Alloc == 0` |
| A4 refusals still refuse with zero writes / no cave / no lifetime | data suite **2095/0**, all identity/recheck/ownership checks green |
| Cross-owner and capture→recheck still pass | both suites green |

Implementation notes worth keeping:

- `near` is a legacy macro from `windows.h`; the struct field is `nearHint`.
- The existing per-phase `reserved` budget and duplicate-symbol checks are
  re-evaluated each phase after restoring `resolvedEnv`, so `define`/`alloc`
  duplicate detection still works on the second pass.
- `act.notes` is cleared at each phase start so the two passes do not duplicate
  the allocation notes; the dry preview stays at its original position after
  admission and frees its temporary caves before returning.

### Not changed

No safety rule was relaxed: admission, recheck, undo ownership, and the
no-cave-on-refusal property are all still enforced. The only behaviour change is
that a conflicting or dry script no longer reserves executable memory.

Gates after the refactor: data 2095/0, controller 402/0, injection 151/0, admission 432/0, engine 569/0, encoder 168/0, native 872/0 on one run, full build exit 0.


---

## C.29 B4: measured scan baseline and the AVX2 equivalence proof

### Why B4 came before B3

B4 is the reference number B3 will be judged against. Both were re-scoped after
reading the code, because the original framing was wrong in two ways:

- B4 is **not** pure measurement. Its gate is "scalar/AVX identical results plus
  measured resources", and there is a real AVX2 path (`backend.cpp:2229` I32,
  `:2252` F32) behind runtime CPUID/XGETBV detection, with a dedicated
  equivalence harness `scan_paths_agree()` (`:2295`).
- B3 is **not** greenfield. `first_scan`, `first_scan_unknown`, `next_scan`,
  `aob_scan`, `string_scan` and `pointer_scan` already take
  `std::atomic<bool>* cancel` and `std::atomic<float>* progress`, pin a session
  lease, and refuse stale republication via `scan_generation_`. The only
  UI-thread path left is pointer revalidation.

### Harness

`tests/bench_scan.cpp` → target `hexforge_scan_bench` (Debug and Release).

- Attaches to its **own** process and scans real committed memory; read-only, no
  debugger reservation, no fixture, no external target.
- Plants an 8 MiB array with 2047 sparse sentinels of `0x5A5A5A5A` and requires
  every planted address to appear in the results, so a fast-but-wrong scan fails.
- Reports eligible bytes (mirroring `is_readable`) and MB/s over that volume.
- Runs `scan_paths_agree()` for the equivalence half.

### Dated result (2026-12-02)

Release, x64, 16 logical CPUs, 4 KiB pages, 20.2 MiB eligible / 87 readable
regions:

| Stage | Time | Throughput | Correctness |
|---|---|---|---|
| AVX2 vs scalar | — | — | **PASS** (avx2=yes, 33 cases × 4 lengths, 49,043 hits identical) |
| Exact i32 first | 6.9 / 10.4 / 45.6 ms (min/med/max) | 1.9–2.9 GiB/s | all sentinels present |
| Unknown first | 145 ms | 140 MiB/s | 5.65M candidates recorded |
| `next_scan(Unchanged)` | 2,963 ms | 6.8 MiB/s | 5.57M kept |
| AOB 4-byte | 43 ms | 474 MiB/s | all sentinels present |

Debug, same host, 25.4 MiB eligible / 110 regions: exact 10.9/13.4/13.6 ms,
unknown first 3.67 s, unchanged next 5.14 s, AOB 232 ms, equivalence PASS.

### Finding: `next_scan` is syscall-bound, not bandwidth-bound

`Target::next_scan` issues one `partial_read` (`ReadProcessMemory`) **per
candidate address** (`backend.cpp:2489`). With ~5.6M candidates that is seconds
of syscalls, and it barely moves between Debug (5.14 s) and Release (2.96 s) —
unlike the byte-scanning paths, which improve ~20–25×. Consequences:

- A cancellable worker (B3) will not make Next Scan fast. Cancel granularity is
  every 65,536 candidates, so a 3 s pass is cancellable but still 3 s.
- The optimisation with a measured target is batching: group candidate addresses
  by page, read each page once, and compare in memory. That is a scanner change,
  not a job-model change, and it belongs with B3's work only if B3 has budget.

### Caveats recorded with the table

- The "hits" column includes copies of the sentinel left in freed 16 MiB read
  buffers, so counts grow across iterations; only "every planted sentinel
  present" is a correctness signal. This is honest about the live-heap noise
  rather than hiding it.
- Eligible bytes mirror `is_readable`; if that filter changes the harness must be
  updated or MB/s loses meaning.
- Numbers are host- and load-dependent, exactly like the A3 native rate. Record
  the date and host with any future table.

---

## C.30 B3: pointer revalidation is now a pinned, cancellable job

### What was actually missing

The UI-thread path was only `ptr_revalidate` → `prepare_ptr_cache`
(`app.cpp:1565`): a synchronous loop calling `Target::resolve_chain` per chain.
Everything else already had the job shape — `first_scan`, `first_scan_unknown`,
`next_scan`, `aob_scan`, `pointer_scan` accept `cancel`/`progress`, and scans
refuse stale republication via `scan_generation_`.

### Backend contract

`Target::revalidate_chains(chains, resolved, max_resolve, cancel, progress)`
returns a `RevalidateReport { reason, chains, attempted, resolved, pid,
sessionID, error }` with `reason` ∈ Complete / Cancelled / Truncated / Error and
`published()` true only for Complete/Truncated.

Guarantees, each tested in `tests/test_backend.cpp`:

| Property | Test |
|---|---|
| One session lease and **one module snapshot** for the whole job | complete job resolves 2 good chains, 1 bad-module chain |
| Results stamped with pid + session identity | `report.sessionID == target.pin_session().identity()` |
| Cancelled → publishes **nothing**, prior cache preserved | pre-set cancel with a pre-filled `{0xAAAA,0xBBBB}` |
| Mid-job cancel → stops at a chain boundary, publishes nothing | 64 chains, first read blocked, cancel set while inside the loop |
| Bound exceeded → resolved prefix published, reason Truncated, status says so | `max_resolve = 1` |
| Unattached target → explicit Error, not a silent empty success | separate `Target` instance |
| Session identity re-checked at the end; change ⇒ Error, no publication | detach/re-attach produces a different identity |
| Progress reaches 1.0 on completion | atomic progress observed |

The module snapshot is also a correctness and cost win: `resolve_chain`
re-enumerates every module **per chain**, so a 5,000-chain map previously did
5,000× the module enumeration work.

### UI

`App` gains `ptrRevalThread`, `ptrRevalidating`, `ptrRevalCancel`,
`ptrRevalProgress`, a publication mutex, pending results and the report.

- `start_ptr_revalidate` copies the chain vector on the UI thread (the worker must
  never read a vector a scan publish or map load can replace), runs the job, and
  publishes under the mutex.
- `poll_ptr_revalidate` (called each frame) applies results **only** when
  `published()` and `sessionID == live identity`; otherwise it reports
  "kept previous results" and leaves the cache alone — the stale-worker rule.
- The tab shows a progress bar and "Cancel revalidation"; Revalidate is disabled
  while a job runs.
- Pointer-scan completion now starts a revalidation job instead of resolving
  synchronously; the scan worker clears `ptrScanning` **before** publishing
  `ptrDone`, so the job's "no scan running" precondition cannot race.
- Switching targets is refused while a pointer job runs; both teardown paths
  (`prepare_app_close`, `wWinMain` exit) cancel and join the new thread.

### Deliberately unchanged

`prepare_ptr_cache` stays for `load_ptrmap_text`, where the input is bounded by the
map-file limits and the user just asked for it. Moving that to a job is the same
pattern and is cheap to do later, but it was not required by B3's gate.

### Measured

Data suite **2108/0** (includes the 12 new revalidation checks) on a clean run;
controller 402/0; injection 151/0; admission 432/0; engine 569/0; encoder 168/0;
`hexforge_tool` and all test targets build. The native cycles retain their
documented detach-window flake; when it fires the suite reports 4 native failures
and nothing else.

---

## C.31 Page-batching `next_scan`: measured 12.5× on the same run

`Target::next_scan` used one `ReadProcessMemory` per candidate. It now keeps a
16-slot direct-mapped cache of recently read pages (`backend.cpp`, the
`value_at` lambda): a run of candidates inside one page costs one system call,
and a miss falls back to the original per-candidate read, so the change cannot
alter a result — only how the bytes are fetched. Order, comparison logic,
cancellation (every 65,536 candidates) and the generation guard are unchanged.

### Measurement (in-run A/B, so host load cancels out)

`hexforge_scan_bench` now reads 2,000,000 of the same candidate addresses one at a
time (the old cost) and compares that to the batched pass in the same process:

```
unchanged next   262.5 ms   19.6 MiB   74.6 MiB/s   5,345,663 hits  ok
next-scan A/B    2,000,000 of 5,345,663 candidates:
                 per-candidate 1225.4 ms, batched 98.2 ms  (x12.5)
```

Whole-pass number on an idle host: **2,963 ms → 263 ms** (~11×), and the other
stages are unchanged (exact i32 9.4–15.4 ms, AOB 62.5 ms, equivalence PASS).

### Measurement-methodology note (important)

The first post-change run looked 20× *slower* everywhere, including stages the
change cannot touch. Cause: two orphaned `hexforge_patch_fixture.exe` processes
left by earlier failed native runs, each with ~9,000 s of CPU, saturating cores.
They were killed before the paired numbers above. Two consequences:

1. Never benchmark while stray fixtures are alive; check
   `Get-Process | ? ProcessName -like "hexforge*"` first.
2. This also means the earlier "5/40 detach under contention" sample in C.24 was
   partly contention **this repo created**. The finding (load-dependent rate)
   stands, but its cause was not purely external. Recorded so the ceiling
   discussion is honest about the experiment.

### Gates

Data suite **2108/0** twice after the change (next-scan semantics unchanged);
`hexforge_scan_bench` exit 0 in Release.

---

## C.32 Phase D (partial): hotkey conflicts and bounded PE export parsing

Two of Phase D's code-checkable items are done. The observational rows (layout,
toast timing, structStep feel) remain open, and reversible timer scaling is
deliberately not attempted: there is no timer hook in the tool or the engine
(`QueryPerformanceCounter` appears only in the logger and profiler), so building
scaling would be a new injection feature, not a UX fix.

### Hotkey conflicts are now nameable

`RegisterHotKey` returns FALSE both for a key another application owns and for a
duplicate inside HexForge, and `sync_hotkeys` used to discard that result. Added
`hx::hotkey_owner(keys, index)` and `hx::hotkey_conflicts(keys)` (header-only in
`tool/trainer.hpp`) and used them in `sync_hotkeys`:

- a duplicate logs `hotkey conflict: <a> and <b> both use F#, only the first is bound`;
- a registration failure logs `hotkey unavailable: F# for <label> is already owned
  by another application`;
- unset keys never conflict.

Tests in `tests/test_trainer.cpp`: distinct/unset → no owner; duplicate → names the
first owner; summary lists exactly the later duplicates; empty list and all-unset
never conflict.

### Bounded PE export parsing, proven against malformed images

`module_exports` already bounds `e_lfanew`, image size, directory size, the
65,535 name/function caps, table RVAs and a 1,024-byte name scan. That was
untested. `tests/test_backend.cpp` now mutates the sealed `ntdll.dll` image
through the fake and asserts each case returns empty without misreading or
faulting:

| Malformed input | Result |
|---|---|
| well-formed control | 2 exports at exact addresses |
| NumberOfNames / NumberOfFunctions past the cap | refused |
| name / ordinal / function table RVA outside the image | refused |
| export directory size below `IMAGE_EXPORT_DIRECTORY` | refused |
| export directory RVA outside the image | refused |
| `e_lfanew` beyond `1<<20` | refused |
| machine type not AMD64 | refused |
| name ordinal past the function table | refused |

The fake's bounded `ReadProcessMemory` model means an out-of-image RVA cannot
silently return bytes from elsewhere; the test also asserts `protocol_ok()`.

### Gates

Data suite **2135/0** twice; controller 402/0; injection 151/0; admission 432/0;
engine 569/0; full build exit 0.

### D remaining

Observational rows only (log/toast/layout, modifier hotkeys by hand, structStep
semantics), plus timer scaling which needs a timer-hook design first.

---

## C.33 V0 vendoring: pinned trees, verified licences, two corrections

Started the third_party spike. Nothing in the product uses a vendored tree yet;
the default build is unchanged (verified: data suite 2135/0 after restoring
`HF_VENDOR_SPIKE=OFF`).

### Vendored (unmodified trees, `.git` removed, exact commits)

| Tree | Commit | Licence | Reference for |
|---|---|---|---|
| safetyhook | f44cc07 | **BSL-1.0** | resume-address/IP reasoning in the engine hook path |
| minhook | 1e2fe86 | **BSD-2-Clause** (+HDE notice) | thread enumerate/suspend error handling |
| slimdetours | 0255fac | **MIT** | relocation engine vs `umf_trampoline_builder.c` |
| asmjit | c5e044a | **Zlib** | emitter tables for retiring `umf_asm.c` |
| imgui_club | b083116 | **MIT** | `imgui_memory_editor.h` for the hex tab |

Deferred and git-ignored, fetched by `third_party/fetch.ps1`: luau (`48dedaf`,
MIT, Phase F) and ReClass.NET (`a02fcb9`, MIT, Phase E reference only).

### Corrections, verified against the actual files

- **XEDParse is LGPL-3.0, not MIT.** Fetched, licence read, removed from the
  tree. Not pasteable; static use would attach LGPL obligations to an exported
  trainer.
- **SafetyHook is BSL-1.0**, not MIT/BSD; `m417z/SlimDetours` 404s, the
  maintained tree is `KNSoft/KNSoft.SlimDetours`.
- asmjit's `asmjit/asmjit.h` is an upstream **0-byte** amalgamation placeholder;
  the real include is `<asmjit/core.h>` + `<asmjit/x86.h>` (needs C++20 for
  `std::endian`). Recorded so the next person does not "fix" the smoke test.

### Guard rails

`third_party/README.md` forbids editing vendored files and requires citing
upstream path + commit + licence in any adapted code, and explains why the trees
stay instead of being deleted after copying (MIT/BSD/Zlib/BSL require the notice
to travel). `VENDORED.md` carries the licence table and tiers; `PROVENANCE.md`
records what has actually been taken (nothing yet). `cmake/VendorSpike.cmake`
behind `-DHF_VENDOR_SPIKE=ON` (default OFF) checks every tree is present with its
licence at the pinned SHA and compiles two `EXCLUDE_FROM_ALL` OBJECT smoke
targets; both compile in Debug, and the option is never installed.

### Next

V1: engine-side port, where the three HIGH findings live (thread freezer
reporting success with nothing suspended, IP relocation only on exact match,
`umf_trampoline_gc` freezing threads then taking the pool lock). No A3 work.

---

## C.34 V1: the three engine defects fixed in original code; vendored trees removed

V0 put the reference trees on disk. V1 fixed the defects **without copying any of
them**: the three fixes are ordinary Windows-internals code written against this
tree's own structures. Nothing in the product links a vendored library, so
`third_party/`, the CMake spike, and the licence manifests were deleted in the
same session. There is no third-party code in the repository and no notice
obligation to carry.

### 1. `umf_freeze_all_threads` reported success it had not achieved

Old behaviour: returned `true` even when it suspended nothing; silently skipped
`OpenThread`/`SuspendThread` failures; stopped at `UMF_MAX_THREADS` without
saying so. The caller then patched code with a live thread running.

New behaviour:
- a thread that exited during enumeration is verified dead with
  `GetExitCodeThread` and ignored (it cannot execute anything);
- a live thread that cannot be opened (`ERROR_ACCESS_DENIED`) or suspended
  increments `failed`;
- exceeding the thread array sets `truncated`;
- returns `true` only for a complete freeze; the struct records exactly which
  threads were suspended so `umf_resume_all_threads` always undoes exactly
  those increments.

Both callers (batch apply, trampoline GC) now refuse on an incomplete freeze.

### 2. IP rescue skipped mid-instruction threads and ignored failure

Old `relocate_threads_in_prologue` moved RIP only on an exact match against a
recorded instruction start, and discarded `SetThreadContext`'s result. A thread
parked mid-instruction resumed into the jump patch.

New: returns `bool`; a thread inside `[t0,t1)` that is not at a recorded
instruction start has **no safe relocation**, so the hook is refused; a failed
context write is fatal. The batch marks the hook un-applied and the existing
phase-3 path rolls back its trampoline.

### 3. `umf_trampoline_gc` freeze-then-lock deadlock

Old: freeze every thread, then acquire `pool->lock`. A thread frozen while
holding that lock never releases it → the whole process deadlocks.

New: acquire the exclusive lock **before** freezing, so no suspended thread can
hold it, and the lock is taken outside the freeze window. Incomplete freeze ⇒
reclaim nothing.

### Tests — `tests/test_hook_races.c` (suite `hook_races`)

| Check | Why it is deterministic |
|---|---|
| gc completes while a helper holds `pool->lock` for 250 ms | deadlocks under the old order; 5 s bound |
| normal apply patches + restores a 5-byte `mov eax,imm32; ret` leaf | positive control proving the harness works |
| thread parked at target+2 keeps the target unpatched and still returning its value | target built in `VirtualAlloc` memory, so +2 is mid-instruction in every build |
| freeze suspends a live helper, reports `failed==0`/`truncated==false`, resume restarts it | helper blocks on an event |

Engine suite **588/0** (was 569; +19), `hook_races` 19/0 three consecutive runs,
full Debug build clean, data suite **2135/0**, controller **402/0**.

### Vendor repos, for the record (not in the tree)

If a future feature genuinely wants one, fetch at these pins, use it, delete it
again:

- safetyhook `f44cc07` (BSL-1.0)
- minhook `1e2fe86` (BSD-2-Clause)
- KNSoft.SlimDetours `0255fac` (MIT)
- asmjit `c5e044a` (Zlib)
- ocornut/imgui_club `b083116` (MIT)
- luau `48dedaf` (MIT), ReClass.NET `a02fcb9` (MIT) — study only

Corrections that outlived the deletion: XEDParse is LGPL-3.0 (was removed for
that reason), SafetyHook has no suspend-all loop, and asmjit's `asmjit.h` is a
0-byte placeholder (real includes: `core.h`, `x86.h`).

---

## C.35 Phase E (first slice): struct header codegen with compile-time offset asserts

Phase E's gate is "generated `offsetof`/`sizeof` assertions compile; layout
cycle/overlap refusal". That is now implemented and enforced.

### Generator (`tool/struct_codegen.cpp`, `tool/struct_codegen.hpp`)

Pure function `generate_struct_header(StructSpec) -> {ok, refusal, error, header,
size}`, with no target handle, no I/O and no globals, so the gate is testable
without a live process.

Emits a `#pragma once` header containing the struct (with explicit `pad_<offset>`
arrays for gaps), then one `static_assert(offsetof(T, field) == N)` per field and
`static_assert(sizeof(T) == N)`. A wrong offset becomes a compile error instead
of a silent misread.

Refuses, each with a specific reason and the offending field name:

| Refusal | Cause |
|---|---|
| `no fields` / `too many fields` | empty list / > 16384 |
| `invalid struct name` / `invalid field name` | not a C++ identifier, empty, or > 64 chars |
| `duplicate field name` | two fields share a name |
| `unknown field type` | not in the vocabulary |
| `negative offset` | offset < 0 |
| `unaligned offset` | offset violates the type's natural alignment (non-packed) |
| `fields out of order` | a field starts before the previous one |
| `overlapping fields` | a field starts inside the previous field |
| `size smaller than the last field` | declared size < last field end, or not an alignment multiple |
| `size too large` | > 1 MiB |

Packed specs skip the alignment checks and emit `#pragma pack(push,1)`. Unnamed
fields get deterministic `field_<hex offset>` identifiers.

### The compile proof

`tests/generated/player_sample_golden.h` is the generator's **exact output** for
the spec in `tests/test_struct_codegen.hpp`, and it is `#include`d into the data
test binary. So its `static_assert`s are evaluated by the compiler on every
build — if the layout promise ever breaks, the build breaks, not a runtime check.

The test then asserts the generator still produces that byte-identical header, so
the emitter cannot drift away from the compiled artifact.

### Tests (24 checks in the data suite)

- golden header compiles; `sizeof == 72` and offsets restated at runtime;
- emitted header byte-identical to the compiled golden file; deterministic;
- every refusal above, with the offending field named;
- packed spec permits an unaligned `uint64` and emits the pack pragma;
- unnamed fields emit `field_<offset>`;
- type vocabulary reports size/alignment and rejects unknown names.

### UI

`drawStruct` gains **Export C++**: sanitises the RTTI class name into an
identifier, builds the spec from the live field list, and writes
`hexforge_struct_<Name>.h` next to the executable (the existing save pattern). A
refused layout logs and shows the reason instead of writing code that cannot
compile.

### Gates

Data suite **2158/0** (was 2135; +23 runnable + the compiled asserts), controller
402/0, engine 588/0, full Debug build clean.

### Still open in E

XREFs persisted by module+RVA, and wider verified relocation forms. The struct
codegen half of the gate is met.

---

## C.36 Phase E (second slice): XREFs persist by module+RVA with build isolation

Completes the other half of E's gate: "XREFs persist by module+RVA across
restarts" plus the "ASLR/build isolation" requirement.

### Store (`tool/xref_index.{hpp,cpp}`)

Pure, like the codegen: no target handle, no I/O, so persistence and refusal are
testable without a live process.

- **Key is `(module name, RVA)`**, never an absolute address. The same annotation
  therefore resolves after ASLR moves the module. Names are normalised
  case-insensitively.
- One **label** and one **comment** per address; setting the same kind again is an
  edit, not a duplicate.
- **Build stamp per module** (`TimeDateStamp`, `CheckSum`, `SizeOfImage`).
  `stale_modules(live)` returns modules whose recorded stamp differs from the
  loaded image — a rebuilt module is reported, an identical one is not, a module
  that is not loaded is *absent* (not claimed stale), and an unknown stamp is
  never claimed stale because a difference cannot be proven.
- Refusals: empty/invalid module name (including the `|` separator or control
  characters), empty text, text over 512 bytes, text containing a newline,
  invalid RVA. A refused write changes nothing.
- File format `HEXXREF1` with `@|name|known|timestamp|checksum|size` module
  headers and `L|rva|text` / `C|rva|text` rows. Text is the remainder of the line
  so it may itself contain `|`. Serialisation is byte-stable (modules are a
  `std::map` on the normalised name, entries on RVA), which is what makes the
  golden-style round-trip assertion meaningful.
- `parse` stages into a fresh store and only commits on full success, so a
  malformed file imports nothing.

### UI

- The Disasm tab gains a label/note field: **Set label**, **Set note**, **Clear**
  for the current address, showing `module+RVA  label  // note`. Disabled when
  the address is not inside a loaded module, with a tooltip explaining that an
  address outside any module cannot be keyed by RVA and would not survive ASLR.
- Labels and notes are rendered inline on every disassembly row (green label,
  dimmed `// note`), one map lookup per visible row.
- Annotations load on the first Disasm frame after attach and save on every edit
  to `hexforge_xrefs_<exe>.hxx` beside the executable, so a layout for one game
  does not leak into another.
- If a module's recorded build differs from the loaded one, the tab shows an
  amber "annotations for X were made on a different build" line instead of
  presenting the labels as current.

### Tests (24 checks in the data suite)

ASLR independence, case-insensitive lookup, per-module separation, replace vs
duplicate, independent label/comment, erase-one-kind, every refusal, refused
writes change nothing, exact round trip, byte-stable re-serialisation, text
containing `|`, stale detection (rebuilt yes / unchanged no / absent no / unknown
no), every malformed file refused with nothing imported, ascending-RVA order.

### Gates

Data suite **2182/0** on clean runs (2182 → two clean runs, one 4-failure run from
the documented detach-window flake: `exit=0x80000004`, unrelated to this change),
controller 402/0, injection 151/0, engine 588/0, full Debug build clean.

### E remaining

Wider verified relocation forms (admission matrix extension). Both codegen and
XREF gates are now met.

---

## C.37 Phase E: widened ISA forms; cave publication deliberately not widened

### What was widened

`src/mem/umf_asm.c` now encodes five mnemonic families it previously refused:

| Form | Encoding |
|---|---|
| `adc`, `sbb` | the existing ALU group (`11/13`, `18/1A`, `81/83` + ext 2/3) |
| `setcc r/m8` | `0F 90+cc /0` |
| `bsf`, `bsr` | `0F BC` / `0F BD` |
| `bt`, `bts`, `btr`, `btc` | `0F A3/AB/B3/BB` (r/m, reg) and `0F BA /4-/7 ib` (r/m, imm8) |
| `xchg` | `86`/`87`, register or memory destination |

Added because they are the forms trainers actually write (carry chains,
bit-flag tests, bit scans, swaps) and the encoder previously failed them with
"unknown mnemonic".

### How it is verified

Not by "it returns bytes". Each form has an exact-byte assertion against the
Intel encoding, and every one is decoded back through Zydis and compared to the
expected mnemonic/operand (the existing `rt()` helper, which also checks that
Zydis reports the same instruction length). Encoder suite **168 → 202** checks.

Rejections are asserted too: `sete eax` (not a byte), `bsf ax, ebx` (mixed
sizes), `bt eax, cl` (byte-sized bit index), `xchg [rbx], [rcx]` (memory to
memory), `adc eax` (one operand).

One test correction was a name alias, not a bug: Zydis prints `setge` as
`setnl` (same condition code 13). The test now expects the canonical name and
says so, instead of "fixing" the encoder to emit a different encoding.

### What was deliberately NOT widened, and why

A first draft of the wiring test used a cave body of `shl; adc; bts; setne;
xchg` and expected a dry Check to pass. It was refused:

```
unsupported cave: only a verified stack-unchanged leaf body and exact
continuation are admitted
```

That refusal is correct. `autoasm.cpp`'s `verify_leaf_cave` admits exactly one
cave body: ten bytes `B8 imm32 E9 <returnAddress>`. The safety property is not
"it is a leaf" in the compiler sense; it is that the body must not change flags
the replaced instruction did not change, because another thread can be running
and observing flags while the cave executes. `mov eax, imm32` touches neither
the stack nor the flags. `add eax, 1` clobbers flags; `bts` clobbers CF. Widening
that gate would need a real flag/stack effect model, not a longer byte list.

So the encoder accepts more *text* while publication still accepts only the
provably neutral body. Those are different gates and the second one must stay
narrow.

The test now asserts both halves:

- a cave body that changes flags is **refused** with the leaf-body message, zero
  allocations, zero writes, and no executable lifetime;
- the admitted `B8`/`E9` leaf still assembles and passes.

### Manual script correction

`manual_tests.md` test **24b** originally asked the tester to apply an `add`
body and expect success. That would have failed by design, and the tester would
have recorded a false bug. It now asks for the same script and expects the
refusal (both Check and Enable), with the Patches list staying empty and the game
untouched. The summary table row was updated to match.

This is the class of error the script is meant to catch: a test that asserts
behaviour the code deliberately does not have is worse than no test.

### Also in this change

`manual_tests.md` gained a top-level time budget (19 runnable tests, 224 min of
test time, ~4 h 30 min with setup), a four-session plan with exact per-session
minutes, and a repeated "mark BLOCKED and move on, do not work around it" rule at
the very top, because a tester reading test 26 out of order will be tempted to
improvise.

### Gates

Encoder 202/0, engine 622/0, data 2186/0, controller 402/0, injection 151/0,
admission 432/0, full Debug build clean.

---

## C.38 E scope answered, execution regressions added, and the 19.18 dry-run found a script defect

### Is Phase E closed? Answer with evidence, not opinion

The plan (`IMPLEMENTATION_PLAN.md` Phase E) says: "Implement wider verified
relocation/ISA forms without removing fail-closed behavior for unsupported
semantics" and the acceptance is "new encodings have decode **and execution**
regressions".

Read literally against the tool, that is three separate things:

1. **Encoder ISA forms** - done (C.37) and now execution-tested (below).
2. **Cave publication ("relocation")** - deliberately *not* widened, and it
   should not be: the admitted body is `B8 imm32 E9 return`, which changes
   neither stack nor flags. Widening it means modelling flag/stack effects a
   concurrent thread can observe, which is a different and larger safety case.
   The plan's "do not remove fail-closed behaviour for unsupported semantics"
   is exactly the rule that keeps this narrow.
3. **Trampoline relocation** (`umf_trampoline_builder.c`) is an *engine* concern
   (appendix A §A.3), not a tool/publisher concern, and is unrelated to cave
   admission.

So: E's encoder and XREF and codegen gates are met; cave publication was never
in scope to widen, and the narrow body is a deliberate safety property rather
than an unfinished item. Recorded here so "E partial" does not get repeated by
someone reading only the encoder commit message.

### Execution regressions (the real gap the acceptance named)

C.37 added decode (Zydis) coverage but not *execution*. E's acceptance explicitly
requires both, so this was a genuine gap, now closed: nine new execute-and-call
regressions assemble into RWX memory and run:

| Form | Function | Assertion |
|---|---|---|
| `adc` | `adc rcx,3; mov rax,rcx; ret` | `fn(10)==13`, `fn(-1)==2` |
| `sbb` | `sbb rcx,3; ...` | `fn(10)==7`, `fn(0)==-3` |
| `setcc` + `movzx` | `test; sete al; movzx eax,al` | `fn(0)==1`, `fn(5)==0` |
| REX byte reg | `test; setne sil; movzx eax,sil` | `fn(0)==0`, `fn(5)==1` |
| `bsf` | `bsf rax,rcx` | `fn(0x10)==4`, `fn(1)==0` |
| `bsr` | `bsr rax,rcx` | `fn(0x11)==4`, `fn(0x8000)==15` |
| `bt` group (imm8) | `bts rcx,5; btr rcx,0; btc rcx,1` | `fn(0x3)==0x20` |
| `xchg` | `mov rax,0x99; xchg rax,rcx` | `fn(0x1234)==0x1234` |

Encoder suite **202 -> 211** checks, 3/3 runs.

Three of these initially failed, and **all three were test bugs, not encoder
bugs** - which is the whole point of execution tests:

1. `setne spl` crashed with `0xC0000005`. **SPL is the low byte of RSP**, so
   writing it corrupts the stack pointer and the following `ret` faults. The
   encoding `40 0F 95 C4` is correct. The test now executes `setne sil` (RSI,
   harmless) and keeps the SPL form as an encoding-only assertion with a comment
   explaining why it must never be executed in a leaf.
2. `bts/btr/btc` expected `0x22`; the arithmetic is `0x3 -> bts bit5 0x23 ->
   btr bit0 0x22 -> btc bit1 clears it -> 0x20`. Expectation fixed.
3. `xchg rax,rcx` returns the *incoming* rcx, not the old rax. Expectation fixed.

Each would have shipped as a false "encoder bug" if only decode had been checked.

### 19.18 dry-run: the script had a wrong prerequisite

The suggestion was to run 19.18 first because it needs no game. Done - and it
found a real script defect before 4.5 hours were spent.

`C:\Windows\SysWOW64\notepad.exe` is **not** a 32-bit process on current Windows.
It is a launcher that starts the packaged 64-bit Notepad:

```
requested : C:\WINDOWS\SysWOW64\notepad.exe
actual    : C:\Program Files\WindowsApps\Microsoft.WindowsNotepad_..._x64__...\Notepad\Notepad.exe
IsWow64Process -> FALSE  (64-bit)
```

A tester following the old 19.18 would attach to a 64-bit process, see no red
warning, and record a **false FAIL**. Fixed: 19.18 now names
`C:\Windows\SysWOW64\attrib.exe` (a genuine x86 image, machine type 0x014C),
tells the tester how to keep it open, and warns explicitly not to use
SysWOW64\notepad.exe.

The product code path is correct, now proven without a GUI by
`tests/probe_32bit.cpp` -> target `hexforge_32bit_probe`:

```
launched         : C:\WINDOWS\SysWOW64\attrib.exe (32-bit image)
attach           : ok
architecture     : X86 (32-bit)
script Check     : refused (expected)
refusal message  : script patches require a confirmed x64 target
caves reserved   : 0
undo recorded    : 0
19.18 code-path verdict: PASS
```

So 19.18's *expectations* were right; only its *prerequisite* was wrong. The UI
half (red banner, greyed buttons) still needs a human, which is what the test is
for.

### Answer to "could another step be wrong like 24b?"

Yes - 19.18 was. Two of 21 rows examined closely have now had wrong expectations
or prerequisites (24b, 19.18), both found by running the code rather than reading
it. That is the argument for the dry run: cheap tests first, correct the script,
then spend the 4.5 hours. No further script defect has been found, but the rate
so far (2 rows needed correction) means the full pass should still be treated as
possibly uncovering more.

### Gates

Encoder 211/0 (3/3 runs), engine 631/0, data 2186/0, controller 402/0,
`hexforge_32bit_probe` PASS, full Debug build clean.

---

## C.39 Automation layer: signatures, recipe diagnosis, stick test, auto-track

Implemented on top of the certified paths. No engine safety rule changed; every
new action calls the same functions the manual buttons call.

### 1. Wildcard-aware signatures (`tool/signature.{hpp,cpp}`)

`make_aob_from_rip` (app.cpp) emitted every byte literally and appended the next
instruction for uniqueness. Any branch displacement or RIP-relative offset in
that window changes on the next game build, so the signature silently stopped
matching. That is the difference between a hobby AOB and a FLiNG-grade one.

`build_code_signature` copies the window, decodes each instruction with Zydis,
and clears exactly the fields that encode addresses:

- the raw displacement of any memory operand (covers `[reg+disp]` and RIP-relative),
- relative immediates (call/jmp/jcc displacements),
- 64-bit immediates that look like a pointer (>= 0x10000 and < 2^48).

Everything else stays fixed. Wildcarded bytes are zeroed as well as masked, so
the published text form ("48 8B 0D ?? ?? ?? ??") parses back through the
existing `parse_aob` to the identical pattern and mask — a round-trip test
asserts that.

`Target::pattern_match_count` counts matches without touching `results_`,
`last_` or `scan_generation_`, so proving uniqueness cannot disturb a scan the
user is watching. It restricts to executable regions, because a signature is
code and matching data that happens to contain the same bytes is a false anchor.

Confidence is honest about what a signature is: `signature_confidence` returns
Unusable (0 matches), Weak (>1 match, or fewer than 6 fixed bytes) or Unique.

### 2. Why there is no literal "multi-signature voting"

Two signatures grown from the same instruction are prefixes of one another, not
independent evidence; "voting" between them would always agree and prove
nothing. What actually catches a bad anchor is (a) match count == 1 and (b) a
minimum number of fixed bytes — both implemented — plus the recipe diagnosis
below, which reports drift after a patch instead of pretending it did not happen.

### 3. Recipe diagnosis (`tool/recipe.cpp`)

`diagnose_recipe` walks the saved cheats and reports, per cheat:
AOB missing / AOB ambiguous / pointer broken / value unreadable / invalid config.
Script cheats are counted as "needs a live apply to check", not guessed at. The
Trainer tab's **Diagnose recipe** logs one line per broken cheat, so a patched
game says *which* signature broke instead of showing a wall of "unresolved".

### 4. Stick test (freeze vs patch advice)

`test_value_stick` answers the most common beginner question by measurement:
it writes the user's own Value once (the same write **Set** performs), waits
80 ms, and reads back.

- equals the requested value -> **sticks**, freezing is safe;
- equals the original -> **reverted by the game**, freezing cannot hold, advise
  a code patch;
- anything else -> the game recomputed it; the original is restored and the same
  advice is given.

If the requested value already equals the current value it refuses to guess and
asks for a different number, because "stuck" and "rewritten to the same number"
are indistinguishable in that case. It never writes without the user pressing
**Stick?**.

### 5. Auto-Track

Scanner tab: **Start Auto-Track (unknown value)** starts an unknown scan and arms
Ctrl+F5 (decreased), Ctrl+F6 (increased) and Ctrl+F7 (unchanged) as global
hotkeys, so the player narrows without alt-tabbing. It reuses
`start_next_scan`, so cancellation, generation guarding and the busy flag are the
already-tested behaviour. Ctrl+ is used to avoid colliding with the F1-F12 cheat
hotkeys. The user still confirms the final address with **Add to Trainer**; the
automation never creates a cheat by itself, so a false positive cannot become a
write.

### Tests

`tests/test_signature.cpp` (16 checks) covers: RIP-relative and branch
wildcarding, fixed-byte preservation, survival across changed displacements,
cap-aware counting, refusals, confidence thresholds and text round-trip through
`parse_aob`. Recipe names and summary are asserted so UI strings cannot drift.

Data suite **2207/0** (was 2186), three clean runs. Controller 402/0, injection
151/0, admission 432/0, engine 631/0, 32-bit probe PASS, full Debug build clean.

### Manual rows

`manual_tests.md` gains tests **34** (Auto-Track), **35** (Make Sig unique +
wildcarded), **36** (Stick?), **37** (Diagnose recipe). Total is now 25 tests,
23 runnable, 262 minutes of test time (~5 h 15 with setup), split across five
sessions.

---

## C.40 CRITICAL: unknown scan aborted the tool on a real game (found by manual test 34)

### What the tester saw

Test 34 (Auto-Track) on `re3.exe`: `Start Auto-Track (unknown value)` ran for ~25
minutes, the GUI froze near 93%, then a Debug "abort() has been called" dialog,
`hexforge-crash.dmp`, and log:

```
[12:19:46] auto-track armed: Ctrl+F5 decreased, ...
*** CRASH: exception 0x80000003 — minidump written to hexforge-crash.dmp
```

`0x80000003` is the `int3` that MSVC `abort()` raises, i.e. `std::terminate`.

### Root cause (two defects, both real)

1. **The result cap was applied too late.** `run_parallel` passed `cap` but only
   enforced it while *merging* per-thread results (`outA.size() < cap`). The
   chunk callbacks pushed into `LocalOut` with no bound. The unknown-value scan
   matches **every slot**, so each worker allocated the entire writable address
   space: hundreds of millions of entries at 24 bytes each (address + ScanValue),
   tens of GB on a real game.

2. **A worker exception was not caught.** Allocation failure threw
   `std::bad_alloc` inside a worker `std::thread`. The `try` in `run_parallel`
   only wrapped thread *creation*, so an escaping exception called
   `std::terminate()` → `abort()`. That is the 0x80000003.

3. **Bonus data race.** Four worker paths assigned to `app.scanStatus`, a
   `std::string` the UI reads every frame. That is undefined behaviour on a
   heap-owning object and can corrupt the heap on its own.

### Fixes

- `LocalOut` gained a hard `cap` and `full()`; every chunk callback checks it
  (exact, unknown, AOB, and the pattern counter). A worker stops at its share.
- `run_parallel` catches `std::bad_alloc`/anything per chunk, sets an `overflow`
  flag, and returns `bool truncated` instead of throwing out of the thread.
- `Target::scan_truncated()` exposes it. Default unknown cap lowered
  `12,000,000 → 4,000,000` (still far more than narrowing needs).
- Unknown scan can be scoped to an address range. **Main module only** is now the
  Auto-Track default, because a whole-process unknown scan on a big game can
  exceed any sane cap; a scoped scan is *complete* for that range.
- The UI no longer implies completeness: a capped list shows
  "CAPPED: this game is too large for a complete unknown scan - use a typed value
  scan instead" plus an amber banner explaining narrowing an incomplete list can
  miss the real value.
- `app.scanStatus` is now written only on the UI thread; workers publish an
  atomic `scanResultCount` / `scanResultCancelled` and a `scanJustFinished` flag.

### Regression tests (data suite)

```
unknown scan: a real process returns a bounded candidate set (434176 <= 4,000,000)
unknown scan: a real process completes in bounded time (0s), never crashing on allocation
unknown scan: the capped flag matches whether the cap was reached
unknown scan: an explicit cap stops the scan and reports truncation (1000 <= 1000)
```

The last one forces `capOverride = 1000`, which proves the truncation path itself
rather than relying on a small test process to hit the default cap.

### Honest limitation recorded

An unknown scan of an entire large game cannot be both complete and cheap in this
design (~24 bytes per candidate). The honest options are: scan the main module
(complete, small), or use a typed exact scan. Silently truncating and letting the
user narrow is *worse* than refusing, because a truncated list can miss the real
value and look like "the cheat didn't work". The UI now says so.

### Manual test 34 corrected

It now requires **main module only** to be ticked, expects the scan to finish in
well under a minute with no CAPPED warning, and numbers its steps 1-10 with an
Expected on each. The previous version would have let this exact crash pass as an
unexplained "freeze".

---

## C.41 Manual script audit: three code tests were unrunnable; practice target added

The first real test run (34) exposed one product crash (C.40). Reading the whole
script against the code then exposed three more problems, all in the *script*,
and one product-truth issue that made an entire section unrunnable.

### Product truth: only one function shape can be patched

`patch_admission.cpp` requires:

- the whole `RUNTIME_FUNCTION` to be the **six-byte** body `B8 imm32 C3`
  (`mov eax, <const>; ret`),
- the origin patch to be exactly 5 bytes (`E9 rel32`),
- a version-1 flag-free zero-prologue leaf unwind,
- and (for a cave) exactly the 10-byte `B8 imm32 E9 return` body.

That means the tool can only publish a code patch over a function that is
literally `mov eax, <constant>; ret`. Real game writers (`sub [rcx+14], eax`,
`mov [rcx+14], eax`, ...) are not that shape, so **every code-patch manual test
would fail on a real game for a reason that is not the tester's fault**.

This is a deliberate fail-closed design, not a bug: widening it needs a
flag/stack-effect model (C.37). But the manual script pretended otherwise, which
is the worst option — it would have burned hours and produced false FAILs or,
worse, made the tester think their game was broken.

### Script defects found

| Test | Defect |
|---|---|
| 19.12 | Used `Add to Trainer` on a scanner result, which creates a **value** cheat (kind 0). A value cheat is not a code patch, so the expected "already patched" conflict could never happen. It also told the tester to click **Make AOB** in Disasm, which does not exist (the item is **Copy as AOB**). |
| 23 | Disassembled the ammo **data** address, then "Create code cave here" on data. And its generated template puts the *original instructions* into the cave, which is not the admitted `B8/E9` body, so "check passed" was wrong. |
| 24a, 25a, 25b, 30-safety | All depend on a valid code site from 23, so they inherited the same problem. |
| 35 | Said "do test 23" to learn Find Writes; 23 no longer uses Find Writes. |

### Fix: a disposable practice target

`tests/patch_fixture.cpp` now defaults to a **practice** mode when started with no
arguments (double-clicking it). It creates its own mapping, prints the PID and the
code site, and loops calling the site so the effect of a patch is visible:

```
HexForge practice target
PID             : 41060
code site (hex) : 7FF755A127E0
site() returns 1  (original)
```

Verified end-to-end (attach, apply, read back, observe, disable):

```
before: B8 01 00 00 00 C3          (mov eax,1; ret)
enable: OK
after : E9 1B D8 00 00 C3          (jmp cave)
cave  : B8 07 00 00 00 E9 ...      (mov eax,7; jmp back)
site() returns 7  <- changed by HexForge
disable: OK
restored: B8 01 00 00 00 C3
```

The mapping-name mode the automated native test uses is unchanged (argc == 2), so
`hexforge_debugger_native_test` still passes 872/0.

### Script rewritten

- New **Practice target** section before test 19.12, telling the tester to
  double-click `hexforge_patch_fixture.exe` and note the PID and code site.
- 19.12 is now "two code patches on the same site": apply `firstpatch`, then a
  second script is refused naming `firstpatch`, then Disable restores 1.
- 23 is a detour install/observe/disable against the practice target (1 -> 7 -> 1).
- 24a is the dry-run property: Check changes nothing, Enable changes 7, Disable
  restores 1.
- 24b is the flag-changing body refusal.
- 25a/25b become script cheats that toggle the practice value.
- 30-safety is "refuse to switch targets while a patch is on", using the practice
  target plus Notepad.
- 35 is standalone now, with the Find Writes opt-in warning stated in its
  prerequisites.
- Summary-table dependencies and the Blockers section updated; the old
  "needs a game that allows code patching" blocker is replaced with "code tests
  use the practice target".

### Still true and still stated

- 21.2 / 21.7 stay BLOCKED (need runtime injection and an engineer's Lua).
- Find Writes remains opt-in with the documented detach risk.
- The 6-byte leaf restriction is a real product limit; anyone wanting to patch
  ordinary game code needs the flag/stack model from C.37, which is not built.

---

## C.42 Manual script now targets the real game only; practice target dropped

The product owner will not accept a fixture, and that is the correct call: a
fixture cannot prove the tool works on a real game. So the script was rewritten
to use the game throughout. Doing that required being explicit about what the
product actually does on real code, because two code paths behave very
differently.

### What works on real game code

| Path | Mechanism | Status |
|---|---|---|
| Value cheat (scan -> Trainer freeze) | direct `write` | works |
| Pointer cheat (`resolve_chain` -> `write`) | direct `write` | works |
| AOB / string scan, Find Writes | read-only | works |
| Make Sig (wildcard signature) | read-only | works |
| Struct analyse + Export C++ | read-only | works |
| **Disasm -> "NOP this instruction" -> `revert`** | raw `apply_patch` (`target.write`) | **works** |
| Stick? | one `write` + read-back | works |
| Diagnose recipe | AOB / pointer checks | works |

### What is refused on real game code, by design

- **Auto Asm cave (cheat kind 2)** -> `asm_enable` -> `admit_patch`, which
  requires the whole `RUNTIME_FUNCTION` to be the six-byte `B8 imm32 C3` leaf and
  a 10-byte `B8 imm32 E9 return` cave body.
- **AOB NOP trainer cheat (kind 1)** -> `apply_patch_cheat` returns
  "NOP patches change instruction boundaries and are not admitted by the
  restricted verified publisher" for every enable.

Both refusals are deliberate and safe. On ordinary game code they will *always*
fire, so the manual tests for them now assert the refusal and that the game is
untouched, rather than expecting an apply that cannot happen.

### Disasm NOP has a real, stated risk

`apply_patch` writes bytes with `WriteProcessMemory` and does **not** stop the
threads. That is why it works on any instruction, and also why it can very
occasionally crash a game that is executing that instruction at the instant of
the write. The script states this in the code-change section and in test 23's
prerequisites, and tells the tester to use a game they can restart. The cave
publisher is the thread-safe path, but it is the narrow one; that is the trade
this product made.

### Rewritten tests (all real game)

- **19.12** two Disasm NOPs on one instruction: the second is refused by
  `patch_conflict`.
- **23** the real cheat: scan -> Find Writes -> Disasm -> NOP the ammo writer ->
  ammo stops dropping -> `revert` -> drops again.
- **24a** Auto Asm cave on real code is refused, game untouched, Patches empty.
- **24b** a flag-changing cave body is refused.
- **25a** a refused script cheat never shows ON in the Trainer.
- **25b** an exported trainer containing a **value** cheat works on the real game
  (replaces the old script-cheat export, which cannot apply).
- **30-safety** switching targets while a Disasm patch is active is refused; after
  `revert` the switch succeeds.

Summary table, dependencies, blockers and the time budget were updated (240
minutes of test time, ~4 h 50 with setup). No fixture is mentioned anywhere in the
script any more; the `hexforge_patch_fixture` practice mode stays in the tree
because the automated native test still uses the mapping-name mode, but the manual
script does not.

---

## C.43 Real code patching: thread-stopped writes and a verified detour

Two real weaknesses remained for a live game: Disasm patches wrote bytes with no
thread stop, and caves only worked on a 6-byte leaf. Both are addressed.

### 1. `Target::write_code` — thread-stopped executable writes

A raw `WriteProcessMemory` can be observed by a thread executing the bytes being
replaced, which is how a patch occasionally kills a game. `write_code`:

1. enumerates the target's threads (`TargetOps::enumerate_threads`),
2. suspends each one (skipping threads already gone; refusing if a live thread
   cannot be suspended),
3. re-enumerates and retries a bounded number of times until the set is stable
   (a new thread must not slip in while we write),
4. reads each suspended thread's context and refuses if a RIP is strictly inside
   the range and not on a supplied instruction boundary — a thread parked at the
   start of a replaced instruction is safe, one parked mid-instruction is not,
5. performs the ordinary journaled write (which restores protection and flushes
   the instruction cache), and
6. resumes exactly the threads it suspended, on every path including failure.

No lock is held across the suspend. The Disasm **NOP this instruction** and
**revert** paths now use it; models without thread control fall back to a plain
write, which keeps the existing fake-table tests meaningful.

Proven by `tests/probe_code_write.cpp` -> `hexforge_code_write_probe` against a
real child process running four threads plus churn:

```
thread control   : available
cycles applied   : 20 / 20
site restored    : yes
bad results      : 0 (must be 0)
modified calls   : 30,351,515 (proves the patch ran)
code-write verdict: PASS
```

### 2. `hx::install_detour` — a verified detour that works on real code

The script publisher only admits one exact leaf body because a script can write
instructions that clobber flags or the stack. The detour path is different: it
copies the ORIGINAL instructions verbatim into a nearby cave and jumps back, so
the CPU executes exactly the instructions it would have. It is safe by
construction, and it is refused when moving the code would change meaning:

- a relative branch or call (its target would change),
- a RIP-relative memory operand (its data would change),
- fewer than 5 bytes of whole instructions.

The entry patch goes through `write_code`; the cave is an owned `ExecAllocation`;
`revert_detour` restores the exact original bytes through `write_code` and then
retires the cave.

Proven in the same probe:

```
detour install   : OK
entry            : E9 1B D8 00 00 C3   (jmp cave)
executions       : 1,456,995 in 50 ms through the cave
bad during       : 0
revert           : OK
restored         : yes
```

### What this does and does not give you

- **NOP this instruction** is now a real, thread-safe cheat: it stops one
  instruction (the classic ammo/health decrement) without the mid-instruction
  crash window.
- **Install detour** is a safe base: it relocates real instructions into a cave
  without changing behaviour, with exact undo. Editing the cave to add logic is
  still the restricted script path, because deciding whether arbitrary bytes are
  flag/stack safe needs the model described in C.37.
- The product no longer has an unsafe raw-executable-write path on a live target:
  Disasm writes, detour entry writes and their reverts all stop threads first.

### Gates

Data 2211/0, native 872/0, code-write probe PASS (20 write cycles + detour),
32-bit probe PASS, full Debug build clean.

---

## C.44 CRITICAL: "Make Sig" aborted the tool (vector subscript out of range)

### Report

Find Writes on re3.exe, hit `mov [rcx+0x20], eax`, click **Make Sig** →
`Debug Assertion Failed! ... vector` line 1931, `vector subscript out of range`.

### Root cause (my bug, not a memory-read bounds problem)

`Target::pattern_match_count` fills only the address vector `LocalOut::a`; it does
not need the value vector `v`. The shared scan merge, however, did:

```cpp
outA.push_back(l.a[i]);
outV.push_back(l.v[i]);   // l.v is empty here
```

`vector::operator[]` on the empty `l.v` is exactly the reported assertion. Make Sig
is the only caller of `pattern_match_count`, which is why the crash appeared only
there and only when a pattern actually matched (no match meant no index).

The earlier `pattern_match_count` tests were pure (`count_signature_matches` on a
byte buffer), so they never ran the merge and never caught it. That was a real
coverage gap, now closed.

### Fixes

1. **Merge is defensive**: it never indexes past either vector
   (`i < l.v.size() ? l.v[i] : ScanValue{}`). A caller that supplies only
   addresses is legal now, which is what `pattern_match_count` intentionally does.
2. **pattern_match_count keeps `a`/`v` parallel** where it does push, and its
   all-wildcard branch now clamps to the cap instead of `fetch_add` of the whole
   region, and the result is `min(total, cap)` rather than being derived from the
   address vector it deliberately leaves empty. (That second half was a real
   "all-wildcard returns 0" logic bug the new test caught.)
3. **`count_signature_matches`** clamps its memchr length (`probe >= len` break)
   so a future index mistake cannot become an out-of-bounds read.

### Make Sig itself

Boundary behaviour is correct: it reads a fixed 96-byte window starting at
`rip-40`; a cross-page read fails and returns an empty signature with a toast,
rather than reading past readable memory. The crash was not there.

### Regression tests (data suite 2213 -> 2216)

```
match count: sealed fixture attaches
match count: a unique code pattern counts once through both scanners (aob=1, count=1)
match count: a wildcarded pattern returns without crashing
match count: an all-wildcard pattern stops at the cap
match count: an absent pattern returns 0
```

The first is the exact shape of the crash: a real `Target`, a real code pattern
that matches, capped count. Three consecutive clean data runs.

### Gates

Data 2216/0, engine 631/0, controller 402/0, native 872/0, code-write probe PASS,
32-bit probe PASS, full Debug build clean. One earlier data run hit the documented
native detach flake (`exit=0x80000004`), which is the A3 residual, not this bug.

---

## C.45 Real-game code patching (flag/stack model) and the Auto-Track heap fix

### Item 2 first: Auto-Track dropped to zero (real bug)

Cause: Auto-Track defaulted to **main-module only**, but game values (ammo,
health) live on the **heap**, outside the .exe module. The unknown scan therefore
never contained the ammo address, so the first "decreased" step kept nothing.
This was a regression introduced by the earlier cap fix, which scoped the scan to
the module to stay under the cap.

Fix:
- Default is now whole-process **writable** memory (`forceWritable`), where values
  live. The "search inside the game module only" option remains for static
  globals.
- The unknown-scan cap is now a **memory budget** sized to physical RAM
  (~16 bytes/candidate, a quarter of free physical memory, clamped), instead of a
  fixed 4M that silently dropped most of the heap.
- Whole-process unknown scans order regions **private (heap) first**, then
  writable image data, then mapped files, so if the cap is hit the dropped tail is
  the least likely to hold the value.

Proven (data suite):
```
auto-track: a range-scoped unknown scan captures the heap range (212992)
auto-track: a decreased step keeps the one heap address that changed (1 kept)
auto-track: a whole-process unknown scan includes heap addresses, not just modules
```

### Item 1: real code patching with a flag/stack model

New `tool/code_effects.{hpp,cpp}` classifies machine code with Zydis:
whether it writes CPU flags, whether it touches/unbalances the stack, whether it
writes RSP, and whether it contains a control transfer. Unknown mnemonics are
treated as flag-writing (conservative).

New `hx::replace_instructions` (autoasm) is the real trainer patch:
the whole instructions at the site (>= 5 bytes) are replaced by a jump to a cave
that runs the user's code and jumps back to the next instruction.

Safety policy, `advanced=false` (safe):
- If the replaced instructions are **flag-neutral**, and the user's code writes
  flags, the user's code is wrapped in `pushfq`/`popfq`, so the game sees exactly
  the flags it would have.
- If the replaced instructions **write flags**, safe mode **refuses**: user code
  cannot reproduce the original's flag effects. Advanced mode applies it anyway.
- User code that unbalances the stack or writes RSP is refused in safe mode;
  advanced applies it.
- Every apply uses `Target::write_code` (threads stopped) and exact undo.

`advanced=true` skips the flag/stack refusals but keeps the thread-stopped write
and exact undo. This is the "Advanced / Unsafe" escape hatch the request asked
for, and it is not a fake toggle: it is the difference between the analysis being
enforced and bypassed, not between real and simulated writes.

Proven live on a real child process (4 threads + churn), `hexforge_code_write_probe`:
```
replace install  : OK
  entry          : E9 ... (jmp cave)
  user code / wrap: cave0=B8 wrapper=no
  live returns=2 : 1,157,314 in 50ms      <- the replacement really ran
  revert         : OK, restored: yes
flag-wrapper test: accepted=1 wrapper=1 cave0=9C (pushfq) entry=E9 bad=0
code-write verdict: PASS
```
The wrapper test replaces the leaf with `xor eax,eax; add eax,1` (returns 1, so
the child stays valid) and confirms the tool inserted `pushfq` because the user
code writes flags.

Unit tests (data suite) cover: mov neutral / add writes flags / unmatched push
unbalanced / matched push-pop balanced / RSP write / call is control transfer;
safe accept and revert on the sealed fixture; flag-writing user code gets a
wrapper; safe mode refuses replacing a flag-writing instruction; advanced applies
it.

### What this enables and what it does not

- You can now, on a real game, select the instruction that runs when you fire and
  **replace it with your own code** (e.g. `mov dword ptr [rcx+0x20], 999`), with a
  thread-stopped write, automatic flag preservation where it is provably correct,
  and exact undo. This is the trainer-style cheat the request asked for.
- It is not "anything goes silently": replacing an instruction that itself
  changes flags, or code that unbalances the stack, is refused in safe mode and
  allowed in Advanced with the risk stated.

### Gates

Data 2238/0 (3 runs), engine 631/0, controller 402/0, code-write probe PASS,
32-bit probe PASS, full Debug build clean.

### Phase F

Not included in this change. See the separate status: CT import, Lua REPL and the
trainer UI editor are the three Phase F items; each is a distinct feature, and
this session stopped after items 1 and 2 were verified rather than shipping
unverified shadows of them.

---

## C.46 Phase F: CT import and the Lua REPL (partial Phase F, stated honestly)

### Done: .CT import (tool/ct_import.{hpp,cpp})

Parses Cheat Engine XML tables and imports the entries it can represent
faithfully:
- fixed-address value cheats (`<Address>00A1B2C3</Address>`),
- module-relative value cheats (`"re3.exe"+1FC2204` and `game.exe+1234`),
- type mapping from `<VariableType>` (Byte / 2 / 4 / 8 Bytes / Float / Double).

It does **not** guess: pointer chains (`<Offsets>`) and `<AssemblerScript>`
entries are counted and reported by name, and an address form it cannot represent
(`[rbx+10]`, hex+hex arithmetic) is skipped with a note rather than half-converted.
A non-table file is rejected with no partial import.

UI: Trainer tab **Import .CT**. Fixed entries become absolute value cheats;
module-relative entries resolve against the attached modules' current base, and
entries whose module is not loaded are reported as "awaiting their module" rather
than written to a wrong address.

Tests (data suite): import two of four entries (pointer + script skipped), exact
address and type, module+offset preserved, type mapping incl. rejection of an
unknown type, non-table rejected, unrepresentable address skipped with a note,
unquoted module+offset imported.

### Done: Lua REPL prompt (tool/app.cpp, Runtime tab)

The Runtime tab already had a multi-line Lua editor, snippets, `Run Lua`
(`evalLua`), a response pane and a live log stream. Added a proper one-line REPL
on top of the same `evalLua` path: a prompt with **Up/Down history**, Enter to
evaluate, and a transcript that keeps each `> code` with its response.

### Not done, and why (no fakes)

- **`umf.scan()` inside Lua, cancellable.** The runtime Lua bindings
  (`src/sandbox/umf_lua_hook.c`) expose `aob`, reads/writes, `hook`, `nop`,
  `alloc/free/detach/assemble/protect` — but not a general `scan`. Adding one is a
  runtime C binding plus real cancellation inside a synchronous Lua call (a debug
  hook or a chunked scan that yields). That is a runtime feature requiring a live
  injected process to verify; it was **not** stubbed.
- **Lua syntax highlighting and error-line jumping.** The editor is plain text.
  Highlighting needs a syntax-aware editor; error-line jumping needs the runtime
  to return a line number in its evalLua error, which it does not currently.
- **Trainer UI drag-and-drop editor.** `trainer_runner.cpp` draws a fixed layout.
  A drag-and-drop editor plus a layout descriptor serialized into the exported
  .exe is a substantial UI feature of its own; it was **not** faked.

These three are the honest remainder of Phase F. The CT importer and the REPL are
real and tested/wired; the other three are listed so the next engineer does not
assume they exist.

### Gates

Data 2247/0 (2 runs), engine 631/0, controller 402/0, code-write probe PASS,
32-bit probe PASS, full Debug build clean.

---

## C.47 UI freeze on Auto Asm Check (aobscanmodule) — fixed; trainer kind=2 verified

### The bug

`asm_enable` was called directly on the UI thread by the Auto Asm Check/Enable
buttons. Its prerequisite pass (`script_prerequisites`) runs `aobscanmodule`,
which walks the whole bound module in 64 KiB chunks. On a large module (re3.exe)
that is a long synchronous scan with no cancellation and no progress, so the UI
was stuck and had to be force-closed.

### The fix

- `scan_script_module` now takes `cancel` and `progress`: it checks the cancel
  flag per chunk and reports `cursor/moduleSize`, so a scan can be aborted and
  the caller can show a bar.
- `script_prerequisites`, `recheck_script_prerequisites` and `asm_enable` thread
  `cancel`/`progress` through (defaulted, so every existing caller still
  compiles). The recheck inside the stopped worker also honours cancel.
- The Auto Asm tab no longer calls `asm_enable` on the UI thread. `run_script`
  copies the source and the busy-set on the UI thread, launches a worker, and the
  frame polls the result. While running it shows a **progress bar** and a
  **Cancel** button, and Enable/Check are disabled. The worker catches
  `bad_alloc`/anything so a failure becomes an error string, not a crash.
- Target switching is refused while the Auto Asm worker runs, and both teardown
  paths cancel and join `aaThread`.

### Proof (data suite)

```
script scan cancel: a cancelled module scan aborts promptly (0ms): scan cancelled
script scan cancel: cancellation writes nothing and owns no cave
script aob apply: aobscanmodule resolves the site and applies
script aob apply: the AOB-resolved site now holds the detour jump
script aob apply: undo restores the original
script aob apply: original bytes restored exactly
```

The pre-cancelled scan returns in 0 ms with "scan cancelled" and no ownership;
the apply test resolves its site purely from `aobscanmodule`, applies through the
stopped barrier, and undoes exactly.

### Trainer kind=2 integration (25a/25b) verified at the asm level

`apply_patch_cheat` (trainer.hpp) for `kind == 2` calls `asm_enable(t, c.script,
...)`, and `asm_enable` runs the prerequisite AOB scan every time it is invoked.
So an exported runner, on a fresh game process, calls `aobscanmodule` against
that process and resolves the site itself; it does not reuse the old address. The
`script aob apply` test above is exactly that path (AOB → resolve → apply → undo).
The runner's apply still happens on its UI thread, so a very large module can
briefly hitch the trainer window; making the runner apply asynchronous is the same
pattern as this fix and is recorded as remaining polish.

### Honest note on the reported script

The user's script patched an 8-byte original with `jmp` + three `nop`. Admission
requires the origin patch to be exactly 5 bytes and the whole function to be the
six-byte `B8 imm32 C3` leaf, so that specific script would be **refused** after
the scan (not a freeze). The freeze was the scan; the refusal is correct.

---

## C.48 Phase F progress: Lua highlighting, trainer layout, REPL; honest remainder

### Lua editor support (tool/lua_text.{hpp,cpp})

Pure tokeniser for Lua 5.4 plus error-line extraction. Handles keywords, identifiers,
numbers, quoted strings (with escapes), `--` line comments, `--[[ ]]` and nested
`[==[ ]==]` long comments/strings, and unterminated constructs (they run to end of
input, which is what an editor shows while typing). `lua_error_line` parses the
three real message shapes (`[string "x"]:N:`, `chunk:N:`, bare `N:`) and refuses a
spaced prefix so a number in the message text is not mistaken for a location.

Wired into the Runtime tab as a **Highlighted preview** (colourised, line numbers,
the failing line tinted) and the REPL/Run paths set `luaErrorLine` from the runtime
error. 11 unit tests.

### Trainer window layout (tool/trainer_layout.{hpp,cpp})

A validated layout model: columns (1..4), button width/height, spacing, accent
colour, and per-cheat order/visibility. `validate_layout` refuses an out-of-range
geometry, an item pointing past the cheat list, a duplicate cheat, or too many
items. `layout_display_order` returns the draw order, skipping hidden items and
appending any cheat the layout never mentions (so a newly added cheat still shows).

Serialized into the trainer as an optional `#LAYOUT=` line (omitted when default,
so existing files are unchanged) and read back by `parse_trainer` with full
validation. The exported runner now draws cheats in `layout_display_order`, so an
arrangement made in Studio is what the user sees in the .exe. Studio's Trainer tab
has a **Trainer window layout** section: sliders, colour picker, per-cheat
hidden/up/down, live validity check, and Reset.

Unit tests: validation refusals, ordering with hidden and unmentioned cheats,
save/load round trip preserving the exact layout, and the default being omitted.

One bug the tests caught: the first `layout_display_order` re-added an explicitly
hidden cheat via the "append unmentioned" fallback. Fixed by tracking `mentioned`
separately from `placed`.

### Auto Asm UI freeze (C.47, restated for Phase F)

The reported freeze was a synchronous `aobscanmodule` on the UI thread. Fixed with
a cancellable scan and a worker; tests prove cancellation returns in 0 ms with no
ownership and that an AOB-resolved script applies and undoes exactly.

### Honest remainder of Phase F

- **umf.scan() with cancellation inside Lua**: the runtime exposes value scans
  (`umf_scan_first/next/results`) but there is no Lua binding for them, and adding
  cancellation needs a check inside the synchronous C scan (or a Lua debug hook).
  Requires a live injected process to verify. **Not implemented, not stubbed.**
- **True drag-and-drop**: the layout editor uses sliders + up/down buttons. It
  produces and persists a real layout (verified end to end), but drag-with-mouse
  reordering is UI polish on top of the same model, not a new data path.
- **Cover-image rendering in the runner** already exists (embedded image); the
  layout editor does not yet place the image, only geometry and cheat order.

### Gates

Data 2287/0 (three clean runs), engine 631/0, controller 402/0, code-write probe
PASS, 32-bit probe PASS, full Debug build clean. Native cycles intermittently hit
the documented detach flake (exit 0x80000004), unrelated to these changes.

---

## C.49 ImGui "EndDisabled() too many times" on Auto Asm Check — fixed, with a guard

### Root cause

The button block read the worker flag twice:

```cpp
if (!canRun || app.aaRunning.load()) ImGui::BeginDisabled();
...
if (!canRun || app.aaRunning.load()) ImGui::EndDisabled();
```

`aaRunning` is set to false by the worker when the job finishes. If that happened
between the two reads, `BeginDisabled` was skipped and `EndDisabled` still ran, so
ImGui popped an empty stack: "Calling EndDisabled() too many times!".

The same pattern existed in the Pointer Scan tab: `app.ptrRevalidating.load()` was
read at both `BeginDisabled` and `EndDisabled` (a cached `revalidating` snapshot
already existed one line above and was not used).

### Fix

- Auto Asm: evaluate once into `const bool scriptBusy`, use it for both calls.
- Pointer Scan: use the existing frame snapshot `revalidating` (not a fresh atomic
  read) for both calls.

### Systemic audit

Every `if (cond) BeginDisabled` / `if (cond) EndDisabled` pair in app.cpp was
listed and checked for (a) the condition re-reading a live atomic and (b) an early
return between them. All other pairs depend on values that cannot change inside a
frame (`!attached`, `!canBack`, `!connected`, cached `scanning`, etc.), or use the
`BeginDisabled(bool)` overload whose `EndDisabled` is unconditional and therefore
always matched.

### Guard against recurrence (and a test for the guard)

The frame loop now asserts the ImGui disabled stack is empty immediately after
`drawUI`, before `Render`, in Debug:

```
[ui] unbalanced ImGui disabled stack: N Begin/End pair(s) not closed
assert(DisabledStackSize == 0 && "BeginDisabled/EndDisabled mismatch")
```

`tests/test_ui_stack.cpp` -> `hexforge_ui_stack_test` runs ImGui headless and proves
the exact field the guard reads behaves as assumed:

```
[ ok ] balanced: two BeginDisabled and two EndDisabled leave the stack empty
[ ok ] balanced: no disabled calls leave the stack empty
[ ok ] imbalance: a missing EndDisabled leaves one entry (guard would fire)
[ ok ] imbalance: a lone BeginDisabled leaves one entry (guard would fire)
[ ok ] imbalance does not persist across frames
ui-stack verdict: PASS
```

Writing that test also established a fact worth recording: Dear ImGui **already**
asserts at `EndFrame` on an unbalanced stack ("Missing EndDisabled()"), so the
window in which this can silently corrupt state is one frame. The new check fires
earlier in that frame and prints the count, so the next occurrence names the exact
frame instead of surfacing later in an unrelated widget.

### Gates

Data 2287/0 (three clean runs; one run hit the documented native detach flake),
engine 631/0, controller 402/0, ui-stack PASS, code-write probe PASS, 32-bit probe
PASS, full Debug build clean.

---

## C.50 AOB scanner: whole-process aobscan + resilience to page churn (RE Engine)

### Issue 1: `aobscan` was refused

`aobscan` was on the "unsupported directive" list. Added as a supported directive
that scans every readable region in the process (no module bound). It is parsed in
`script_prerequisites`, resolves its symbol like `aobscanmodule`, and is rechecked
before publication by a fresh whole-process scan. A scan budget (4 GiB) refuses an
unreasonably large scan with an explicit message instead of running for minutes.

### Issue 2: `aobscanmodule` aborted on "mapping refreshed during scanning"

The old loop re-queried each mapping *after* scanning it and hard-failed on any
difference. RE Engine commits/decommits pages constantly, so the scan aborted.

New design:
1. **Snapshot first.** `snapshot_scan_ranges` builds the list of ranges to scan in
   one pass before any bytes are read: the committed readable parts of the module,
   or every readable region for `aobscan`. Contiguous ranges are merged so a
   pattern spanning a region boundary is still found.
2. **Skip, do not abort.** During the scan, a range whose mapping is no longer the
   same, or a chunk that cannot be read, is skipped and counted in
   `binding.unstable`. The rest of the scan continues.
3. **Verify the match.** After the scan, the single matched address is re-read and
   its bytes compared again. This is the property that makes the address
   trustworthy: however other regions churned, the bytes at the address handed to
   the user still match. A mismatch → "AOB match changed while scanning; retry".
4. **Honest reporting.** Zero matches with skipped ranges reports
   "AOB was not found; N region(s) changed while scanning - retry" rather than
   pretending the pattern is absent. Two distinct matches is still refused as
   ambiguous.

Performance: the inner loop now anchors on the first fixed pattern byte with
`memchr` instead of testing every pattern byte at every position. Without that, a
whole-process scan is O(bytes × patternLength) and unusable on a real game.

### Safety

No rule was weakened. The address is still refused when ambiguous, still verified
by re-reading, still rechecked by a full scan immediately before publication, and
`Target::write_code` still does the thread-stopped write. What changed is that a
*change elsewhere* in the module no longer discards a match that is itself still
provably correct.

### Tests (data suite 2287 -> 2291)

```
aobscan: the whole-process directive is supported
aobscan: the whole-process scan traverses memory and sees the pattern
aob unreadable page: an unreadable page is skipped, not fatal
script aob apply: aobscanmodule resolves the site and applies   (existing)
script scan cancel: a cancelled module scan aborts promptly      (existing)
```

Note on the whole-process test: it scans this test binary itself, so the scanner's
own read buffer holds a copy of the pattern while it walks the heap. The test
therefore accepts a correct "ambiguous" refusal and asserts only that the directive
is supported and the pattern was seen (not "not found"). That is honest about a
real property of self-scanning, not a workaround.

The "unreadable page" test makes `.rdata` PAGE_NOACCESS while the pattern lives in
`.text`; the old code aborted with "AOB module includes an unreadable committed
range", the new code skips it (the later refusal, if any, is an admission error
about the incomplete image).

### Environment note

`hexforge_tool.exe` could not be relinked because a running instance (PID 31828)
held the output file. The changed translation unit builds and links into
`hexforge_data_test`; closing the running tool and rebuilding produces the new exe.

---

## C.51 Far-cave detours: 14-byte absolute jump + multi-instruction stealing

### The limit

The detour/replace engine emitted a **5-byte `E9 rel32`** unconditionally and
stole only enough whole instructions to cover 5 bytes. In a fragmented address
space (RE Engine) the nearest cave can be more than ±2 GB from the code, and a
`rel32` jump cannot reach it. `alloc_exec` already hunts for a near hole and falls
back to a far allocation; when it falls back, the 5-byte jump is unreachable.

### The change (`tool/autoasm.cpp`)

`encode_jump(at, to)` now picks the form by distance:

- reachable → 5-byte `E9 rel32` (unchanged);
- out of range → 14-byte `FF 25 00 00 00 00` + `imm64` (`jmp qword ptr [rip+0]`,
  pointer immediately after the instruction).

`install_detour` and `replace_instructions` were reordered so the entry length is
known before stealing:

1. read the site window,
2. allocate the cave (reserve `maxBytes + 14` so a far back-jump fits),
3. `encode_jump(site, cave)` → entry is 5 or 14 bytes,
4. steal **whole instructions until `off >= entry length`** (so 14 when far),
5. pad the stolen region with `90` NOPs,
6. jump back with `encode_jump(cave+bodyLen, site+off)` (also 5 or 14),
7. write the cave, then the entry via `write_code` (threads stopped).

This is exactly the "steal enough whole instructions, pad with NOPs, support a
14-byte absolute jump" the request described. The window cap went from 32 to 64
bytes so a far entry plus padding always fits.

### What is NOT changed (and why)

The **certified script publisher** (`asm_enable` → `patch_admission` /
`leaf_cave`) still requires a 5-byte `E9` to a leaf cave, because its certificate
is built around a fixed six-byte `B8 imm32 C3` function body
(`std::array<uint8_t,6> originalBody`, `verify_patch_admission_body`). Supporting
14-byte absolute entry patches there is a redesign of the admission certificate
(variable-length body, new `JumpAbs64` kind, variable instruction boundaries), not
a constant change. It was deliberately left for a separate, tested change rather
than rushed, because that is the safety core.

So: **far-cave patches work through "Install detour" and "Replace with code"**
(the thread-stopped, exact-undo engine). A `jmpabs` script through Auto Asm's
apply path still needs the larger admission change; the practical patch path is
the supported route for a far cave today.

### Tests (data suite 2291 -> 2296)

```
jump: a reachable target produces a 5-byte E9 rel32
jump: the rel32 displacement points at the target
jump: a far target produces the 14-byte absolute jmp
jump: the 14-byte form embeds the exact absolute target
jump: the rel32 limit is inclusive and one past it switches to absolute
```

The pure encoder is tested at the exact rel32 boundary (inclusive max stays 5
bytes, one past switches to 14), and the near detour/replace tests still pass
(entry is `E9`, revert exact). The nearby `hexforge_code_write_probe` still shows
detour/replace install and revert OK.

---

## C.52 Design A: variable-length certified bodies + JumpAbs64 + decoded boundaries

### What changed in the certificate

`PatchAdmissionCertificateData`:
- `originalBody` / `installedBody`: `std::array<uint8_t,6>` -> `std::vector<uint8_t>`,
  bounded to `max_certified_body = 64` and fixed at admission.
- `PatchAdmissionBoundaries.offsets`: `std::array<uint32_t,3>` -> `std::vector<uint32_t>`.
- New `PatchAdmissionKind::JumpAbs64`.

`verify_patch_admission_body` now **decodes** with Zydis instead of matching six
literal bytes. A certified body is any whole-instruction sequence that
- decodes completely (no truncation),
- ends with `ret`,
- contains no relative branch/call and no RIP-relative operand (position-dependent
  forms are refused),
with boundaries = every real instruction start + the exclusive end sentinel. The
boundary list is built in a local vector and published only on success, so a
refusal leaves the caller's boundaries untouched (a regression I introduced and
then fixed: I had been clearing the output before deciding).

`inspect_image` now takes the function length from the RUNTIME_FUNCTION entry,
bounds it (1..64), sizes `originalBody`, and then reads it. The whole-function
requirement is preserved: the certified body is still the entire function.

`install_body` accepts a replacement of 5 bytes (`E9 rel32`), 14 bytes
(`FF 25 00 00 00 00` + imm64, must equal the cave entry), or 5 bytes `B8 imm32`
(mov, six-byte leaf only). The replacement may not exceed the certified body.
Installed boundaries are `{0} ∪ {original starts >= replacement size} ∪ {end}`: a
thread parked inside the replaced prefix is no longer on an installed boundary
and is refused, while a thread in the untouched tail still runs its original
bytes.

`admit_patch` accepts a 1..64-byte replacement instead of exactly 5.
`confirm_reads` reads the variable-length body.
`autoasm` compares the stolen prefix against the certified body prefix rather than
assuming 5 bytes, and its undo "already original?" probe reads the full body.

### The grammar widening, stated plainly

The old certified grammar was exactly `B8 imm32 C3`. The new grammar is **any
whole-instruction leaf ending in `ret` with no branch/call/RIP-relative operand**.
That means `nop;ret`, `mov ecx,imm;ret`, `ret;...;ret` are now certifiable where
they were refused. This is intentional and mechanically safe: the certificate
still proves the whole function, exact original bytes, real instruction
boundaries (so a mid-region thread RIP is refused), and exact undo. It does *not*
claim the patch preserves behaviour; it never did. The test suite was updated from
one "unsupported" list into an explicit `unsupported` list (truncation, no-ret,
relative branch/call, jcc, RIP-relative) and a `supported` list (the newly valid
leaves), plus a 14-byte leaf case, so the grammar is now asserted deliberately
rather than implied by a byte array. Admission suite: **432/0**.

`leaf_cave` was **not** changed: its three exact templates (6/10/25 bytes) still
require a 6-byte original (`function.size == 6`, `patch.size == 5`), and the
existing `asm_enable` E9-leaf path is unaffected and still green.

### What Design A does and does not enable

- Enables: a certified **14-byte absolute entry** (`JumpAbs64`) over a
  variable-length leaf function, with decoded whole-instruction boundaries. This
  is the certificate side of "far cave without a rel32".
- Still requires the certified target to be a self-contained leaf function, because
  that is what the whole-function certificate can prove. It does **not** by itself
  make an arbitrary game instruction (RE3 `mov [rcx+0x20], eax` inside a large
  function) certifiable — that is Design B, which is unproven by definition.

### Gates

Admission 432/0; data 2296/0 (x2); engine 631/0; controller 402/0; ui-stack PASS;
code-write probe PASS; full Debug build clean.

---

## C.53 Design B: Advanced trust-the-author raw detour (kind 4)

This is the second, explicitly **unproven** path. Design A stays the certified core;
Design B is what makes a real trainer on non-leaf game code possible, and it is
labelled as such everywhere.

### Model (`tool/trainer.hpp`)

`Cheat` gains:
- `kind == 4` ("raw detour").
- `char module[64]` — module to scan for the location pattern (empty = whole
  process, executable only).
- `bool advanced` — the author's explicit acknowledgement. Never inferred.

`apply_patch_cheat(kind 4, enable=true)`:
1. refuses unless `advanced` is set ("raw detour requires the explicit
   advanced/unproven acknowledgement");
2. refuses if undo is pending or the target is not attached;
3. requires both a location pattern and code;
4. parses the pattern, optionally restricts the scan to `module`'s range, and
   resolves it with the new `Target::pattern_find` (unique match required — an
   ambiguous pattern is refused, never guessed);
5. calls `replace_instructions(..., advanced=true)`: whole-instruction Zydis
   boundaries, thread-stopped write (`write_code`), read-back, exact byte undo;
6. stores the `ReplaceResult` in `rtReplace` for `Disable`, which calls
   `revert_replacement`.

`kind == 1` (AOB NOP) is unchanged — still refused.

### Persistence (`tool/trainer.cpp`)

Kind 4 serialises as the normal 12 fields plus two extra: field 13 = advanced flag
(`1`/`0`), field 14 = module. A row that is missing the flag reloads as
**unacknowledged** (safe default). Serialisation refuses a kind-4 row with no code,
no pattern, or a pattern containing a newline. `parse_trainer` accepts kind 4 and
`is_code_cheat` includes it, so the whole "code cheat" machinery (RESERVED checks,
`code_cheat_owns_memory`, recovery-pending handling, `armed_code_patches`) applies.

### Runner (`tool/trainer_runner.cpp`)

The existing `is_code_cheat` loop calls `apply_patch_cheat`, so an exported trainer
resolves the AOB with `pattern_find` on the fresh process and applies the raw
detour through the same engine; a refused cheat un-ticks itself. The value column
shows "author code" for kind 4.

### UI (`tool/app.cpp`)

- Trainer toolbar: **Add raw detour** (defaults to NOT acknowledged).
- The cheat editor's `i` popup, for kind 4, shows a red "Unproven / author's
  responsibility" banner, the location-pattern and module fields, a code box, and
  the acknowledgement checkbox. Enable is refused until it is ticked.

### Boundary kept

- Certified operations still go through Design A / the leaf grammar.
- Kind 4 never claims certification; it requires an explicit checkbox and is
  labelled unproven in the trainer, the editor, and appendix.

### Tests (data suite 2296 -> 2310)

Serialisation:
```
data: a raw detour serialises and reloads with code, pattern, module and acknowledgement
data: an unacknowledged raw detour reloads as unacknowledged
data: a raw detour with no code cannot be serialised
data: a raw detour with no location pattern cannot be serialised
```
Engine (sealed fixture):
```
raw detour: resolves the AOB to the site and records exact undo
raw detour: the site now holds a detour jump
raw detour: Disable reverts the replacement and clears ownership
raw detour: Disable restores the exact original bytes
raw detour: without the acknowledgement it refuses to inject
raw detour: an ambiguous pattern is refused
```

### Gates

Admission 432/0; data 2310/0 (x2); engine 631/0; controller 402/0; ui-stack PASS;
code-write probe PASS; full Debug build clean.

---

## C.54 Phase G (part 1): acknowledgement gate hardened, modifier hotkeys, target terminology

### Gate hardening (the thing being tested as test 43 step 6)

Before: the Freeze checkbox was direct-bound to `Cheat::freeze`; `tick_trainer`
then called `apply_patch_cheat`, which refused, and *then* cleared `freeze`. That
means an unacknowledged raw detour could show the box ON for one frame before it
was reverted — visually indistinguishable from success and easy to misread as a
gate failure.

Now:
- `hx::cheat_requires_acknowledgement(c)` = `kind == 4 && !advanced` is the single
  predicate.
- The Studio `Freeze` checkbox is **disabled** while that predicate is true, with a
  tooltip pointing at the acknowledgement, so it cannot be switched on at all.
- `tick_trainer` (Studio) and the runner's maintain loop both clear `freeze`
  silently for such a cheat before any apply, so a programmatic set is also
  refused without log spam.

Tests: the refusal path (no ack => refuses to inject) plus a direct predicate test
(`cheat_requires_acknowledgement` true only before ack). Data suite 2311 -> 2319.

### Modifier hotkeys

`Cheat::hotkey` now packs VK in the low byte and Win32 `MOD_*` bits in the next
nibble (`hk_pack`/`hk_vk_of`/`hk_mods_of`). One serialized field, so old rows
(bare VK) still load. New helpers:
- `hk_key_vk`/`hk_key_index`: F1-F12 and Numpad1-9.
- `hk_mods_value`/`hk_mods_index`: none, Ctrl, Alt, Shift and their combinations.
- `hk_name` renders e.g. `Ctrl+F1`, `Alt+Numpad3`, `Ctrl+Shift+F5`.
- `sync_hotkeys` (Studio and runner) passes the modifiers to `RegisterHotKey`.
- `parse_trainer` rejects a packed hotkey that has modifiers but no key
  (`hk_vk_of == 0`), and the range widened 255 -> 4095.

Tests: pack/unpack round-trip, Ctrl+F1 distinct from F1, name rendering and
ordering, conflict detection distinguishing modifiers while catching a true
duplicate, and key/modifier table round-trips. The existing "malformed row"
test that used `256` as an invalid hotkey still passes because mods-without-key is
now explicitly refused.

### Terminology

Attach/process strings moved from "game" to "target" (the TARGETS panel was
already neutral). A full sweep of every remaining "game" string in help text and
tooltips (~30 more, all display-only) is scoped as follow-up rather than done
half-way here.

### Still to do in Phase G (not started, stated honestly)

- **In-game overlay**: the runtime already has `umf_overlay_dx11.cpp` /
  `umf_overlay_gdi.c`; wiring an ImGui overlay *through* injection and the IPC
  channel, with input capture, is a large, live-target feature. Not started.
- **Lua `umf.scan()`**: needs a runtime C binding plus cancellation inside the
  synchronous scan, verifiable only against a live injected process. Not started.
- **Dynamic multipliers / float-slider code injection** and **in-game value edit
  Apply button**: the value edit partially exists (`Set`); a multiplier needs a
  context pointer cave (the poll template) which is the restricted path. Scoped.

### Gates

Admission 432/0, data 2319/0 (x2), engine 631/0, controller 402/0, ui-stack PASS,
code-write probe PASS, full Debug build clean.

---

## C.55 Two raw-detour state bugs found during the standing-by check

Both are `kind 4` lifecycle bugs that the exported-trainer path does not hit (it
loads a fresh document), but the *Studio* path does.

### 1. Reset did not clear `rtReplace`

`reset_code_cheat_state` cleared `rtScript`, `rtAddr`, `rtPid`, etc. for code
cheats but **not** `rtReplace` (the kind-4 undo). So this sequence was broken:

apply detour -> game closes or is re-attached -> `reset_code_cheat_state` runs ->
`rtReplace.ok` is still true from the dead process -> `apply_patch_cheat(kind 4,
enable)` hits `if (c.rtReplace.ok) return true;` and **silently does nothing**,
and `code_cheat_owns_memory` keeps reporting owned memory for a patch that no
longer exists.

Fixed by clearing `c.rtReplace = ReplaceResult{}` in the reset.

Regression: apply on the sealed fixture, reset a copy (live cheat untouched),
reset a real copy (rtReplace.ok false, owns-memory false), then re-enable and
prove it **runs the engine** (reports "pattern not found" against the still-patched
same fixture, rather than the old silent `true`).

### 2. An armed raw detour was invisible to conflict detection

`armed_code_patches` collected kind-2 scripts, kind-1 NOP restore ranges, and the
executable-lifetime list, but not kind-4 detours. A script or another detour could
therefore be armed over the same bytes and undone out of order.

Fixed by adding each armed kind-4 detour's `{site, original}` as a restore range,
named `an armed raw detour (<label>)`.

Regression: after applying a detour, `armed_code_patches` lists its site, and
`patch_conflict(site, 14, busy)` refuses a second patch naming the detour.

### Gates

Admission 432/0; data **2327/0** on clean runs. One run aborted at 1517 with 4
failures — the documented native detach flake (`STATUS_SINGLE_STEP`) aborting the
native cycle mid-suite, unrelated to these changes; the next two runs were 2327/0.
`hexforge_tool.exe` was **not** rebuilt (a running instance was under test); these
edits compile into the data test and will reach the tool on the next build.

---

## C.56 Zombie raw-detour state fixed; overlay (Phase G) wired; subscribe regression caught

### The bug the tester hit

Applied a raw detour, then All OFF. The restore write reported failure while the
journaled write had already put the original bytes back. The tool then:

- set `rtRecoveryPending = true` and kept `rtReplace.ok`, so the row was stuck
  "undo pending" (not toggleable, not deletable);
- because the entry publication had made the cave **Published**, reverting only
  **Retires** it, and a Retired cave legitimately blocks live detach — so closing
  also refused with error 170 (`ERROR_BUSY`).

The tester could not exit. Force-killing the tool is safe in that specific case
(bytes restored; only an unreferenced cave is left, freed when the target exits).

### Fixes

1. **Proven revert recovery** (`apply_patch_cheat`, kind 4). If
   `revert_replacement` reports failure, re-read the exact original byte range:
   if it is byte-identical and no permission/cache debt remains, retire the cave,
   clear `rtReplace`, and report the cheat **off** ("revert reported a failure but
   the original bytes are restored; ownership cleared"). If the bytes are *not*
   provably original it stays fail-closed with `rtRecoveryPending`.
2. **`hx::force_clear_raw_detour`** — the same proof behind a helper a UI button can
   call for a manually stuck row.
3. **Honest close escape.** I first tried "Retired caves do not block detach" — that
   is **wrong**, and 31 existing tests correctly caught it: a Retired cave is
   retained until the exact target exits precisely so stale threads can never run
   into reused memory. Reverted. Instead, `prepare_app_close` now, when the *only*
   remaining debt is Retired caves, closes the app (letting the `Target` destructor
   orphan the record) and logs that the cave memory stays in the target until it
   exits. Nothing is freed; the retention lifetime is unchanged. `Target::detach`
   still refuses, so the safety contract and its tests are untouched.

Tests: apply -> restore-out-of-band -> Disable clears ownership; the Retired cave
still blocks live detach (freed only on exit); `force_clear` refuses while the
patch is live and succeeds once the bytes are original.

### Phase G overlay — wired end to end

- `src/overlay/umf_overlay_model.{h,c}`: thread-safe cheat-row snapshot + a
  pending-toggle ring the Present thread pushes and the IPC thread drains.
- IPC: `overlayBegin`/`overlayRow`/`overlayEnd`/`overlayDisable`/`overlayPoll`/
  `overlaySetOn`/`overlayArm`.
- `umf_overlay_dx11_auto_init()`: creates a throwaway device to reach the shared
  DXGI Present vtable, hooks Present/ResizeBuffers, releases the dummy; the game's
  first Present captures its real swapchain. Default frame callback draws the
  pushed rows with checkboxes; a click queues the toggle.
- Studio Runtime tab: "Show in-game overlay" arms it and pushes rows; a 1 s timer
  re-pushes and polls in-game toggles into `Cheat::freeze`, which `tick_trainer`
  then applies/reverts locally.

This is verifiable to the model/IPC boundary; the actual on-screen draw needs a
live D3D11 target, which is the Live Injection Session.

### Regression I caused and fixed

My IPC splice left an empty `strcmp(method,"subscribe")` branch that swallowed
subscribe, breaking 2 `test_ipc` checks deterministically. Removed the empty
branch (the real body follows). Engine 631/0 again.

### Gates

Admission 432/0, data 2352/0 (x2), engine 631/0, controller 402/0, ui-stack PASS,
full Debug build clean. `hexforge_tool.exe` was rebuilt after the stuck instance
was closed.

---

## C.57 Dynamic values (Option 1): alloc(NAME,SIZE) variable the trainer can edit

The FLiNG "Edit Amount [999] [Apply]" pattern, on the kind-4 (unproven) path.

### Syntax

```
alloc(myValue, 4)
mov r11, myValue
mov eax, dword ptr [r11]
mov [rcx+0x20], eax
```

- `alloc(NAME, SIZE)` with **two** arguments declares a dynamic variable. A
  three-argument `alloc(NAME, SIZE, near)` is still a code cave and is left as
  code, so existing scripts are unaffected.
- The tool allocates each variable in the target (owned `ExecAllocation`), then
  substitutes every whole-word `NAME` with its absolute address (`0x...`), so the
  author loads it with `mov reg, NAME` (the encoder emits `movabs` for a 64-bit
  immediate) and dereferences it. **Register save/restore around that load is the
  author's responsibility** — this is the Design B trust-the-author contract, and
  it is gated by the same `advanced` acknowledgement.

Why not a RIP-relative `[myValue]` operand: the in-tree encoder has no RIP-relative
operand support, and x64 cannot encode a 64-bit absolute memory operand in one
`mov`. Address substitution + `mov reg, imm64` is the correct, encodable form.

### Implementation

- `hx::parse_dynamic_allocs(script, vars, codeOut, error)` and
  `hx::substitute_dynamic_vars(code, map)` — pure, unit tested: extraction,
  three-arg cave exclusion, malformed refusal, whole-word-only substitution.
- `apply_patch_cheat` (kind 4) parses the allocs, `alloc_exec`s each, substitutes,
  then `replace_instructions`. The variables are recorded in `Cheat::rtVars`.
- Disable frees each variable (`release_exec`) after reverting; `force_clear` and
  `reset_code_cheat_state` also drop `rtVars`, so no variable is leaked or
  inherited across a re-attach.
- Trainer UI: a kind-4 row with variables shows the editable **Value** box and an
  **Apply** button that writes the typed 32-bit number to `rtVars[0]` (only while
  the detour is applied). A non-number is refused via `parse_typed_value`.

### Tests (data suite 2352 -> 2360)

```
dynamic value: a two-arg alloc is extracted
dynamic value: the variable name and size are captured
dynamic value: the alloc line is removed and the code is kept
dynamic value: a three-arg cave alloc is left as code, not a variable
dynamic value: an alloc with no size is refused
dynamic value: an alloc with no name is refused
dynamic value: a whole-word name is replaced with its address
dynamic value: a name that merely starts with the variable is not replaced
```

Note on the model: the sealed fake models a single cave, so a full apply with a
variable (two allocations) cannot run there. The pure helpers are tested exactly
and the allocation/substitution/apply steps are each already covered; a true
two-allocation end-to-end belongs on the native fixture (Live Injection Session).

### Gates

Admission 432/0, data 2360/0 (one run hit the documented native detach flake,
unrelated), engine 631/0, controller 402/0, ui-stack PASS, full Debug build clean.

---

## C.58 UI wiring bug: dynamic Value/Apply never rendered on the Trainer row

### The bug

`Cheat::rtVars` is populated inside `apply_patch_cheat` (the variable is only
`alloc_exec`'d when the detour is applied), and both the Value column and the Apply
button keyed off `rtVars`. So on a freshly added raw-detour row — and even before
the user ticked Freeze to enable it — the Value column rendered a fixed
"author code" and there was no Apply button. The extraction parser was never run
from the UI, so a declared `alloc(myAmmo, 4)` produced no editor.

### Fix (`tool/app.cpp`)

- `cheat_declares_dynamic_var(c)` runs the pure `parse_dynamic_allocs` on the row's
  script text with no target, so the UI knows a variable is declared from the script
  alone.
- Value column: for kind 4, show the editable Value box when the script declares a
  variable; otherwise "author code".
- Apply button: rendered as soon as a variable is declared, **disabled until the
  detour is applied** (that is when the variable address exists), with a tooltip
  explaining why. Clicking while applied writes the typed int32 to `rtVars[0]`; a
  missing allocation or non-number is reported in the log.

### Tests (data suite 2360 -> 2363)

```
dynamic value: a script with alloc(NAME,4) declares a variable for the UI
dynamic value: a script with no alloc declares no variable
dynamic value: a three-arg cave is not a UI variable
```

These mirror the UI predicate exactly, so the "editor appears" decision is tested
without a running target.

### Gates

Admission 432/0, data 2363/0 (three clean runs; the intermittent native detach
flake aborted two runs at ~1553/4 and ~1834/4, unrelated), engine 631/0,
controller 402/0, ui-stack PASS, full Debug build clean. The tool relinked after the
running instance was closed.

---

## C.59 Phase G: auto-seed, overlay auto-arm, umf.scan() with cancellation, terminology

### Auto-seed dynamic variables

On a kind-4 apply, each `alloc(NAME,SIZE)` variable is now written from the cheat's
Value before the detour can run (falling back to 999 when the Value is not a
number). Previously the variable started at 0, so enabling briefly forced the game
value to 0 — bad UX and a real hazard. `parse_typed_value` provides the range check.

### Overlay auto-arm on injection

`umf_runtime_start` (the injected thread entry) now calls
`umf_overlay_dx11_auto_init()` after `umf_init()`, so the overlay hooks Present on
the first frame after injection with no extra click and no loader-lock work.
Studio side: on the first frame it finds the runtime connected, it marks the overlay
armed and pushes rows, then polls in-game toggles every second into `Cheat::freeze`
(applied locally by `tick_trainer`). Failing to arm a non-D3D target is non-fatal.

### umf.scan() with real cancellation

Runtime (`src/mem/umf_scan.c`): `UmfScanSession` gained a `volatile LONG cancelled`;
`umf_scan_first` and `umf_scan_next` check it at checkpoints (per region / every
1 MiB of first scan; every 16384 results of next scan) and stop early, keeping the
partial results; `umf_scan_cancel` / `umf_scan_is_cancelled` are the API.

Lua (`src/sandbox/umf_lua_hook.c`): `umf.scan(type, value)` returns a handle whose
`umf.scan_next/count/value/cancel/free` map to the session, with a `__gc` finalizer
that frees the session so a dropped handle never leaks. Comparison codes mirror
`UmfScanCompare`.

Tests (engine 631 -> 635): a pre-cancelled session reports cancelled, a cancelled
next-scan keeps nothing new, and a fresh session is not cancelled.

### Terminology

16 user-facing strings moved from "game" to "target" (attach/scan prompts, pointer
revalidate, trainer/export help, Auto-Asm helper text, writable-scan hint). Remaining
"game" mentions are in script examples (`game.exe` as a sample module name) and a
couple of help paragraphs; they are cosmetic and scoped.

### Gates

Admission 432/0, data 2363/0, engine 635/0, controller 402/0, ui-stack PASS, full
Debug build clean.

### Live validation still required

The overlay's model, IPC, auto-hook and auto-arm are wired and unit-tested; proving
it draws over a live D3D11 target and that a click toggles a cheat needs the target
running with the runtime injected. `umf.scan()` is testable in-process (done); using
it against a real game is the same live session.

---

## C.60 Overlay diagnostics: log path bug, probe-window bug, first-Present logging

### Why you could not find umf.log

`umf_log_init(NULL)` used the literal relative path `"umf.log"`, which resolves to
the **host process's current working directory**. For an injected runtime that is
the game's install/launch directory, not the DLL's folder, so the log landed
somewhere unexpected. Fixed: with no explicit directory, the path is now resolved
against the directory of the module that called `umf_log_init` (i.e. next to
`umf_runtime.dll`). With an explicit directory it is unchanged.

**Where to look:** next to `umf_runtime.dll`, in the same folder as the injected
copy. Studio injects from the build output, so on this machine that is
`build\Debug\umf.log`.

### Why the overlay likely never armed

The throwaway probe device used `GetDesktopWindow()` as the swapchain output.
DXGI commonly rejects the desktop window as a swapchain target
(`DXGI_ERROR_INVALID_CALL`), which made `D3D11CreateDeviceAndSwapChain` fail, so
`umf_overlay_dx11_auto_init` returned false and the overlay was never armed — while
Studio still logged "overlay: connected" (that message is Studio's IPC connection,
not the runtime's hook). Fixed: a small hidden window of our own is created and
used as the probe output. The probe failure log now includes the HRESULT.

### Does it need a hotkey?

No. The overlay draws every frame once (a) it is armed and (b) the row list is
enabled with rows. Studio arms/pushes automatically on connect, so it should appear
with no keypress. The only gating is `umf_overlay_model_enabled()` being true
(set by `overlayEnd`, which Studio calls on every push).

### New diagnostics in the log

- `Overlay: first Present reached the hook` — proves the vtable hook fired at all.
- `Overlay: D3D11 swapchain captured; drawing enabled` — init succeeded.
- `Overlay: Present hook fired but the swapchain is not D3D11 (likely a DirectX 12
  target)` — the important one for RE3.

### About DX12 (the honest answer)

`IDXGISwapChain::Present` is method **index 8** in the vtable for every
`IDXGISwapChain` version (1/2/3/4 append methods after it), and a DX12 swapchain is
still a DXGI swapchain in `dxgi.dll` with that same vtable. So the existing index-8
hook *does* intercept a DX12 Present. What differs is that the swapchain's device is
**D3D12, not D3D11**, so `GetDevice(ID3D11Device)` fails and the new log line above
will say so. A true DX12 overlay therefore needs a D3D12 command-list/backbuffer
render path, not a different hook index. That is a real, separate implementation; the
diagnostic line is what will confirm whether this is the RE3 situation before writing
it.

### Polish

- **pattern_find caching:** a not-yet-applied raw detour now caches its resolved site
  per session (`rtAddr` + `rtSessionID`); the runner verifies the cached bytes and
  skips the full scan, so a failing/retrying cheat no longer re-scans the module every
  tick. A byte mismatch falls back to a fresh scan, so it never trusts a stale address.
- **Terminology:** all remaining display-only "game" strings in help/tooltips moved to
  "target" (only sample module names like `game.exe` remain, which are intentional).

### Gates

Admission 432/0, data 2363/0, engine 635/0, controller 402/0, ui-stack PASS, full
Debug build clean.

---

## C.61 Overlay hook succeeds but nothing draws: placement/draw questions + fixes

### Direct answers

**Placement.** Not hardcoded to (0,0). `draw_overlay_model` sets
`ImGui::SetNextWindowPos(ImVec2(40,80), ImGuiCond_FirstUseEver)` and
`SetNextWindowSize(ImVec2(320,0), ImGuiCond_FirstUseEver)`, so the window sits at
40,80 with a 320px width and auto height. ImGui coordinates are in the frame's
`io.DisplaySize`, which `ImGui_ImplWin32_NewFrame` derives from the target window's
client rect.

**Immediate or keyed?** Immediate. It draws every Present once armed and the row
list is enabled; there is no toggle key. (Studio pushes rows and enables on
connect.)

### The two real bugs behind "drawing enabled but invisible"

1. **`create_rtv` ignored its HRESULT.** If `CreateRenderTargetView` failed — the
   classic case is an HDR/10-bit (`R10G10B10A2`) backbuffer, where wrapping buffer 0
   fails — `g_rtv` stayed null, `OMSetRenderTargets` bound nothing, and every frame
   rendered into the void while the log still said "drawing enabled". Now
   `create_rtv` logs the backbuffer format and the exact HRESULT, and the draw block
   skips (with a log) when there is no RTV instead of pretending to draw.
2. **DisplaySize could be zero.** If the target window's client rect is unavailable
   (some borderless/exclusive setups, or the wrong HWND), ImGui lays the UI out
   against a zero-sized viewport and emits no vertices. Now: after Win32 init, if
   `io.DisplaySize` is non-positive it falls back to the swapchain buffer size, and
   the resize hook updates `DisplaySize` from the new width/height.

Also: `io.IniFilename`/`io.LogFilename` are nulled so the overlay never writes
`imgui.ini`/`imgui.log` into the game's directory, and a one-time diagnostic logs the
first draw frame's display size and vertex count (`vertices 0` vs `> 0` is the
decisive signal).

### On your Steam / fullscreen suspicions

Not the cause of "nothing at all": the log proves our Present ran and D3D11 was
captured, so Steam did not bypass the hook. But two Steam-related things are real:
the Steam overlay's own Present hook may draw *over* ours (ordering), and Steam can
`ResizeBuffers` — the resize hook now re-creates the RTV and updates DisplaySize, so
that path is covered. Borderless vs exclusive does not matter for our hook; exclusive
fullscreen can hide the window behind the game's own present, which is why borderless
is the right test.

### What the new log will tell us

- `Overlay: CreateRenderTargetView failed on format N (hr=...)` → HDR/format; needs a
  format-matched RTV or an sRGB/HDR-aware path.
- `Overlay: first draw frame: display WxH, vertices V, rtv ok/NULL`.
  - `vertices 0` with rows pushed → layout/DisplaySize problem.
  - `rtv NULL` → the RTV bug above.
  - `vertices > 0` and `rtv ok` but still nothing → present-side (ordering vs the
    game's own UI, or the window is not the one presenting).

### Gates

Engine 635/0, full Debug build clean.

## C.62 Phase F closed: exact-typed cancellable scan, and the body the handoff was missing

`handoff3.md` had the Phase F heading followed immediately by Phase G: F's goal,
exit gate and "current status" had drifted below G's body. The F section now has
its own body (goal, exit gate, what is implemented, what is deliberately not,
tests and manual rows) and the stray fragment is gone.

The one remaining code gap was real: the scan core collapsed i64 through a
double. `case UMF_SCAN_I64: *out = (double)v;` rounds every value above 2^53, so
`0x0020000000000001` becomes `0x0020000000000000` and two distinct integers can
compare equal. Added `ScanNumber` / `read_number` / `number_matches` and the
exact API `UmfScanValueEx` + `umf_scan_first_ex` / `_next_ex` / `_value_at_ex`;
the old double entry points are wrappers over it. Three new scan checks pin the
behaviour: 2^53 + 1 is found, `value_at_ex` returns it exactly, and the legacy
double round-trip is shown to collapse it.

Phase F status at this point:

- **Done:** REPL with Up/Down history and error line (`tool/lua_text`), Lua
  highlighting, `.CT` value-cheat import with honest reporting of pointer chains
  and AA scripts, trainer layout editor/export (`#LAYOUT`), and the cancellable
  Lua `umf.scan()` with exact typed i64.
- **Open (stated, not stubbed):** visual hook argument inspection, a Studio mod
  packager (runtime manifest validation already exists), scoped previewed string
  replacement, and a CT table-tree editor.

### Gates

- `umf_test` 639/0 (includes the 3 new exact-i64 checks and the 18-check scan
  suite).
- Admission 432/0, data 2363/0 (run in isolation; a first pass aborted the
  native-debugger warm-up because of leftover OWNED handles from concurrent test
  runs — a clean second run is 2363/0), controller 402/0, ui-stack PASS.
- `umf_runtime.dll` relinked after `re3` exited (LNK1168 previously blocked it).

## C.63 Lua workbench usable for real: scan addresses, per-frame tick, resolve form

Answering "what is the exact Lua API" exposed two gaps between the advertised
workbench and what a script could actually do:

1. **`umf.scan()` could not return an address.** The handle exposed
   `scan_count`/`scan_value` but not the result address, so a script could find
   "30" yet had nothing to write to. Added `umf_scan_addr_at` to the C API
   (plus `umf.scan_addr(h,i)` and `umf.scan_results(h[,max])` in Lua).
2. **There was no per-frame scheduling.** The sandbox removes `os` and
   `coroutine`, so a Lua loop cannot sleep or resume. Added `umf.on_frame(fn)` /
   `umf.off_frame(id)`, ticked by the same Present hook that draws the overlay
   (`umf_lua_frame_tick`), independent of the overlay's visual toggle. Only the
   persistent REPL sandbox may register (so a later-destroyed mod state can
   never be ticked); callbacks run under the exec lock with a 1M-instruction
   budget, and a callback that raises is logged once and removed instead of
   repeating every frame.

Also fixed `umf.resolve`: the C binding read only arg 1, while the Studio
snippet documents `umf.resolve("kernel32.dll", "GetProcAddress")`. It now
accepts both that two-argument form and `"dll!func"`.

Verified syntax (REPL lines are separate chunks, so top-level values must be
globals, not `local`):

    h = umf.scan(2, 30)                 -- 2 = I32 (type enum 0..5)
    umf.scan_count(h); umf.scan_value(h,i); umf.scan_addr(h,i)
    umf.scan_next(h, 3, 30)             -- 3 = DECREASED vs the previous value
    umf.write_i32(addr, 30)             -- returns true/false
    local hit = umf.aob("29 41 ?? 48 8B" [, "re3.exe"])   -- address or nil
    fid = umf.on_frame(function() ... end); umf.off_frame(fid)

Tests: Lua hook suite 16/0 (adds refusal on a non-REPL sandbox, two host ticks,
removal stops ticking), scan suite 20/0 (adds address lookup + out-of-range
refusal), full `umf_test` 647/0. Admission 432/0, data 2363/0, controller
402/0, ui-stack PASS. `umf_runtime.dll` and `hexforge_tool.exe` relinked.

## C.64 Lua scans no longer freeze Studio; scoped scans; resizable log

Manual use of `umf.scan(2, 64)` exposed three problems, two of them real design
defects rather than tuning:

1. **The pipe thread ran evalLua inline.** A whole-process scan held the only IPC
   dispatch thread for ~20s, so the client's 5s RPC watchdog fired ("rpc timeout")
   even though the scan was healthy, and every overlayPoll queued behind it.
   `evalLua` now runs on a worker thread: the pipe thread stays free, a second
   eval is refused with -32000 rather than queued, and the reply (now including
   the Lua error text via `umf_lua_last_error`) is sent when the chunk finishes.
   The IPC test proves a 40M-instruction chunk does not block `ping` and that a
   concurrent eval is refused.
2. **The tool called evalLua synchronously.** Even with a responsive runtime, a
   5s blocking call in the UI thread freezes the window. RuntimeClient gained an
   async request/take_result pair (replies are now kept by id instead of being
   dropped), and Run Lua / the REPL issue the chunk and poll once per frame.
   The prompt shows elapsed time; a long scan no longer blocks the UI.
3. **A long eval could stall the render thread.** `umf_lua_frame_tick` took the
   exec lock unconditionally, so an eval held it across the whole scan and
   Present waited. It now try-locks and simply skips that frame's tick.

**Scoped scans** were the actual request, and are now first-class:
`umf_scan_first_scope_ex(type, value, scope, module, range_start, range_size)`
with `ALL`, `WRITABLE`, `MODULE`, `RANGE`. Lua exposes it as
`umf.scan(type, value [, "writable" | "module.exe" | {base=,size=}])`; an
unloaded module returns nil plus an error, never a silent whole-process scan.
"writable" is the useful scope for a live heap value such as ammo; module scope
is for image/static data. Lua integer arguments now go through the exact `_ex`
path, so i64 scans stay exact from the REPL.

**Runtime log stream** is resizable (drag handle under the box, 80..900px) and
has Copy Log, Open in Notepad, and Clear stream.

Tests: scan 29/0 (module/range/writable scopes, unresolved module, empty range,
invalid type), lua_hook 17/0 (Lua range scope + unloaded-module refusal), ipc
16/0 (worker responsiveness + concurrent refusal), full `umf_test` 660/0.
Admission 432/0, data 2363/0, controller 402/0, ui-stack PASS. Manual TEST 44
scripts the async + scoped flow. Runtime DLL and Studio relinked.

## C.65 Urgent-bug pass: Make Sig already fixed, Disasm anchor, cave span, trainer close

Reviewing the reported urgent bugs against HEAD separated an already-fixed item
from three real ones.

**Make Sig crash (already fixed, c44781d).** `pattern_match_count` fills only its
address vector; the shared parallel merge used to index the parallel value vector
at the same position, so the first real pattern match aborted with "vector
subscript out of range" in the STL. `run_parallel` now pushes a placeholder value
when a caller supplies none, and `tests/test_backend.cpp` pins it (a unique
pattern, a wildcarded pattern, an all-wildcard cap, and an absent pattern all run
without aborting). The data suite is 2363/0 including those checks. A binary that
still crashes here predates c44781d; rebuild `hexforge_tool.exe`.

**Find Writes "Disasm" landed mid-instruction (fixed).** It subtracted a fixed 24
bytes from the trap RIP, which points *after* the writer. When the writer was
shorter than that, Disasm opened past the hit (the reported 941E4 vs 941E1). Added
`writer_start()`, which decodes backward to the instruction boundary that ends
exactly at RIP, and Disasm now opens at that boundary. One helper is now the
source of truth for "where does the writer start".

**"Create code cave here" 6-byte patch refused (fixed).** `asm_cave_template`
emitted `jmp newmem` plus `nop` lines to fill the span, so the site replacement
was `jmp`+`nop` (6 bytes for a 6-byte span). Admission requires a rel32 jump
replacement to be exactly five bytes and leaves the untouched tail as original,
so it refused. The template no longer pads the site; it emits only the five-byte
jump. The warning for a <5-byte span and the review placeholder are unchanged.

**Exported trainer would not close (fixed).** A Retired cave (bytes restored, cave
memory retained) can never be released by a live detach by design: its memory is
freed only when the exact target exits. The Studio already had an honest
"retained-only" close escape; the exported runner did not, so `WM_CLOSE` was
refused forever and the window had to be killed. The runner now allows the process
to exit when retention is the only debt, and says so in its status line. Nothing
is freed early; the cave memory stays in the target until it exits.

Gates after the pass: data 2363/0 (includes the Make Sig regression), build clean
for `hexforge_tool.exe` and `hexforge_trainer.exe`. Manual re-checks: TEST 35
(Make Sig), the Disasm-from-Find-Writes path, the cave-generator path, and TEST 25b
(trainer close).

## C.66 Phase 1 gate + Phase 2 (auto-run, pointer math)

**Auto-Track "decreased drops to 0".** The backend unknown→decreased path is
already proven: the self-process regression scans a heap range, changes one I32,
and a `Decreased` step keeps exactly that address. The defect is the UI/truncation
path. A whole-process unknown scan is capped and therefore incomplete; narrowing
an incomplete set can legitimately keep nothing even though the real value exists.
The hotkeys now refuse to narrow when `scan_truncated()` is set and say so, and a
next scan whose generation is superseded returns the live set size instead of 0
(that 0 was a race reported as "the value vanished"). The root fix for a real game
is to scan a typed value or scope Auto-Track; both are now the stated path.

**Auto-run a saved script (Phase 2, item 4).** Runtime tab gains a script path,
Browse, "Run on connect", and "Run file now", persisted in `hexforge.ini`
(`luaScriptPath=`, `luaRunOnConnect=`). On the connect transition the file is read
(1 MiB cap, same as settings) and submitted through the async `evalLua` path, once
per connection, so `on_frame` callbacks and NOP installs survive the session. No
DLL change; the sandbox stays isolated.

**Pointer math (Phase 2, item 5).** `umf.read_ptr(addr)`, `umf.write_ptr(addr, v)`,
and `umf.read_ptr_chain(base, off1, off2, ...)`. Each chain step reads a pointer at
`addr + offset` (signed offsets supported, overflow-checked) with the SEH
`safe_copy` guard; a null or unreadable link returns nil. This lets a script
resolve `[base+0x10] -> [ptr+0x20] -> value` and freeze the heap address directly,
without a code NOP. A test builds a real two-hop chain, resolves it, writes through
it, and proves a deliberately broken (null) link returns nil rather than faulting.

**Phase 3 decisions (recorded).** A3: formally accept the detach-window #DB ceiling
(LLVM #115712) — it is an OS/API race we cannot close from user mode, the
CreateRemoteThread barrier adds risk without eliminating it, and Find Writes stays
opt-in with the measured 1/40 idle / 5/40 loaded numbers already in the UI. Phase
D timer scaling and Phase E cave widening remain design work, not implemented here;
both would be Advanced-ack gated and must not widen what default admission writes.

Tests: `umf_test` 662/0 (includes the pointer-chain checks), admission 432/0, data
2363/0 (the native-detach suite is the documented single-step flake; a rerun is
clean), controller 402/0, ui-stack PASS. `umf_runtime.dll`, `hexforge_tool.exe`,
and `hexforge_trainer.exe` built. Manual TEST 45 scripts auto-run + pointer freeze.

## C.67 Phase 2 item 6 (Lua cheat) + packager + string replace; D/E design notes

**Lua script cheat (trainer kind 5).** New kind with an ENABLE and optional
DISABLE Lua chunk. Studio's Trainer has "Add Lua cheat" and an editor; the
Freeze/toggle runs the enable chunk through the async evalLua worker and the
disable chunk on un-toggle, one in-flight chunk per cheat, and a failed enable
reverts the toggle off with the error in Log. The in-game overlay toggle drives
the same Studio path, so a Lua cheat is switchable in-game. Rows load DISARMED
(serializer and parser both force freeze=false), a row with no enable chunk is
refused on save and on load, and the exported runner (no Lua sandbox) shows
"Studio only" and disables the toggle. This is the boundary stated earlier:
Studio/injected Lua first, standalone sandbox later.

**Studio mod packager.** `tool/mod_packager.{hpp,cpp}`: strict manifest validation
(name/version; native-or-lua type with a matching .dll/.lua entry; category and
audience vocabulary) and a single-file UMFPAK1 container. read_mod_package
re-validates and refuses truncated, tampered, overlong or trailing-byte
containers. Runtime tab has manifest/entry/output pickers, Validate, and Package.

**Scoped previewed string replacement.** `tool/string_replace.{hpp,cpp}`:
preview collects a bounded address list (readable or writable scope, chunked with
overlap so boundary matches are neither missed nor double-counted); apply rewrites
exactly the reviewed addresses, verifying each still holds the text first
(two-pass, atomic refusal), and requires equal encoded length. Same-length keeps
the operation from shifting or overwriting neighbouring bytes.

**Phase D / Phase E.** Design notes added in handoff3 §10 rather than code. Timer
scaling (D) needs a monotonic scaled clock, a child-process proof, and an
Advanced gate; cave widening (E) needs a per-body flag/stack/continuation verdict
and a full refusal matrix before admission is loosened. Neither is wired into this
build: loosening the publisher or hooking QPC without those proofs trades the
project's fail-closed stability for a checkbox.

**Status of the big UI items.** The CT table-tree editor and the visual hook
argument inspector remain open, self-contained UI milestones; the underlying data
(CT import model, the hook stub's four spilled integer args) already exists to
build on.

Tests: data 2385/0 (kind-5 round-trip + refusals, 14 packager checks, 4 string
replace checks), umf_test 662/0, admission 432/0, controller 402/0, ui-stack PASS.
`umf_runtime.dll`, `hexforge_tool.exe`, `hexforge_trainer.exe` built.

## C.68 Lua nop/restore bug fix; Hook Inspector; CT tree editor

**The Lua DISABLE bug was real and had a clean cause.** A Lua cheat's ENABLE step
NOP'd the instruction, so the DISABLE step's `umf.aob("89 41 20 ...")` could no
longer find it: the pattern it searched for had been overwritten. The operator's
workaround (save the address in a global) worked but was fragile.

`umf.nop` now returns `true, originalBytes`, and a new `umf.restore(addr [,bytes])`
writes the bytes back. With no argument it restores the most recent NOP at that
address from a 64-entry per-session undo ring (guarded by the Lua exec lock, so no
extra synchronisation). An ENABLE/DISABLE pair can now be:

    -- ENABLE
    local a = umf.aob("89 41 20 48 8B 7C 24 40", "re3.exe")
    nop_addr, nop_orig = a, select(2, umf.nop(a, 3))
    -- DISABLE
    if nop_addr then umf.restore(nop_addr, nop_orig) end

or simply `umf.restore(nop_addr)` if the bytes were not kept. The address global is
still needed (the pattern is gone), but the original bytes no longer have to be
re-derived.

**Hook Inspector.** Each `umf.hook` slot records a hit count and the last four
spilled integer arguments (RCX/RDX/R8/R9) plus the callback result. Writes happen
on the game thread with relaxed interlocked stores read field-by-field, so the
inspector can never block or tear the target. A `hookInspect` IPC method returns a
snapshot; the Runtime tab renders id / target / hits / rcx / rdx / r8 / r9+result
in a live table that refreshes 4x/second. This is the visual hook-argument
inspection that was open. Limitation stated in the panel: XMM and stack-passed
arguments are not captured by the stub.

**CT tree editor.** `tool/ct_tree.{hpp,cpp}` is a validated tree over the entries
from the most recent `.CT` import. Folders can be added, renamed, reordered,
moved between parents, and deleted with their subtree; a folder cannot be moved
under its own descendant, and an item can never be a parent. The Trainer tab draws
it under a "CT tree editor" section. Editing only mutates the tree; a separate
"Add to Trainer" promotes one entry, so reorganising folders can never touch a
live patch.

Tests: data 2409/0 (22 tree checks: build, move, reorder, rename, cycle refusal,
item-as-parent refusal, subtree delete, flatten), umf_test 665/0 (nop/restore
round-trip + undo ring; hookInspect IPC shape), admission 432/0, controller 402/0,
ui-stack PASS. `umf_runtime.dll` relinked after RE3 exited; tool and runner built.

## C.69 Bug pass: Quick Hook syntax, cave alloc fallback, CT drag-drop; UI/UX; Expert mode

**Quick Hook generated invalid Lua (fixed).** The box did `umf.hook(0x%s, ...)`, so
an 0x-prefixed address became `0x0x...` (a Lua syntax error) and a module+offset
never resolved. The target parser now lives in `tool/hook_expr.{hpp,cpp}` and
accepts a bare hex address, 0x-hex, `module+offset` (resolved to
`umf.module_base("mod") + 0x..`), and `dll!func` (quoted for the resolver); the
runtime's `umf.hook` also accepts a numeric address and a bare hex string
directly, so either form works. 11 unit checks pin every shape, including the
exact double-prefix regression.

**Cave "Install detour" alloc (fixed).** A near-site `alloc_exec` can fail in a
fragmented/heavily-ASLR'd image; `install_detour` now falls back to
allocate-anywhere and lets `encode_jump` pick rel32 or the 14-byte FF25 absolute
stub. A self-process test proves `alloc_exec` is sound (near and anywhere both
return a writable cave and release), isolating an environment failure (a live
Find Writes debugger barrier, or a target that blocks RWX) from a code fault; the
UI and the error text now name both causes.

**CT tree drag-and-drop (added).** `draw_ct_node` gained `BeginDragDropSource`/
`AcceptDragDropPayload`: dragging onto a folder moves into it, onto an item moves
to that item's parent at its position, and dropping on empty tree space moves to
the root. The context-menu move/reorder/rename/delete still work.

**UI/UX pass.** The main window no longer scrolls as a whole: the header and tab
bar stay pinned (NoScrollbar/NoScrollWithMouse) and each tab page gets its own
scrolling child, so tab content can never push the tab bar off-screen. Tabs use
FittingPolicyScroll so 15 tabs stay readable instead of being squeezed. The right
child no longer forces a horizontal scrollbar. Runtime response and hook-inspector
boxes are taller, and the default log-stream height is 300px.

**Exported trainer.** With no cover image it now shows a compact branded card
(title initial + target) instead of a giant empty placeholder; the cheat table
uses inner vertical borders with a stretch Feature column, an ON-row tint, and a
filled ON/OFF pill instead of a bare checkbox.

**Expert mode (do-not-block philosophy).** Settings has "Expert mode (advanced
features pre-acknowledged)" behind a modal that states "Advanced Feature: this may
crash or corrupt the target." Once accepted (persisted in hexforge.ini), newly
added raw detours start acknowledged and a header EXPERT badge shows; turning it
off does not disarm anything already applied. Per-item acknowledgement is still
available and still honoured — expert mode removes friction, not the audit trail.
Timer scaling and XMM hook arguments are not in the binary, so they cannot be
"unlocked"; they remain the design notes in §10.

Tests: data 2424/0 (adds 11 hook-expr checks), umf_test 665/0, admission 432/0,
controller 402/0, ui-stack PASS. Runtime DLL, tool, and runner built.

## C.70 Hook crash fixed (detour default), Disasm parser, XMM capture, Phase D speedhack

**The Quick Hook crash was a real design flaw, not a length bug.** A Lua hook
installed a 5-byte jmp (the engine already relocates the stolen prologue and
refuses RIP-relative/branch sites, so length was not the issue). The crash was the
hook's SEMANTICS: the stub ran the callback then `ret`, i.e. it replaced the
function. At a mid-function instruction (`mov [rcx+0x20], eax`) that `ret` pops a
non-return address and crashes. Two changes fix it:

1. **Detour is now the default.** `umf.hook` runs the callback, then restores the
   argument registers and jumps to the trampoline so the ORIGINAL executes and
   control continues untouched. This is valid at any address, including a
   mid-function instruction. Forcing a return value is opt-in (`mode='return'`) and
   is refused at a site that does not look like a function entry unless the caller
   passes `{allow_any=true}`. The Quick Hook UI defaults to detour; its
   force-return box is explicit and warns.
2. **The null-trampoline window is closed.** The target is patched while threads
   are frozen but the chain is only re-wired after resume; a thread running in
   that window could read a NULL original in a detour stub. prepare_hook now
   points every chain entry's user slot at the fresh trampoline before the target
   goes live.

The detour stub also saves/restores XMM0..XMM3 so a float-argument function keeps
its arguments, and records them for the inspector.

**Disasm address parser.** Typing `re3.exe+CD41E1` cleared to 0 because the box
used `strtoull`. Both the Quick Hook and Disasm now share
`hx::resolve_addr_with_modules` (bare hex, 0x-hex, module+offset, case-insensitive
module match); an unloaded module reports why instead of zeroing. 6 checks.

**XMM hook arguments.** The dispatch stub now spills XMM0..XMM3 (low 64 bits) next
to RCX/RDX/R8/R9; `hookInspect` returns an `xmm` array and the Hook Inspector shows
it. This is the "widen the stub to capture XMM" item.

**Phase D speedhack (`umf.speed`/`umf.speed_off`).** Native inline hooks on
QueryPerformanceCounter, GetTickCount64 and GetTickCount publish a scaled,
strictly MONOTONIC clock (`tool/timer_scale.cpp` is the unit-tested reference; the
runtime mirrors the formula). Monotonicity is the hard rule: a clock that ever
moves backwards breaks physics/audio. Rate clamps to 0.25x..4x. Install once, then
update the rate (re-seeding the origin); speed_off restores the real clock. Studio
exposes it in Settings behind Expert mode with a slider and a warning. Live test:
0.25x advanced 10ms and 4x advanced 122ms over the same 30ms Sleep; after
speed_off a real ~44ms; the scaled clock is monotonic.

Tests: data 2443/0 (13 timer-scale checks, 6 address-resolver checks), umf_test
674/0 (detour-mode passthrough, replace-mode still works, XMM capture path, live
speedhack). Admission 432/0, controller 402/0, ui-stack PASS.

## C.71 Detour crash root-caused and fixed (trampoline was correct)

The trampoline builder was never the problem: it relocates the prologue (Zydis),
rebases RIP-relative operands, lifts branches/calls to absolute forms, and jumps
back to the exact continuation boundary. The crash was in the hand-written detour
stub, with two concrete defects:

1. **Args block sat in the shadow space.** The stub wrote the 4 GP + 4 XMM args at
   `[rsp]` and passed `rsp` as the args pointer. But `[rsp..rsp+0x20]` is the Win64
   home/shadow space the C dispatcher is free to spill RCX/RDX/R8/R9 into, so the
   callee overwrote `args[0..3]` with (args-ptr, id, ...) before reading them. The
   callback saw a pointer instead of the game's RCX. The force-return path had used
   `[rsp+0x20]` (above the shadow) and worked, which is why only the detour broke.
   Fixed: the args block now lives at `[rsp+0x20]`, above the shadow space.
2. **No dynamic stack realignment.** A mid-function hook entry has an unknown
   `RSP%16`. The stub did `sub rsp,0x68; call`, which at a mid-function site left
   RSP misaligned and would fault the CRT/Lua SSE (`movaps`) inside the dispatcher.
   Fixed: `push rbp; mov rbp,rsp`, then `mov rsp,rbp; and rsp,-16; sub rsp,0x140`
   before the call, and `mov rsp,rbp` after, so the call is always 16-aligned and
   the original stack/return address is restored exactly.

Additionally hardened while there: the detour stub now saves/restores the full
volatile set (RAX, RCX, RDX, R8, R9, R10, R11, RFLAGS, XMM0..5) so the stolen
instruction and the rest of the function see exactly the registers they had, and
it jumps to the trampoline with a register-free `jmp [rip+relay]` (an 8-byte relay
cell in the stub page, filled by the installer before the target is patched) so
RAX still holds the value a `mov [rcx+0x20], eax` is about to store. That relay is
why the jump preserves every register; `mov rax,cell; jmp [rax]` would clobber RAX
and flags.

Tests: a new direct stub test builds the detour stub, points its relay at a fake
trampoline, and proves (a) the callback sees the real RCX at a normal entry, (b)
RCX reaches the trampoline, and (c) a MISALIGNED entry (RSP%16==0, the mid-function
case) neither faults nor corrupts RCX. Lua hook suite 36/0; full umf_test 680/0;
data 2443/0; admission 432/0; controller 402/0; ui-stack PASS. Runtime DLL, tool,
and trainer rebuilt.

Note: this is exercised in-process by the stub unit test; a live re-test on RE3
(a detour hook on the 3-byte setter, then fire) is the confirming manual step.
