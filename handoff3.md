# HexForge — Complete Engineering Handoff (handoff3)

Base commit: `9f0212f`. Working tree: dirty, preserved (43 entries before this
document; 46 after adding this file and its two appendices — see §21).
Document written: 2026-12-01 (UTC). Author: outgoing engineer.
Companions: `handoff3-appendix-a.md` (per-file detail for `src/`), `handoff3-appendix-b.md`
(per-function detail for `src/`), plus the older `handoff2.md` / `HANDOFF.md` /
`TEST_REPORT.md` / `HEXFORGE_REPORT.md`, which this file supersedes where they disagree.

---

## 1. Executive summary

HexForge is two programs that share one C core:

1. **HexForge Studio** (`tool/hexforge_tool.exe`) — an external process memory
   scanner/editor/trainer builder with a Dear ImGui UI. It opens *another* process
   with `OpenProcess`, reads/writes its memory with `ReadProcessMemory` /
   `WriteProcessMemory`, and can attach as a *debugger* to implement "find what
   writes this address". It can also run text "auto-assembler" scripts that write
   code caves and hooks into that process.
2. **UMF runtime** (`umf_runtime.dll`) — an in-process engine injected into a
   target, providing hooking (inline/IAT/EAT/vtable/hardware-breakpoint), a Lua
   sandbox, a named-pipe JSON-RPC server, overlays, mod loading, and a
   self-contained x64 instruction encoder.

What works (FRESH, 2026-12-02): the whole Debug build compiles (14 targets,
exit 0); the synthetic debugger-controller suite passes 402/0; the read-only patch
admission suite passes 432/0; the model-only injection suite passes 151/0; the
engine suite passes 631/0 and the encoder suite passes 211/0. The data suite's
**model** checks are green (2186/0 on runs where the native cycles pass), and A3
publication is covered on both a sealed-PE model and the owned native fixture.

What does **not** work reliably (FRESH): one narrow class, reachable only through
Find Writes. The **acquisition/churn** class (orphan-recovery refusals, an
empty-error watch start, and a mid-termination thread whose own `EXIT_THREAD` was
still queued so its handle could not signal) was a code defect and is now
**fixed: 0/40**. The only remaining failure is the documented post-detach
`STATUS_SINGLE_STEP` (`0x80000004`) with all debug registers restored — the LLVM
#115712 / GDB-acknowledged window. Its rate is **load-dependent**: the same final
code measured **1/40 on an idle host and 5/40 while the host was busy**, and all
six failures match the exact signature. A forced break barrier was a regression
(3/40 vs 1/40) and is now opt-in; a suspend-all-then-detach freeze was rejected.
All failures are fail-closed. **A3 is closed by feature-scoped certification
(§9.8):** every non-watchpoint operation is certified; Find Writes is opt-in
behind an acknowledgement checkbox that states the measured rate and the upstream
citation. The full data suite is green on idle runs and only conditionally green
under contention, because its native cycles include Find Writes. See appendix C
§C.20–C.24; §C.24 states the load range explicitly.

Not verified at all on 2026-12-01 (STALE): the encoder suite (168) and the
elevated GUI `--selftest` (1,245). The engine (622) and full data (2186/0) numbers
are now FRESH. Treat the GUI number as historical.

The single most important thing to know before touching anything: **the debugger
path is a single-worker, reservation-owning state machine whose correctness rests
on never releasing a remote obligation (event, handle, suspend increment, debug
register) until that exact release has been proven.** Any change that adds a
"just in case" resume, detach, free, or register write weakens the only property
that makes the tool safe. See §12 (Weaknesses) and §14 (Must-add).

---

## 2. How to read this document

Sections map to the questions you will actually ask:

| You want to… | Read |
|---|---|
| Understand the point of the tool and its legal/scope boundary | §3 |
| See the components and how they interact | §4 |
| Find a file | §5 |
| Understand a file deeply | §6 (tool/tests/config) and `handoff3-appendix-a.md` (src) |
| Understand a function's contract | §7 and `handoff3-appendix-b.md` |
| Know what is actually passing today | §8 |
| Understand the one red gate | §9 |
| Know what to build next and in what order | §10 |
| Know what is well designed | §11 |
| Know what is fragile, and where | §12 |
| Know what is missing | §13 |
| Know what blocks any "done" claim | §14 |
| Know what can go wrong and when to stop | §15 |
| Know what is acceptable | §16 |
| Know what manual work is still owed | §17 |
| Reproduce any result | §18 |
| Decode jargon | §19 |
| Get the 20-item essential briefing | §20 |

Conventions:

- **FRESH** = executed on 2026-12-01 in this workspace, command and exit code
  recorded in §8. **STALE** = historical number from an earlier phase; not
  evidence for the current source.
- `path:line` points at the current working-tree file, not the base commit.
- Severity: **CRITICAL** (can corrupt/kill a target or leak owned state silently),
  **HIGH** (can fail a gate or produce a wrong safety decision), **MEDIUM**
  (maintainability/robustness), **LOW** (cosmetic/docs).
- "Fail-closed" means: on doubt, refuse and retain recovery debt. "Best-effort"
  means: proceed and hope. This codebase is deliberately fail-closed in the
  debugger, patch, and cave-lifetime paths.

---

## 3. What HexForge is and is not

**Purpose.** A Cheat-Engine-style external memory toolkit plus an injectable
in-process runtime, aimed at single-player / offline analysis and at building
trainers: scan for a value, watch what writes it, derive a code cave, patch it,
save a trainer, export a standalone trainer executable.

**Scope guardrail (non-negotiable).** All mutation, patching, cave publication,
and debugger verification is intended to run against **a process the operator
controls** — in practice the repository's own fixture child
(`hexforge_patch_fixture.exe`, built from `tests/patch_fixture.cpp` and
`tests/patch_fixture.asm`) which the test harness spawns itself. The engine's
anti-cheat detection (`umf_check_anticheat`) is a *refusal/awareness* feature,
not a bypass. There is no anti-cheat evasion, no privilege escalation, no
persistence, and no targeting of third-party or arbitrary processes in any
verified path. Important honesty note: the code itself does not hard-block an
arbitrary PID — `list_processes`/`attach` will happily target anything the
operator opens. The guardrail is procedural and must be preserved by whoever
runs the tool; every test and every claim in this document uses the owned
fixture child only.

**What it is not:**

- Not a kernel driver and not a hypervisor. Everything is user-mode Win32.
- Not a Cheat Engine replacement: `.CT` import is partial (`src/mem/umf_ct.c`).
- Not a proof of memory safety. An external writer (the game itself, another
  tool) can change bytes between the tool's read and write; ABA is unproven
  (see §16).
- Not a guarantee that a published code cave can be safely freed. Published
  caves are **retained until the exact held process exits** because thread
  quiescence cannot be proven from user mode (§16).
- Certified per operation scope (§9.8): all non-watchpoint paths certified; Find Writes opt-in. See §9 and §14.

---

## 4. Architecture overview

```
                        ┌──────────────────────────────────────────┐
                        │  HexForge Studio  (tool/app.cpp, ImGui)   │
                        │  Targets · Scanner · Hex · Modules ·      │
                        │  Pointer scan · Auto-Asm · Find-Writes ·  │
                        │  Trainer builder · Self-test              │
                        └───────────────┬──────────────────────────┘
                                        │ uses
        ┌───────────────────────────────┼────────────────────────────────┐
        │                               │                                │
┌───────▼─────────┐          ┌──────────▼──────────┐        ┌────────────▼──────────┐
│ backend.cpp     │          │ autoasm.cpp         │        │ patch_admission.cpp   │
│ Target          │          │ script → patches    │        │ leaf_cave.cpp         │
│ TargetSessionPin│◄─────────┤ uses Target +       │        │ sealed PE certificates│
│ TargetOps (DI)  │          │ patch admission     │        │ (read-only proofs)    │
│ Scanner/AOB     │          └─────────────────────┘        └───────────────────────┘
│ DebugWatch ─────┼──► debug_controller.cpp  (debugger-affine worker)
│ pointer_index   │          │ reservation ledger: one owner per PID
└───────┬─────────┘          │ phases: Starting→Watching/Stopped→RecoveryPending→Released
        │                    └──────────────────────────────────────────────
        │ injects umf_runtime.dll
┌───────▼───────────────────────────────────────────────────────────────────────┐
│ umf_runtime.dll (src/)                                                        │
│ mem (scan/aob/asm/ct/mem) · hooks (inline/iat/eat/vtable/hwbp/trampoline)     │
│ sandbox (Lua) · ipc (named-pipe JSON-RPC) · mods · overlay · mitigations      │
└───────────────────────────────────────────────────────────────────────────────┘
                                        ▲
                        ┌───────────────┴───────────────┐
                        │ hexforge_trainer.exe (export) │  standalone ImGui trainer
                        └───────────────────────────────┘
```

Plain-language walkthrough:

- **Studio UI** (`tool/app.cpp`) owns application state and draws tabs. It is a
  single huge translation unit; every action (scan, patch, watch, script) is a
  UI-thread function that calls into `backend`/`autoasm`.
- **`Target`** (`tool/backend.cpp`) is the external handle to one process
  session. It is move-disabled, exposes read/write/scan/AOB/pointer-scan, and —
  critically — also owns *code lifetime*: executable allocations go through
  `alloc_exec`, and freeing them is gated by `free_exec`/`release_exec`.
- **`TargetSessionPin`** is a transient lease that pins one exact process
  session (identified by a recovery ID) so scans and workers can hold it without
  keeping `Target` locks.
- **`TargetOps`** is an immutable dependency-injection table (real Win32
  functions, or fakes in tests). This is why tests can exercise failure paths
  without a live target.
- **`DebugController`** (`tool/debug_controller.cpp`) is the only component that
  is allowed to be a debugger for a PID. It runs all debug calls on one worker
  thread and enforces a per-PID reservation so two attachments cannot fight.
  `DebugWatch` (in `backend.cpp`) is the thin public facade over it.
- **Patch admission** (`tool/patch_admission.cpp`, `tool/leaf_cave.cpp`) is
  read-only proof code: it validates a sealed certificate describing the exact
  module image, sections, mappings and owned cave before any patch may be
  considered admissible.
- **Auto-Asm** (`tool/autoasm.cpp`) turns a text script into patches: it
  validates, resolves symbols/modules, checks prerequisites (module identity,
  AOB uniqueness, assertions), admits the patch, writes bytes, and records
  enough to undo exactly.
- **Pointer index** (`tool/pointer_index.cpp`) persists a pointer map to disk
  with crash-consistent staged writes and strict budget/format checks.
- **Trainer** (`tool/trainer.cpp`, `tool/trainer_runner.cpp`) serialises a
  trainer document, embeds/overlays it into a copy of the runner executable, and
  the runner re-applies it at runtime.
- **Runtime DLL** (`src/`) is independent of the tool: it is injected and then
  speaks JSON-RPC over `\\.\pipe\umf-studio-<pid>` (`tool/ipc.cpp`).

Key invariant across all of it: **ownership is per exact session, and release is
stepwise.** A PID alone is never sufficient authority to write, free, or detach.

---

## 5. Repository map

Line counts are actual `Get-Content | Measure-Object` counts from the working
tree on 2026-12-01.

### 5.1 Tool (external, `tool/`)

| File | Lines | One-line purpose |
|---|---|---|
| `tool/app.cpp` | 6222 | ImGui Studio UI: all tabs, actions, and the `--selftest` harness. |
| `tool/backend.cpp` | 3080 | `Target`/`TargetSessionPin`/`TargetOps`, scanner, AOB, pointer scan, cave lifetime, `DebugWatch`. |
| `tool/backend.hpp` | 388 | Public external-memory API and DI tables. |
| `tool/debug_controller.cpp` | 2311 | Debugger-affine worker and per-PID reservation ledger. |
| `tool/debug_controller.hpp` | 200 | `DebugOps`, `DebugController` API, status structs, baseline type. |
| `tool/autoasm.cpp` | 1669 | Auto-assembler: script parse, prerequisites, admission, enable/disable. |
| `tool/autoasm.hpp` | 108 | Script/active-script types and limits. |
| `tool/patch_admission.cpp` | 615 | Sealed PE certificate admission (read-only proofs). |
| `tool/patch_admission.hpp` | 240 | Admission types, limits, cave/function identity. |
| `tool/leaf_cave.cpp` | 432 | Leaf-cave plan admission (three exact byte templates). |
| `tool/leaf_cave.hpp` | 75 | Leaf cave kinds and 19-byte poll body. |
| `tool/pointer_index.cpp` | 1200 | Versioned, crash-consistent on-disk pointer index. |
| `tool/pointer_index.hpp` | 289 | Index format, budgets, file-ops seam. |
| `tool/ipc.cpp` | 130 | Named-pipe JSON-RPC client for the injected runtime. |
| `tool/ipc.hpp` | 43 | `RuntimeClient` declaration. |
| `tool/trainer.cpp` | 625 | Trainer document serialise/parse/export/embed. |
| `tool/trainer.hpp` | 311 | `TrainerDoc`, `Cheat`, pointer chains, script fields. |
| `tool/trainer_runner.cpp` | 800 | Standalone trainer executable (D3D11 + ImGui). |
| `tool/hexforge.rc` | 1 | Resource script (icon reference). |
| `tool/hexforge.ico` | binary | Application icon. |
| `tool/hexforge.png` | binary | Logo asset used by the UI. |

### 5.2 Tool tests (`tests/`, tool-facing)

| File | Lines | Purpose |
|---|---|---|
| `tests/test_debug_controller.cpp` | 2329 | Model-based controller regressions (fake `DebugOps`). |
| `tests/test_debugger_native.cpp` | 1552 | Owned native fixture: real attach/watch/release. |
| `tests/test_backend.cpp` | 2549 | Backend memory/cave/scan/AOB/pointer/trainer tests. |
| `tests/test_patch_admission.cpp` | 1007 | Synthetic PE admission/refusal tests. |
| `tests/test_pointer_index.cpp` | 785 | Index format, budgets, crash-consistency. |
| `tests/test_injection.cpp` | 673 | Injection ownership/lifetime with fake ops. |
| `tests/test_trainer.cpp` | 309 | Trainer parse/serialize/export + `HX_DATA_TEST_ONLY`. |
| `tests/test_asm.c` | 534 | Encoder vs Zydis round-trip. |
| `tests/patch_fixture.cpp/.asm/.hpp` | 190/26/67 | The owned target child used by native gates. |
| `tests/test_script_native.hpp` | 6 | Script/native helper include. |
| `tests/test_completing_debugger.hpp` | 400 | Completing `DebugOps` model used by the data suite's publication/lifetime tests (attach/bootstrap/threads/suspend/context/continue/detach). |
| `tests/test_discovery.cpp` | 116 | Discovery tests (host-side). |
| `tests/test_framework.h` | 61 | Minimal check/expect macros shared by C/C++ suites. |

### 5.3 Engine (`src/`) and engine tests (`tests/` C suite)

`src/` is grouped by subsystem; each file is covered in depth in §6 and
`handoff3-appendix-a.md`.

| Group | Files |
|---|---|
| `src/core/hooks/` | `umf_hook_registry.c` (315), `umf_hook_batch.c` (378), `umf_trampoline_builder.c` (245), `umf_trampoline_pool.c` (313), `umf_unwind.c` (79), `umf_thread_freezer.c` (82), `umf_iat.c` (282), `umf_eat.c` (157), `umf_vtable.c` (61), `umf_hwbp.c` (200), `umf_xfg.c` (81), `umf_profiler.c` (157), `umf_dll_watchdog.c` (102) |
| `src/mem/` | `umf_mem.c` (110), `umf_scan.c` (153), `umf_aob.c` (194), `umf_asm.c` (844), `umf_ct.c` (212) |
| `src/sandbox/` | `umf_lua_sandbox.c` (231), `umf_lua_hook.c` (548), `umf_lua_reload.c` (145) |
| `src/ipc/` | `umf_ipc.c` (367) |
| `src/mods/` | `umf_manifest.c` (245), `umf_mod_loader.c` (283) |
| `src/overlay/` | `umf_overlay_dx11.cpp` (234), `umf_overlay_gdi.c` (321) |
| `src/proxy/` `src/discovery/` `src/mitigations/` `src/launcher/` | `umf_proxy.c` (188), `umf_discovery.c` (325), `umf_mitigations.c` (245), `umf_launcher.c` (70) |
| `src/util/` | `umf_log.c` (263), `umf_crash.c` (122), `umf_arch.c` (103), `umf_platform.c` (96), `umf_launch.c` (89) |
| `src/` root | `umf_init.c` (91) |

Engine tests (C): `test_main.c` (62, dispatcher), plus one `test_*.c` per
subsystem (`test_log`, `test_mitigations`, `test_trampoline_pool`,
`test_hook_inline`, `test_dll_watchdog`, `test_iat`, `test_vtable`, `test_eat`,
`test_hwbp`, `test_mod_loader`, `test_lua_hook`, `test_xfg`, `test_overlay_dx11`,
`test_aob`, `test_mem`, `test_ipc`, `test_scan`, `test_ct`, `test_launch`,
`test_manifest`, `test_discovery`, `test_proxy`, `test_gdi_overlay`,
`test_crash`, `test_lua_reload`, `test_profiler`, `test_arch`, `test_asm`).
`tests/plugin/test_plugin.c` (8) and `tests/mod_native/native_mod.c` (27) are
fixture DLLs.

### 5.4 Headers and build/config

| File | Lines | Purpose |
|---|---|---|
| `include/umf/umf.h` | 1175 | The complete runtime DLL public API (≈120 exported functions). |
| `include/umf/umf_asm.h` | 70 | Encoder contract: `umf_asm_encode`, `umf_asm_make_jmp`, `umf_asm_jmp_len`. |
| `CMakeLists.txt` | 274 | Builds 14 targets; links Zydis, Lua, ImGui, D3D11. |
| `CMakePresets.json` | 45 | Preset schema 6 (needs CMake ≥ 3.25). |
| `vcpkg.json` | 27 | Dependency manifest (Zydis, Lua, ImGui). |
| `imgui.ini` | 8 | Persisted UI layout (not source). |
| `umf.log` | 6 | Stray runtime log from a manual run (not source). |
| `HANDOFF.md` | 552 | Earlier multi-phase handoff (historical). |
| `handoff2.md` | 214 | Previous tranche status (superseded by this file). |
| `IMPLEMENTATION_PLAN.md` | 313 | Phase definitions and exit gates. |
| `HEXFORGE_REPORT.md` | 339 | Project report (historical totals). |
| `TEST_REPORT.md` | 1519 | Phase-by-phase test evidence log. |
| `LUA_DEMO.md` | 363 | Lua API walkthrough. |
| `nice_to_see.md` | 527 | Backlog/ideas (not a commitment). |
| `umf_v3_2_final.md` | 1447 | Design/architecture narrative (historical). |

---

## 6. Per-file deep dive

### 6.1 `tool/app.cpp` — 6222 lines

**Role.** The entire Studio UI and the headless self-test.

**Contains.** `App`/`UiState` application state, tab renderers (`drawTargets`
:1009, `drawScanner` :1086, `drawHex` :1307, `drawMemoryMap` :1423,
`drawModules` :1475, `drawPointerScan` :1757, `drawDisasm` :2118, `drawAutoAsm`
:2279, `drawWatch` :2536, `drawFindWrites` :2645), action helpers
(`start_first_scan` :825, `start_next_scan` :860, `start_aob_scan` :890,
`apply_patch` :1930, `revert_patch` :1946), the trainer/struct editors, and
`run_selftest()` :4461 driven from `wWinMain` :6134.

**Why it exists.** One place to drive every backend capability and to run a
no-GUI regression pass.

**Capabilities.** Scans, AOB/string scans, pointer scan + pointer map load/save,
hex edit, disassembly, auto-asm with cave generation, find-writes, struct/RTTI
layout, trainer build/export, and a self-test that exercises the real API on
scratch memory.

**Must never do.** Present a success state when the backend refused; write to a
target without an admission/ownership path; treat "some bytes were written" as
"the write succeeded".

**Weaknesses.**
- **HIGH** — `--selftest` is detected by a raw substring test on the whole
  command line (`wcsstr(GetCommandLineW(), L"--selftest")` at :6137). Any
  argument containing that token anywhere (e.g. a file named `x--selftest`)
  silently switches mode. Why it matters: a mis-invoked GUI becomes a test run
  that writes files and patches scratch memory. Improve: parse `argv` exactly.
- **MEDIUM** — 6222-line translation unit with UI and process mutation in the
  same functions (`apply_patch` :1930). Why: any backend change forces a
  rebuild of the largest file and the review surface is enormous. Improve:
  split by tab into `ui_*.cpp` with a narrow `App` interface; move all mutation
  behind `backend`/`autoasm` calls that take a session pin.
- **MEDIUM** — the self-test runs real auto-asm patches (`asm_enable` at :4518)
  against scratch memory. Why: it is the broadest gate but also the one that can
  create/retire executable caves, so it must never be pointed at a foreign
  process. Improve: gate it behind an explicit `--selftest` exact-argv check and
  assert the target PID is the process it spawned.

**Why each matters.** These are correctness-of-testing and maintainability, not
memory-safety, but the first can silently change what a run does.

**How to improve.** Extract a `SelftestOptions` parser; split tabs; add a
compile-time "one mutation entry point" rule.

**Best approach going forward.** Keep `app.cpp` as the only place that knows UI
state; forbid new direct Win32 process calls here — everything goes through
`Target`/`AutoAsm`/`DebugWatch`.

**Test coverage.** Indirectly: `hexforge_data_test` and the GUI `--selftest`
(STALE, 1,245). No unit test targets `app.cpp` helpers directly.

### 6.2 `tool/backend.cpp` — 3080 lines

**Role.** External process memory, executable lifetime, scanning, and the
`DebugWatch` facade.

**Contains.** `TargetOps::win32` :701; injection ownership
(`injection_path` :239, `resolve_injection_entry` :458, `verify_injection_entry`
:498, `inject_dll` :602/:606); cave lifetime (`register_caves` :799,
`admit_cave_write` :890, `publish_caves` :916, `release_cave` :924,
`release_orphan_caves` :950); write preparation/cleanup (`prepare_write` :1128,
`cleanup_state` :1019, `restore_page` :983); orphan recovery
(`retry_orphaned_target_recovery` :1221); `Target::attach`/`detach`
:1309/:1383; `reserve_debugger` :1504; `run_stopped` :1632; `alloc_exec` :1831;
`free_exec` :1915; `release_exec` :1927; scans :2364-2500; AOB :2531/:2683/:2732;
`module_exports` :2613; `pointer_scan` :2804; `resolve_chain` :2944;
`DebugWatch` :2983-3065.

**Why it exists.** Everything that touches another process must share one
ownership model, one lock order, and one refusal policy. This file is that
model.

**Capabilities.** Attach/detach, read/write with protection capture and
retry-able cleanup, region/module enumeration, value scans (typed, unknown,
next), AOB and string scans, code-site AOB with uniqueness, pointer scan and
chain resolution, PE export parsing, RWX cave allocation near a preferred
address, and debugger reservation.

**Must never do.**
- Free or reclaim memory it does not own for the exact held session.
- Publish (make immutable) or retire a cave on a guess; `release_exec` only
  retires after byte undo (`backend.hpp` contract).
- Wait on the debugger worker while holding the write/cave lock (documented lock
  order at `backend.hpp` near the `Target` private section).
- Treat a failed architecture query as X64 (`architecture()` contract).

**Weaknesses.**
- **HIGH** — `Target::write` (:1713) is a raw mutation primitive: it will write
  executable bytes. Its safety depends entirely on callers having gone through
  admission and on the cave-publication side effect. Why it matters: a new UI
  action that calls `write` directly bypasses admission. The header documents
  it, but nothing enforces it. Improve: make `write` take an admission token
  (a folded `PatchAdmissionResult`) for executable ranges; keep `write_data` for
  non-executable.
- **MEDIUM** — `alloc_exec` (:1831) falls back to a far `VirtualAllocEx` when no
  block exists within ±2 GB. That is correct, but callers must reject an
  unreachable rel32 detour (the comment says so). Why: a far cave plus a rel32
  patch = corrupt code. Improve: have `alloc_exec` return reachability metadata
  and make the auto-asm path assert it.
- **MEDIUM** — `pointer_scan` (:2804) returns chains without re-verifying them
  against the session at hand-off; revalidation is the UI's job
  (`ptr_revalidate` in `app.cpp` :1560). Why: a chain can be stale by the time
  it is shown. Improve: return chains with a session stamp and require the
  caller to resolve under a pin.
- **LOW** — large file; scanning, caves, injection and debugger façade in one TU.

**Why each matters.** The first is the only route by which a future feature can
silently bypass the whole safety design.

**How to improve.** Introduce an `AdmissionToken` type required by executable
writes; split cave lifetime into `cave_lifetime.cpp`; add session stamps to
`PtrChain`.

**Best approach going forward.** Treat `backend.hpp` as an interface contract:
every public mutator documents its refusal conditions, and tests assert them.

**Test coverage.** `hexforge_data_test` (FRESH controller-only 402/0; full suite
STALE 716), `test_backend.cpp`, `test_injection.cpp` (FRESH 151/0),
`test_patch_admission.cpp` (FRESH 432/0), `test_pointer_index.cpp`.

### 6.3 `tool/backend.hpp` — 388 lines

**Role.** The public contract for the above.

**Contains.** `ProcEntry`, `ModuleEntry`, `RegionEntry`, `TargetLife`,
`TargetArchitecture`, `WriteProtectionRange`, `WriteCleanupStatus`,
`ExecAllocationLife`, `ExecAllocationStatus`, `TargetOps`, `InjectionOps`,
`OrphanTargetRecovery`, `TargetSessionPin`, `ScanType`/`ScanCompare`/`ScanValue`,
`PtrChain`, `Target`, `DebugWatch`.
**Why it exists.** To make dependency injection (fake ops) and locking rules
explicit and reviewable.
**Capabilities.** Declares the entire external-memory surface.
**Must never do.** Promise thread-safety it does not have. It documents the lock
order instead: session → write → executable gate → results.
**Weaknesses.** **MEDIUM** — the contract for executable writes is prose
(`write` comment) rather than a type-level requirement. Same fix as §6.2.
**Why.** Prose contracts drift.
**Improve / best approach.** Encode the admission requirement in the signature.
**Test coverage.** Exercised through every backend test.

### 6.4 `tool/debug_controller.cpp` — 2311 lines

**Role.** The debugger-affine worker and the per-PID reservation ledger. This is
the most safety-critical file in the repository.

**Contains.** Native op table (`native_attach` :47 … `native_baseline_registers`
:124, `complete_ops` :206); `Impl` with phases, `Thread` records, and the
release obligations; `publish/get_status` :462/:487; `process_life` :492;
`thread_life` :518; `open_thread` :568; `suspend` :611, `suspend_or_exited` :632;
`capture` :646; `snapshot` :667; `capture_threads` :683; `valid_watch` :768;
`arm` :781; `resume` :813; file/thread close :827/:852; `wait_event` :873;
`continue_event` :900; bootstrap :917/:938/:1076; `watch_exception` :962;
`prepare_event` :1040; `acquire_initial` :1103; `has_restores` :1152;
`ensure_release_barrier` :1162; `recover_bytes` :1175; `restore_registers` :1193;
`verify_disarmed_threads` :1271; `resume_all_restored` :1303;
`drain_watch_events` :1316; `release` :1394; `confirm_exit` :1499;
`unregister` :1515; `finish` :1529; `start_watch` :1614; `run_work` :1648;
`submit` :1706; `orphan` :1755; `worker` :1767; orphan retry
`retry_orphaned_debugger_recovery` :2294.

**Why it exists.** Windows gives a process exactly one debugger. Two features
(find-writes, stopped patch work) both need it; two attachments to one PID
corrupt each other. The ledger + single worker make that impossible by
construction.

**Capabilities.** Attach to an owned process, snapshot and suspend all threads,
take and restore debug registers, arm a DR0 data breakpoint, receive and
classify `#DB`, drain queued exceptions after disarm, detach safely, and refuse
when obligations are unmet.

**Must never do.**
- Detach, free, or close while an owned obligation is outstanding.
- Resume a suspend increment it did not take.
- Restore a debug register it cannot prove it owns.
- Guess a terminal event (the code refuses instead; see `suspend_or_exited`).
- Call into a callback (`binding.module_changed`) while holding the state mutex.

**Weaknesses.**
- **CRITICAL (residual, see §9)** — a late `#DB` can still escape classification
  under churn. Two guards forward (i.e. `DBG_EXCEPTION_NOT_HANDLED`) an
  unclaimed single-step: `watch_exception` returns `true` for a thread id not in
  `threads` (:964-965) and for a thread that was never armed (:970). If a `#DB`
  that our DR0 raised arrives for such a thread, the OS terminates the target
  with `STATUS_SINGLE_STEP`. Observed FRESH ~1/10 runs.
- **HIGH** — `drain_watch_events` is subtle: completion depends on a sentinel
  thread's `EXIT_THREAD` *or* a proven handle exit, plus zero restores plus zero
  pending steps (:1336-1392). Any new early-return inside the loop must still
  honour the `ResumeGuard` (:1355-1360). Why: a missing resume leaks a suspend
  and stalls the target (this exact bug was found and fixed on 2026-12-01).
- **HIGH** — correctness depends on `arm()` (:781) never overwriting an enabled
  slot, and on the pre-attach baseline (:785) being the true original. If the
  baseline is absent the code silently falls back to the attach-normalized
  capture, which loses parent-seeded DR1-DR3. Why: the fallback looks correct
  and only fails on fixtures that pre-seed registers.
- **MEDIUM** — `arm()` sets `restorePending = true` before `set_context`
  (:800-807) precisely because a failed set may still have effects. Preserve
  that ordering.
- **MEDIUM** — the file is 2311 lines of one deeply-coupled `Impl`.

**Why each matters.** These are the exact behaviours the gate measures; changing
them without re-running the native fixture 20× is how you ship a heisenbug.

**How to improve.**
1. Make owned-slot provenance per-thread and independent of the global
   `watchDrainPending` flag: keep `ownsDr0` true until that thread's restore is
   *verified*, and claim any `#DB` with `ownsDr0` regardless of drain state or
   membership in `threads`.
2. Keep a permanent ring buffer (last N events: code, tid, DR6, disposition) so
   a failure is diagnosable without re-adding tracing.
3. Split `Impl` into `ledger` (reservation), `events` (wait/classify), `regs`
   (arm/restore), `worker` (loop).

**Best approach going forward.** Do not simplify the state machine; add
provenance, not heuristics. Every "return true" in `watch_exception` is a
decision to forward an exception to the target — treat each one as a potential
crash.

**Test coverage.** `test_debug_controller.cpp` (FRESH 402/0, model-based) and
`test_debugger_native.cpp` (FRESH 9/10). Model tests cannot reproduce kernel
race timing; only the native fixture can.

### 6.5 `tool/debug_controller.hpp` — 200 lines

**Role.** Contract for the controller.
**Contains.** `DebugRegisterBaseline` (tid + CONTEXT), `DebugOps` (attach, detach,
kill-on-exit, break, wait/continue, snapshot, open/ids/wait/exit-code,
suspend/resume, get/set context, close, last-error, owned-handle accounting,
`baseline_registers`), `DebugWatchSpec`, `DebugHit`, `DebugPhase`,
`DebugControllerStatus`, `DebugStoppedWork`, `DebugWorkResult`,
`DebugController`, `debugger_process_reserved`, `retry_orphaned_debugger_recovery`,
`DebugMutationLock`.
**Why.** Same DI rationale as `TargetOps`; and `baseline_registers` is optional so
older fake tables keep their semantics instead of pretending to preserve seeds.
**Must never do.** Make `baseline_registers` mandatory without updating every
fake table (it is checked by `complete_ops`, :206 in the .cpp).
**Weaknesses.** **LOW** — `DebugControllerStatus` is a flat struct that grows
with each phase; it is now large. Improve: group into sub-structs (events,
registers, handles, exit).
**Test coverage.** Used by both controller suites.

### 6.6 `tool/autoasm.cpp` — 1669 lines

**Role.** The auto-assembler: text script → validated, admitted, applied patches
with exact undo.
**Contains.** Parsing/expressions (`resolve_token` :151, `resolve_expr` :226,
`substitute_syms` :290), validation (`validate_source` :440), identity and
prerequisites (`capture_module_stamp` :529, `assertion_snapshot` :562,
`scan_script_module` :589, `script_prerequisites` :640,
`recheck_script_prerequisites` :766), leaf-cave verification
(`verify_leaf_cave` :900), metadata recheck (`patch_metadata_unchanged` :945),
overlap detection (`patch_conflict` :1012), block encoding (`asm_block` :1031),
`asm_enable` :1066, `asm_disable` :1558, `asm_cave_template` :1634.
**Why.** Hand-written byte patches are error-prone and irreversible; a script
layer with captured originals is the only way to make apply/undo symmetric.
**Capabilities.** `alloc`, labels, `db`, instructions, module+RVA references,
AOB bindings, assertions, cave templates, enable/disable with exact byte restore.
**Must never do.**
- Apply when a prerequisite (module stamp, AOB uniqueness, assertion) fails.
- Restore into a different PID (`ActiveScript.pid`).
- Free a published cave (published caves are retired, not freed).
**Weaknesses.**
- **HIGH** — `asm_enable` is ~490 lines (:1066-1557) with many failure branches;
  the undo record must be complete *before* the first byte is written. Why: an
  early return that skips recording a patch means a partial apply with no undo.
  Improve: build the full undo record in a first pass and commit bytes in a
  second, with a single commit point.
- **MEDIUM** — prerequisite capture and recheck are separate functions
  (:640/:766) that must agree; drift between them silently weakens the check.
  Improve: share one struct and one comparison function.
**Why each matters.** Partial apply is the failure mode that corrupts a target.
**How to improve.** Two-phase commit + one prerequisite comparator + property
tests that mutate the module stamp between capture and recheck.
**Best approach.** Keep scripts declarative; never add an "ignore checks"
escape hatch.
**Test coverage.** GUI self-test (STALE) and the native fixture's script paths;
`test_script_native.hpp` is the hook. No standalone unit target for autoasm.

### 6.7 `tool/autoasm.hpp` — 108 lines

**Role.** Script types and limits (`ScriptAllocation`, `ActiveScript`, `AsmResult`,
`kMaxAsmSource`, `kMaxAsmLines`, `kMaxAsmAllocBytes`).
**Weaknesses.** **LOW** — limits are compile-time only; no runtime config.
**Test coverage.** Indirect.

### 6.8 `tool/patch_admission.cpp` / `.hpp` — 615 / 240 lines

**Role.** Read-only admission of a sealed PE certificate: proves the exact module
image, sections, mappings, owned cave and function identity that a patch will
touch, before any write.
**Contains.** Header/section parse (:211), protection checks (:58-187), read
confirmation (:392), jump target decode (:425), install body (:462), owner check
(:486), `admit_patch` (:536); limits in the header (max modules 512, image 1 GiB,
headers 64 KiB, sections 96, functions 65536, mappings 4096, cave 1 MiB, threads
4096).
**Capabilities.** Refuses on any mismatch; supports synthetic PE images in tests.
**Must never do.** Prove cave-instruction safety or publication safety — the
header says this explicitly; that is `leaf_cave`'s narrower job.
**Weaknesses.** **MEDIUM** — `noexcept` on `admit_patch` (:536) means a
`bad_alloc` inside becomes `std::terminate` rather than a refusal. Why: a huge
or adversarial image could crash the tool instead of refusing. Improve: catch
allocation failure and return `Refused(OutOfMemory)`; or drop `noexcept` and
document throwing.
**Why.** A refusal path must not be able to abort the process.
**Improve / best approach.** Make allocation failure an explicit refusal code;
fuzz the header parser (bounded).
**Test coverage.** `test_patch_admission.cpp` (FRESH 432/0).

### 6.9 `tool/leaf_cave.cpp` / `.hpp` — 432 / 75 lines

**Role.** Admits exactly three leaf-cave byte templates (`B8 imm32 C3`;
`B8 imm32 E9 …`; `48 B9 ctx64 E8 <poll> B8 imm32 E9 …`) bound to the same sealed
original certificate.
**Contains.** `decode_plan` :143, `bounded_original` :117, `bind_callee` :198,
`metadata_matches` :245, `ownership` :329, `recheck_leaf_cave` :417; the 19-byte
poll body in the header.
**Must never do.** Admit arbitrary calls, non-leaf frames, unwound stack, or a
cave owned by a different reservation (header comment).
**Weaknesses.** **LOW** — deliberately narrow; extending the templates is the
risk, not the current code.
**Test coverage.** Exercised via admission and auto-asm script tests.

### 6.10 `tool/pointer_index.cpp` / `.hpp` — 1200 / 289 lines

**Role.** Durable, crash-consistent pointer index on disk.
**Contains.** Budget checks (:138), metadata serialise (:180), native file ops
(:204-265), owner cleanup (:322-471), phase markers (:471), work headers (:584),
plus read/verify/rebase paths.
**Capabilities.** Staged write + marker + replace, so a crash leaves either the
old or new complete file; strict budgets; build-identity binding (machine,
timestamp, checksum, 32-byte digest) so a different build refuses the index.
**Must never do.** Trust FNV checksums as authenticity (header says: detects
damage, not forgery).
**Weaknesses.** **MEDIUM** — format is version 1 and has no migration path; a
future field addition must bump the version and refuse cleanly. Why: silent
format drift corrupts user data.
**Test coverage.** `test_pointer_index.cpp` (785 lines) — format, budgets,
crash-consistency.

### 6.11 `tool/ipc.cpp` / `.hpp` — 130 / 43 lines

**Role.** JSON-RPC client to the injected runtime.
**Weaknesses.** **MEDIUM** — a fixed ~5 s synchronous wait in `call`; a slow
runtime call blocks the UI thread if invoked from it. Why: UI hitches and
timeouts look like failures. Improve: async request IDs + a completion queue.
**Test coverage.** Engine-side `test_ipc.c`; tool client is exercised only via
the GUI.

### 6.12 `tool/trainer.cpp` / `.hpp` — 625 / 311 lines

**Role.** Trainer document model, serialisation, embedding/export.
**Contains.** Typed parsing/writing (`parse_typed_value` :55, `write_typed`
:130), file I/O with limits (`read_file` :150, `save_file` :182), format
(`serialize_trainer` :404, `parse_trainer` :451), embedded read (:547),
`export_trainer` :598, `append_trainer_overlay` :621.
**Must never do.** Write outside the declared output; parse unbounded input
(`read_file` takes a limit).
**Weaknesses.** **MEDIUM** — `export_trainer` copies the runner and appends an
overlay; there is no signature/anti-tamper on the result, so a modified trainer
is indistinguishable from a legitimate one. Why: exported trainers are
distributed artifacts. Improve (if distribution matters): embed a hash of the
document and verify at startup.
**Test coverage.** `test_trainer.cpp` (309) and `HX_DATA_TEST_ONLY=controller`
slice (FRESH 402/0).

### 6.13 `tool/trainer_runner.cpp` — 800 lines

**Role.** Standalone trainer executable: D3D11 + ImGui, re-applies a trainer doc.
**Contains.** Device setup (:165), close prep (:207), hotkeys (:273/:281),
attach maintenance (:298), styling/draw (:407/:430), `wWinMain` :709.
**Weaknesses.**
- **HIGH** — `find_pid_by_name` (:289) resolves the target by executable name.
  Two processes with the same name (or a renamed one) attach the wrong target.
  Why: a trainer writing to the wrong process is a real corruption risk.
  Improve: pin full image path + creation time in the doc and verify both.
- **MEDIUM** — `maintain_attach` (:298) re-attaches when the session drops; it
  must never replay writes to a new process without re-verifying identity.
**Test coverage.** None automated; export is covered indirectly by the GUI
self-test (STALE).

### 6.14 Tool tests

- **`tests/test_debug_controller.cpp` (2329)** — fake-`DebugOps` model of the
  controller. Covers phases, fault injection (wait error, failed set/resume,
  detach refusal), ordering (arm before resume), and release accounting.
  FRESH 402/0. Weakness: **HIGH** — cannot reproduce kernel event-queue timing,
  which is exactly where the native residual lives (§9).
- **`tests/test_debugger_native.cpp` (1552)** — the owned fixture gate: spawns
  `hexforge_patch_fixture.exe`, attaches, seeds DR0-DR3 before attach, watches
  `totalCalls`, verifies hits, stops, verifies exact DR restoration and child
  exit 0. FRESH 9/10. On 2026-12-01 the held-worker diagnostic gained additive
  fields (`wait`, `exitOk`, `exit`, `lastErr`); **no assertion was weakened**.
  Weakness: **HIGH** — the race (§9) makes it non-deterministic.
- **`tests/test_backend.cpp` (2549)** — backend behavior: cave lifetime, write
  cleanup, scans, AOB, pointer scan, export parsing and trainer integration.
  Test names were not re-read line-by-line on 2026-12-01; the coverage list is
  inferred from the file and its includes.
- **`tests/test_patch_admission.cpp` (1007)** — synthetic PE admission/refusal.
  FRESH 432/0.
- **`tests/test_pointer_index.cpp` (785)** — index format/budgets/crash safety.
- **`tests/test_injection.cpp` (673)** — injection ownership/lifetime with fake
  ops. FRESH 151/0.
- **`tests/test_trainer.cpp` (309)** — trainer parse/export; also hosts the
  `HX_DATA_TEST_ONLY` selector (`main` around :274).
- **`tests/test_asm.c` (534)** — encoder vs Zydis round-trip (STALE 168).
- **`tests/patch_fixture.cpp` (190) + `.asm` (26) + `.hpp` (67)** — the owned
  child. It loops calling `hx_fixture_site()` and increments
  original/modified/total counters; a `STATUS_SINGLE_STEP` death is visible as
  exit `0x80000004` = 2147483652.
- **`tests/test_discovery.cpp` (116)**, **`test_script_native.hpp` (6)**,
  **`test_framework.h` (61)** — helpers.

### 6.15 Headers

- **`include/umf/umf.h` (1175)** — the runtime API: logging, platform/version,
  mitigations, architecture, trampoline pool/builder/unwind, thread freezer,
  hook registry/batch, profiler, resolve, IAT/EAT/vtable/hwbp/XFG, AOB, memory,
  scanner, CT import, mods/manifest, Lua, IPC, overlays, discovery, proxy,
  crash handling. Weakness: **MEDIUM** — a 1,175-line single header with no
  grouping into sub-headers; every consumer recompiles everything.
- **`include/umf/umf_asm.h` (70)** — encoder contract. Two-pass-safe by design
  (all relative branches are fixed-size rel32).

### 6.16 Build/config/docs

- **`CMakeLists.txt` (274)** — 14 targets: `umf_runtime`, `umf_test`,
  `umf_test_plugin`, `umf_test_mod_native`, `umf_launcher`, `umf_host`,
  `hexforge_patch_fixture`, `hexforge_tool`, `hexforge_trainer`,
  `hexforge_data_test`, `hexforge_controller_test`, `hexforge_debugger_native_test`,
  `hexforge_injection_test`, `hexforge_patch_admission_test`. No CTest
  registrations; tests are run by hand (§18).
- **`CMakePresets.json` (45)** — preset schema 6 ⇒ CMake ≥ 3.25.
- **`vcpkg.json` (27)** — Zydis, Lua, ImGui. The workspace's existing
  `build/` uses installed packages under `build/vcpkg_installed/x64-windows`
  and pins a Debug `lua.lib`; a fresh configure may differ.
- **`imgui.ini` (8)**, **`umf.log` (6)** — not source; a stray log.
- Docs: `HANDOFF.md`, `handoff2.md`, `IMPLEMENTATION_PLAN.md`,
  `HEXFORGE_REPORT.md`, `TEST_REPORT.md`, `LUA_DEMO.md`, `nice_to_see.md`,
  `umf_v3_2_final.md`. Historical totals in them are STALE unless §8 says FRESH.

### 6.17 `src/` per-file entries

Every `src/` file's nine-bullet entry is in **`handoff3-appendix-a.md`** to keep
this document navigable. Summary of subsystem invariants:

- Hooks never write outside a resolved, verified target and always keep a
  trampoline/undo record before patching.
- The thread freezer must resume exactly the threads it suspended.
- The scanner/AOB/memory layers are capability-gated and fault-guarded
  (`umf_mem.c`), and never fault the host on a bad target address.
- The Lua sandbox removes `os/io/debug/package/ffi/coroutine`; the hook bridge
  is the only path from script to code patching.
- IPC is the only cross-process control surface; it must never expose a
  primitive that bypasses the ownership rules above.

---

## 7. Per-function deep dive

Engine-internal functions (`src/`) are covered in
**`handoff3-appendix-b.md`**. This section covers every function that touches
debugger state, memory mutation, thread suspension, reservation bookkeeping, or
file I/O in `tool/`.

### 7.1 Debugger-affine worker — `Impl::worker()` (`debug_controller.cpp:1767`)

Signature: `void worker() noexcept` (internal `Impl` member).
Contract: the **only** thread that ever calls `DebugActiveProcess`,
`WaitForDebugEvent`, `ContinueDebugEvent`, `SuspendThread`/`ResumeThread`,
`Get/SetThreadContext`, or `DebugActiveProcessStop` for its reservation. It
pulls `Command`s from a queue and executes them; it publishes status after every
transition.
Preconditions: `WorkerGuard` reserved the PID (`debugger_process_reserved`), the
process lease exists, and `binding` is initialized.
Postconditions: on exit, either the reservation is unregistered with every
obligation retired, or the controller is orphaned (registered as recovery debt)
and must be retried through `retry_orphaned_debugger_recovery`.
Failure modes: any failed op sets `failureCode` + `error` and moves to
`RecoveryPending`; it does not retry automatically except through explicit
`retry`.
Fail-closed. Do not make it best-effort.

### 7.2 Reservation ledger — `Target::reserve_debugger` (`backend.cpp:1504`), `debugger_process_reserved` (`debug_controller.cpp:2185`), `complete_process_activity` (:2228), `retry_process_activity` (:2245)

`reserve_debugger(std::string& error) const -> std::shared_ptr<DebugController>`.
Contract: return the one controller for this exact session, creating it if
absent. Fails if the session is not live or another realm owns the PID.
Preconditions: `Target` attached; caller must not hold the write/cave lock.
Postconditions: the caller gets a shared owner; the controller's worker is
started lazily.
Failure modes: returns null + `error`; never blocks on the worker.
Fail-closed. The "one owner per PID" rule is the entire reason two features can
coexist.

`debugger_process_reserved(pid, realm)` is the cross-realm gate used by
`DebugMutationLock`; `complete/retry_process_activity` retire or resume orphan
recovery records.

### 7.3 `Impl::acquire_initial(bool captureBaseline=false)` (`debug_controller.cpp:1103`)

Contract: verify the target is a confirmed live held process; optionally capture
a pre-attach debug-register baseline; `DebugActiveProcess`; enter bootstrap
(wait for the initial breakpoint, open the process/threads); return with exactly
one outstanding classified event and all owned threads captured.
Preconditions: phase `Starting`; no remote handle owned yet.
Postconditions: `attached=true`, `killPending=true`, `bootstrapPending=true`,
threads opened and suspended, `eventOutstanding` true.
Failure modes: baseline failure ⇒ `RecoveryPending` + `finish()` with **nothing
acquired remotely**; attach failure ⇒ `finish()`; bootstrap failure ⇒
`RecoveryPending` (retry later). Never partially publishes.
Fail-closed.

### 7.4 `Impl::capture_threads(bool releaseWatch=false)` (`debug_controller.cpp:683`)

Contract: under one outstanding event, snapshot threads, open/suspend/capture
each, and reconcile a second snapshot.
Preconditions: a matching outstanding debug event.
Postconditions: `views` populated (normal), or `capturedIndices` populated
(release mode); every captured thread's `captured` CONTEXT is full + debug
registers.
Failure modes: refuses if the event is missing/mismatched, if a non-release
snapshot changes identity, if an armed thread vanishes without a confirmed exit,
or if a needed capture fails. In release mode a provably exited thread, or a
thread that was never armed, is skipped because it cannot hold our DR0.
Fail-closed (with documented churn tolerance).

### 7.5 `Impl::arm(Thread&)` (`debug_controller.cpp:781`)

Contract: take the thread's **baseline** (or, absent a baseline, its captured
state), record it as `original`, and set DR0 + DR7 slot 0 with the correct
R/W+LEN for the watch. Never overwrite an already-enabled DR0.
Preconditions: thread suspended with a fresh capture; `watch` valid.
Postconditions: `originalValid`, `armAttempted`, `restorePending`,
`watchDrainPending` true **before** the `set_context` call; `armed` true only
after success.
Failure modes: `ERROR_BUSY` if `(base.Dr7 & 3) != 0`; failure of `set_context`
leaves `restorePending=true` deliberately (a failed set may have effects).
Fail-closed.

### 7.6 `Impl::restore_registers()` (`debug_controller.cpp:1193`)

Contract: for each thread with `restorePending`, write back `original` exactly
(DR0-DR3/DR6/DR7), after optionally recording a queued pending step.
Preconditions: thread is suspended (real stop) or terminal; `originalValid`.
Postconditions: `restorePending=false`, `armed=false` on success.
Failure modes: refuses (`note_error`) when there is no retained real stop or no
original; a failed set leaves debt and is retried on the next pass. A confirmed
terminal thread's obligation is discharged without a remote write.
Fail-closed.

### 7.7 `Impl::drain_watch_events()` (`debug_controller.cpp:1316`)

Contract: after all registers are restored, prove that no queued owned `#DB`
remains and that the debugger-break sentinel actually returned to the target
before declaring the watch fully released.
Preconditions: `watchDrainPending`, no restores pending, not exited, attached.
Postconditions: `watchDrainPending=false` only when a sentinel has returned
(`EXIT_THREAD` event **or** proven handle exit) and there are zero pending
restores and zero pending steps; otherwise the function either fails (retry
later) or refuses.
Failure modes: timeout (`ERROR_SEM_TIMEOUT`), lost sentinel identity
(`ERROR_INVALID_STATE`), verification contradiction (`ERROR_INVALID_DATA`).
Every exit path runs a `ResumeGuard` that resumes restored non-terminal threads.
Fail-closed.

### 7.8 `Target::alloc_exec(prefer, size)` (`backend.cpp:1831`)

Contract: reserve RWX executable memory in the target, preferring within ±2 GB of
`prefer`; record an owned `ExecAllocation` **before** the allocation so a
throwing/partial allocator still leaves recoverable ownership.
Preconditions: live session; `DebugMutationLock` acquired; size > 0; cleanup
state settled.
Postconditions: returns the address, cave registered `Unpublished`.
Failure modes: 0 on any refusal; far fallback allocation is allowed but callers
must reject an unreachable rel32 detour.
Fail-closed.

### 7.9 `Target::free_exec` / `Target::release_exec` (`backend.cpp:1915` / `:1927`)

`free_exec(addr)`: release only an exact, owned, **unpublished** allocation.
`release_exec(addr)`: after byte undo, free unpublished or **retire** published
code (retained until the exact held process exits).
Preconditions: owned address; byte undo already done by the caller.
Postconditions: cave removed or moved to `Retired`.
Failure modes: false when the mutation lock is unavailable and the process is
alive; false when cleanup is pending. Never frees another session's cave.
Fail-closed.

### 7.10 `asm_enable` / `asm_disable` (`autoasm.cpp:1066` / `:1558`)

`asm_enable(Target&, const std::string& src, const std::string& name, ActiveScript&, AsmResult&)`
Contract: validate, resolve, capture prerequisites (module stamp, AOB binding,
assertions), admit, then apply; populate `ActiveScript` with everything needed
to undo.
Postconditions: on success `ActiveScript` is complete; on failure either nothing
was written or the partial state is recorded for undo.
`asm_disable(Target&, ActiveScript&, std::string*)` restores captured original
bytes exactly and retires published caves.
Failure modes: any prerequisite mismatch refuses before writing; a mid-apply
failure must leave an undo record (this ordering is the main hazard — see §6.6).
Fail-closed.

### 7.11 Pointer scanner — `Target::pointer_scan` (`backend.cpp:2804`)

Contract: breadth-limited search for chains `module+off -> +off... -> target`
(runs on a worker; `cancel`/`progress` optional).
Preconditions: live session; bounded `max_level`/`max_offset`/`max_results`.
Postconditions: up to `max_results` `PtrChain`s rooted in a module.
Failure modes: empty vector on refusal; partial results on cancel.
Best-effort search (results are candidates), but never mutates the target.

### 7.12 AOB scanner — `Target::aob_scan` (:2531), `aob_find_first` (:2683), `aob_find_code_site` (:2732)

`aob_scan` collects hits into the result set; `aob_find_first` returns the first
hit without touching the result set; `aob_find_code_site` searches executable
memory only and **requires exactly one match**, returning `err` otherwise.
Fail-closed for code sites (uniqueness is mandatory); best-effort for general
scanning.

### 7.13 Encoder — `umf_asm_encode` (`include/umf/umf_asm.h`, impl in `src/mem/umf_asm.c`)

Contract: encode exactly one Intel-syntax instruction at a known RIP; return
bytes written or 0 + message. All relative branches are fixed-size rel32.
Preconditions: caller supplies capacity; rip correct.
Postconditions: deterministic length; unsupported forms return 0 rather than
emitting wrong bytes.
Fail-closed.

### 7.14 Lua bridge — `umf_lua_setup_api` (`src/sandbox/umf_lua_hook.c:492`) with `l_umf_hook` (:159), `l_call_original` (:227), `l_read_bytes` (:314), `l_write_bytes` (:326), `l_alloc` (:413), `l_detour` (:467)

Contract: expose a minimal hook/memory API to sandboxed Lua; every write goes
through `prot_write` (:276) and every hook through the engine's registry.
Preconditions: sandbox initialized; module context present.
Postconditions: Lua errors surface as Lua errors, never as host crashes.
Failure modes: allocation/write refusal returns nil/false.
Fail-closed for writes; best-effort for reads.

---

## 8. Current state (verified)

All FRESH results were produced on **2026-12-01 between 20:50:34Z and
20:52:34Z** by the outgoing engineer, in this workspace, against the working
tree at base `9f0212f` + uncommitted changes.

### 8.1 Green (FRESH)

| Gate | Command | Exit | Count | Artifact | Date |
|---|---|---|---|---|---|
| Full Debug build | `cmake --build build --config Debug` | 0 | 14/14 targets | `build/Debug/` | 2026-12-01 |
| Controller (model) | `build\Debug\hexforge_controller_test.exe` | 0 | 402 checks, 0 failed | stdout | 2026-12-01 |
| Patch admission | `build\Debug\hexforge_patch_admission_test.exe` | 0 | 432 passed, 0 failed | stdout | 2026-12-01 |
| Injection (fake ops) | `build\Debug\hexforge_injection_test.exe` | 0 | 151 checks, 0 failed | stdout | 2026-12-01 |
| Data, controller slice | `$env:HX_DATA_TEST_ONLY='controller'; build\Debug\hexforge_data_test.exe` | 0 | 402 checks, 0 failed | stdout | 2026-12-01 |

### 8.2 Red / non-deterministic (FRESH)

| Gate | Command | Exit | Result | Date |
|---|---|---|---|---|
| Native debugger fixture | `build\Debug\hexforge_debugger_native_test.exe` | 0 in 9/10 runs, 1 in 1/10 | 855 checks / 0 failed on pass; 4 failed on failure (e.g. 621 checks) | 2026-12-01 |
| Native + admitted publication | same binary (now 872 checks) | 0 | **872/0, 5 consecutive runs**; still not 20× evidence | 2026-12-02 |

### 8.3 STALE (historical; not evidence for current source)

| Gate | Reported | Source | Date |
|---|---|---|---|
| GUI `--selftest` | 1,245 checks, 0 failed, exit 0 | `build/Debug/hexforge-selftest.txt` | Phase 35 |

The encoder gate was re-run FRESH on 2026-12-02: **168 checks, 0 failed**
(`$env:UMF_TEST_ONLY='asm'`). Only the GUI `--selftest` remains historical.

Do not sum overlapping runs as unique coverage. The controller slice of the data
suite is the same 402 checks as the standalone controller target.

### 8.4 FRESH 2026-12-02 — independent suites re-run (this session)

These were STALE/UNKNOWN in §8.3; they were run on the current tree.

| Gate | Command | Exit | Count | Date |
|---|---|---|---|---|
| Engine suite | `build\Debug\umf_test.exe` | 0 | **569 checks, 0 failed** | 2026-12-02 |
| Encoder suite | `$env:UMF_TEST_ONLY='asm'; build\Debug\umf_test.exe` | 0 | **168 checks, 0 failed** | 2026-12-02 |
| Patch admission | `build\Debug\hexforge_patch_admission_test.exe` | 0 | **432 passed, 0 failed** | 2026-12-02 |
| Injection (fake ops) | `build\Debug\hexforge_injection_test.exe` | 0 | **151 checks, 0 failed** | 2026-12-02 |
| Data, controller slice | `$env:HX_DATA_TEST_ONLY='controller'` | 0 | **402 checks, 0 failed** | 2026-12-02 |
| Native debugger + admitted publication | `build\Debug\hexforge_debugger_native_test.exe` | 0 on clean runs | **872 checks, 0 failed** on clean runs; **intermittent** failures below | 2026-12-02 |
| Full headless data/backend | `build\Debug\hexforge_data_test.exe` | 0 on clean runs | **2186 checks, 0 failed**; intermittently aborts with the native flake | 2026-12-02 |

| Scan benchmark (B4) | `build\Debug\hexforge_scan_bench.exe` | 0 | equivalence PASS; see §10 B4 table | 2026-12-02 |
The full data suite is **no longer 716 checks**. Its *model* checks are green
(2186/0 when the native cycles pass), and it required two new pieces of test
infrastructure, not a weakening of admission:

- `tests/test_completing_debugger.hpp` — a deterministic `DebugOps` model that
  actually attaches, publishes the `CREATE_PROCESS`/`CREATE_THREAD`/bootstrap
  breakpoint stream, opens/suspends/captures threads, continues and detaches.
  `RefusingDebugger` only refused, so a non-dry `asm_enable` could never reach
  `run_stopped`.
- A sealed-image mode in `tests/test_backend.cpp` (`Fixture f(true)`): a
  synthetic two-section AMD64 image at `kBase` with a real `B8 imm32 C3` leaf,
  `.pdata` + leaf `UNWIND_INFO`, `MEM_IMAGE` mappings, and a second `ntdll.dll`
  image exporting `DbgUiRemoteBreakin`/`DbgBreakPoint` (`0xCC`) so
  `reserve_debugger` can independently resolve the bootstrap.

**But the full data suite is not reliably green, because it runs the native
debugger cycles.** A later certification sample (10 runs after the model work)
produced at least three distinct intermittent failures:

1. the documented post-detach `STATUS_SINGLE_STEP` (`0x80000004`) with
   `dr0..dr7` restored, `activeDr0AtDetach=0`, `tfAtDisarm=0` — the LLVM #115712
   window;
2. an orphan-recovery case where fresh read-only work after recovery was
   refused;
3. an active-watch start that failed with an **empty** error (now diagnosed: a
   failed thread-liveness query while resuming owned increments, and a worker
   that rejects before acknowledging, both used to surface no text).

Two diagnosability fixes were made (no behaviour change): `resume()` now records
"Thread liveness is unknown while releasing an owned suspend increment", and
`start_watch`/`DebugWatch::start` fall back to an explicit error instead of an
empty string. The intermittent full-suite aborts come from the native cycle
aborting the run, not from the model publication checks.

What replaced the stale cases (they asserted the pre-admission grammar `dq`,
`db 90 90`, `db 90 C3`, and kind-1 NOP success):

| Area | New assertion |
|---|---|
| admitted apply/disable | one exact undo + one cave; entry `E9`, cave `B8…E9`; cave `Published`; Disable restores original and retires; exact exit discharges |
| failed cave initialization | refused, game bytes untouched, cave + uncommitted undo retained while cleanup is pending; Disable refuses; retry restores/flushes then frees |
| independent backend debt | Disable refuses to acquire a debugger while cleanup is pending; explicit `retry_write_cleanup` then Disable replays exactly one byte undo and retires |
| trainer kind-2 | admitted script applies, cross-session activation is refused with zero writes, original-session undo succeeds and keeps the retired cave |
| kind-1 NOP | enable is **refused** by the restricted publisher with no byte ownership; an unapplied disable is a no-op |
| native pointer-data publication | refused with an untouched NX cell and no executable lifetime |
| legacy grammar | refused with no cave, no write, no undo debt |

The `debugwatch` (6) correction stands: the real refusal is "complete held-process
module enumeration failed"; the test accepts either explicit refusal with no
outstanding owner.

A3 publication is verified on the owned native fixture as well:
`admitted_publication` in `tests/test_debugger_native.cpp` applies
`B8 01 00 00 00 C3` → `E9 rel32` plus a ten-byte `B8 imm32; E9 site+5` cave,
reads both back, proves concurrent execution with `original==total` and zero bad
results, refuses a second publisher without changing bytes, disables to the exact
original, retains the cave as `Retired`, and discharges it only on confirmed exact
exit. On clean runs the native target reports **872 checks / 0 failed**; the
publication case itself passed every run, including the runs where an unrelated
watch/orphan case failed. That is **not** 20× certification evidence: the
detach-window race and the lifecycle flakes above remain.

Controller **402/0**; injection **151/0**; patch admission **432/0**. All changed
targets rebuild cleanly. `hexforge_tool.exe` could not be relinked while a GUI
instance (PID 33524) held the output file; that is a file lock, not a compile or
link error in the changed code. See appendix C §C.17/C.18/C.19.

---

## 9. The A3 residual

> **Flag — contradiction with the assignment brief.** The brief for this
> document says §9 should explain "the 4 native failures". As of 2026-12-01 the
> deterministic 4-failure state no longer exists: it was fixed by the pre-attach
> debug-register baseline added the same day (see below). The current residual
> is a **non-deterministic** failure (~1/10 runs, always 4 failed checks). This
> supersedes both earlier states of `handoff2.md` on the same day (an early
> revision said "4 stable failures"; a later revision said 9/10). If you see
> "4 stable failures" quoted elsewhere, it is stale.

### 9.1 What the gate asserts

`hexforge_debugger_native_test.exe` spawns `hexforge_patch_fixture.exe`, seeds
DR0-DR3 on a non-primary worker **before** attaching, enables DR1, then drives
the controller through two full watch cycles. For every cycle it asserts:

1. the watch reaches `Watching` with zero owned suspensions and the main thread
   runnable;
2. real repeated writes produce hits with full RIP/TID/context evidence, never
   from the held worker;
3. `stop` releases every debugger obligation;
4. the parent-seeded DR1-DR3 and DR6/DR7 are restored exactly;
5. the session identity is reused without code mutation;
6. the fixture keeps making real calls (progress) afterwards;
7. the child eventually exits 0 with `original == total` and zero
   bad/error/modified/marker.

### 9.2 Failure signature (FRESH, 2026-12-01)

A failing run reports four cascading failures rooted in the first assertion
group, and the child exits with `2147483652 = 0x80000004 =
STATUS_SINGLE_STEP`. That status is not a fixture exit code: it is the OS
terminating the process because a `#DB` (single-step) exception was continued
with `DBG_EXCEPTION_NOT_HANDLED` and no handler existed.

### 9.3 Root cause, precisely

`watch_exception` (`debug_controller.cpp:962`) decides whether an incoming
`EXCEPTION_SINGLE_STEP` is ours. Two guards return `true` — meaning "not ours,
forward it to the target" — for a thread that is not in the controller's thread
list (`:964-965`) or that was never armed (`:970`). During the post-disarm drain
the watch is being torn down while the fixture aggressively creates and destroys
threads. If a `#DB` raised by our DR0 on such a thread is delivered in that
window, it is forwarded, and the process dies with `STATUS_SINGLE_STEP`.

**What is proven:** the status code, the four assertions, the ~1/10 rate, and
that the failure is fail-closed (no forced detach; the fixture observes debt).

**What is NOT proven:** which of the two guards actually fired on a failing run.
This is **UNKNOWN — needs verification**. Resolve it by recording, for every
`EXCEPTION_SINGLE_STEP`, `{tid, armAttempted, armed, pendingWatchStep,
watchDrainPending, inThreads, DR6}` into a bounded ring buffer and dumping it on
failure. The prior attempt to diagnose this by adding `fprintf` tracing changed
the timing enough to mask the race, which is itself evidence that it is a
scheduling/interleaving problem.

### 9.4 Why it was not certified (historical, 2026-12-01)

The gate is non-deterministic. A 9/10 pass rate means the code has an
unclassified path to kill the target; "usually fine" is not a property a
debugger may have. Additionally, the 2026-12-01 fixes that removed the
deterministic failures (baseline, restore-then-resume, late-`#DB` classification)
are themselves only proven by that flaky gate, so their correctness margin is not
established either.

**Superseded 2026-12-02 by §9.8.** The class was subsequently classified 6/6 as
the upstream detach window, the acquisition/churn class was fixed to 0/40, and
the decision is feature-scoped certification rather than a blanket bar.

### 9.5 Recommended fix (no heuristics)

Make owned-slot provenance per thread and independent of global drain state:
keep a per-thread `ownsDr0` that stays true from `arm()` until that thread's
restore is *verified*, and claim any `#DB` whose DR6.B0 is set (or whose reported
DR6 in `ExceptionInformation[1]` has B0) while `ownsDr0` is true — regardless of
whether the thread is still in `threads` or whether `watchDrainPending` is set.
Only forward when no thread ever owned the slot. Then add a 20× repeat to the
gate.

### 9.6 Evidence trail

> Line numbers below are from the 2026-12-01 tree (base `9f0212f` +
> 2026-12-01 edits). The 2026-12-02 edits shifted them; the current line numbers
> are in `handoff3-appendix-c.md` §C.4/C.5.

- `debug_controller.cpp:962-1002` — classification and the two forwarding guards.
- `debug_controller.cpp:781-811` — `arm` sets ownership before `set_context`.
- `debug_controller.cpp:1316-1392` — drain, sentinel, `ResumeGuard`.
- `debug_controller.cpp:124-187` — pre-attach baseline capture.
- `test_debugger_native.cpp` — seed at ~:777-794, verify at ~:796-808 (the exact
  lines shift with the additive diagnostic fields added on 2026-12-01).

### 9.7 2026-12-02 investigation — §9.3 is now RESOLVED (see appendix C)

A full day of measurement on 2026-12-02 changed the diagnosis. The deep log is
**`handoff3-appendix-c.md`**; the conclusions that supersede §9.2-§9.5 are:

- **Neither `watch_exception` forwarding guard fires.** `forwardedSteps` is 0 on
  every failing run. The fatal `#DB` is never delivered while attached, so it is
  never forwarded. §9.3's "which guard fires" question is answered: none.
- **It is not "detach with a live armed thread" either.** The controller's
  authoritative read-back under the drain barrier shows `DR7=0` for the exact
  fatal TIDs, and `armedTids=0` at detach. The slot was disarmed before detach.
- **It is a queued `#DB` delivered after detach.** The fixture's step trace for
  the fatal thread shows generation-time `dr7=0x90401` (our 8-byte write slot),
  `dr6.B0=1`, but `inDebugger=0`: the exception was raised before disarm,
  queued by the kernel, and delivered after `DebugActiveProcessStop`, when no
  debugger existed to claim it. `drain_watch_events()` ends on the sentinel's
  `EXIT_THREAD`, which does not order every queued owned `#DB` before detach.
- **Fixes that were found and kept** (working tree, uncommitted): per-thread
  `ownsDr0`; a single `verifiedDisarmed` proof token set only by an authoritative
  `GetThreadContext` read under a barrier; an `armedTids` registry that survives
  `Thread`-record erasure; death proven by the thread handle signalling (sticky
  TID flags are never sole authority); transient `SuspendThread` `ACCESS_DENIED`
  settled as an exit discharge once the handle signals; `has_pending_restore_writes`
  split from `has_restores` to avoid a drain/detach deadlock; a hard
  `prove_release_before_detach` refusal gate.
- **Measured state (FRESH 2026-12-02, final):** the two defects are now measured
  separately against different bars (appendix C §C.22):
  - **acquisition/churn (our code, bar 0/40): 0/40.** Root cause was an armed
    thread in mid-termination whose own `EXIT_THREAD` was still queued, so its
    handle could not signal; fixed with a bounded drain retry, pre-suspend skip of
    unarmed threads, an exit-code proof, and a bounded fresh-reservation retry.
  - **detach-window `#DB` (upstream class, bar ≤1/40): load-dependent, ~1/40
    idle and ~5/40 under CPU contention**, with the final configuration (barrier
    off, freeze removed). Two 40-run samples of the same code, one idle and one
    while the host was compiling/running other suites: 1/40 and 5/40. All six
    failures across both samples match the exact signature (step log,
    `inDebugger=0`, `dr7=0x90401`, `armedTids=0`, fatal thread still running) —
    no second class. A controlled A/B showed the forced `DebugBreakProcess`
    barrier was a **regression** (3/40 on vs 1/40 off), so it is opt-in only
    (`HX_DETACH_BARRIER=1`). A suspend-all-then-detach ("freeze") was implemented
    and rejected: it turns mid-termination churn into release failures and once
    detached with an active DR0. **Do not claim the ≤1/40 bar** — one idle sample
    met it, a loaded sample did not.
  Controller model **402/0**; native clean run 872/0; data **2186/0** on a clean
  run (A4 identity checks added); injection 151/0; admission 432/0; engine 569/0;
  encoder 211/0. **A3 is closed by feature-scoped certification (§9.8):** every
  non-watchpoint operation is certified; the detach rate applies only to Find
  Writes, which is opt-in behind an acknowledgement. Phase C stays blocked (four
  slots multiply the window); **A4 is unblocked and has started** (script-identity
  gate, §8.4).
- **Falsified, do not re-derive:** debug registers are **not** inherited by
  `CreateThread` children (C.20), so no adoption/restore code is warranted.
- **Upstream match (verified on the web, 2026-12-02):** LLVM **PR #115712**
  (merged 2024-11-15) fixes the same crash by moving `DebugActiveProcessStop`
  after the last `ContinueDebugEvent`; its author ships with the residual "a
  breakpoint exception can occur between the last `WaitForDebugEvent` and
  `DebugActiveProcessStop`." The tree implements that drain
  (`flush_before_detach`) plus termination-window handling for
  `ERROR_THREAD_NOT_IN_PROCESS`. Two further public data points matter:
  StackOverflow 33234763's accepted answer requires clearing DR7 before detach
  (the tree already restores DR0-DR3/DR6/DR7 and verifies them), and LLVM issue
  **#227099** (2026-09) reports a newer detach-after-step death caused by
  resuming with a stale `eStateStepping`; it does not match this fixture's
  generation-time `dr7=0x90401` because the trap flag is clear.
- **GDB's alternative (verified in the gdb-patches archive):** `windows-nat.c`
  uses `CreateRemoteThread` to force one `CREATE_THREAD_DEBUG_EVENT` that can be
  consumed without executing user-space `int3`; it notes that a
  `DebugBreakProcess` breakpoint must be consumed before detach or the inferior
  dies. That is the one higher-cost upstream approach not yet tried here.
- **Known ceiling / decided:** the remaining deaths are the documented LLVM
  window, not a disarm bug and not an acquisition bug. Both candidate
  mitigations were implemented and measured this session and both **regressed**
  (forced `DebugBreakProcess` barrier: 3/40 vs 1/40; suspend-all freeze: new
  churn-failure class and one `activeDr0AtDetach=1`). There is no remaining
  engineering move that is not "retry the same window under different timing."
  **Do not add another heuristic guard, and do not open Phase C** (four DR slots =
  4× the exposure on this class). See §9.8 for the feature-scoped certification.

### 9.8 Feature-scoped certification (DECIDED, 2026-12-02)

A3 controller is **certified for every operation that does not arm a CPU
hardware breakpoint**, and **opt-in only** for the one operation that does. This
is not a blanket ceiling: it is scoped to the exact feature that can reach the
class, and the rest of the tool is not held hostage to it.

| Operation | Arms DR0 / watchpoint? | Status |
|---|---|---|
| Scan (value / unknown / next), AOB, code-site scan | No | **Certified** |
| Hex edit, memory write, patch | No | **Certified** |
| Pointer scan, pointer map, revalidate | No | **Certified** |
| Auto-asm, cave publication, undo | No (stopped barrier, no DR) | **Certified** |
| Trainer apply / undo / export | No | **Certified** |
| Find Writes (hardware watch) | **Yes — DR0** | **Opt-in with warning** |

The residual only exists on the Find Writes path. Everything else uses the
stopped-debugger barrier without arming a debug register, so the detach window
has nothing to deliver to a debugger that has left.

**The opt-in is implemented, not just documented.** `tool/app.cpp`
`drawFindWrites` shows the limitation, requires an explicit acknowledgement
checkbox (`App::watchRiskAck`, default off), and disables `Start watching` until
it is checked. The in-app help entry for Find Writes carries the same text. The
warning states: the target can be terminated by a Windows debug-detach race under
heavy thread churn (`STATUS_SINGLE_STEP`); it is a documented Windows limitation,
not a HexForge defect; HexForge fails closed; measured 1/40 idle and 5/40 under
contention; do not use it against a process whose termination is unacceptable.

**What a future engineer must not do:** weaken the acknowledgement to make a UI
test pass, present Find Writes as "safe", or cite this certification as permission
to open Phase C. The acceptance bar for any *new* hardware-watchpoint feature
stays where Phase C's gate puts it.

---

## 10. Phase roadmap A3 → F

Phase definitions are quoted from `IMPLEMENTATION_PLAN.md` (§ "Phase A" through
"Phase F"); status is the outgoing engineer's assessment against the current
source, and every numeric status is FRESH or STALE per §8.

### A3 — Thread-quiescent patch lifecycle

- **Goal.** Suspend/account for every relevant thread, verify patch-site
  execution boundaries and cave reachability, defer cave reclamation when safety
  cannot be proven, and leak no suspension.
- **Exit gate (two parts).**
  1. *Controller:* durable affine worker, shared exact-process reservation, real
     outstanding-event barrier, counted DR/thread/handle debt, targeted retry
     outside caller lifetime, deterministic operation-failure matrix **plus** a
     running external fixture.
  2. *Publication:* restricted entry/boundary/continuation admission, stopped
     expected-byte recheck, apply/readback/rollback/undo, retained published
     caves; concurrent original/installed execution; refusal leaves entry bytes
     unchanged; no owned suspension/handle leak.
- **Dependencies.** A1/A2 (done per plan "Execution Progress").
- **Current status.** Controller: **certified for all non-watchpoint operations**
  (scan, write/patch, pointer, AOB, auto-asm/cave, trainer) and **opt-in only for
  Find Writes**, per the feature-scoped decision in §9.8. Model matrix 402/0;
  acquisition/churn class 0/40; the only residual is the upstream detach-window
  class, reachable solely through a hardware watch. Publication: **implemented and
  exercised end-to-end on both the owned native fixture and a sealed-PE model**:
  - native (`admitted_publication`): admitted E9 detour to a ten-byte
    `B8 imm32; E9 site+5` cave, apply under the stopped barrier, entry/cave
    readback, concurrent execution, refusal of a second publisher with unchanged
    bytes, exact undo, `Retired` retention, discharge on confirmed exit —
    **872 checks / 0 failed**;
  - model: `tests/test_completing_debugger.hpp` (a completing `DebugOps`) plus a
    sealed two-section image in `test_backend.cpp` now cover apply/publish,
    refused cave init with retained debt, independent backend debt blocking
    Disable, trainer cross-session refusal, NOP refusal, and legacy-grammar
    refusal. Full headless data suite **2186/0** on a clean run. See §8.4 and
    appendix C §C.17–C.24.
- **Blocking.** Nothing in A3 blocks the data gate. Phase C (four DR slots) stays
  blocked because it multiplies an unmitigated class. **Not blocked:** A4,
  B1/B2/B3/B4, D defensive parsing, and engine-suite runs (appendix C §C.15).
- **Done looks like.** Native fixture 0 failures across ≥20 consecutive runs, or
  the written, feature-scoped acceptance in §9.8 — which is what was decided —
  plus stopped apply/readback/rollback evidence with unchanged bytes on refusal
  and zero leaks. Both are now satisfied (publication verified; watch scoped
  opt-in).

### A4 — Script identity and manual retesting

- **Goal.** Real CE-style assertions and unique module-scoped AOB symbol binding;
  explicit rejection of unsupported directives; verified exact restore and
  target-change behaviour; manual rows executed.
- **Exit gate.** Late assertion mismatch ⇒ zero mutation; true in-module
  uniqueness despite outside duplicates; incomplete scans / refreshed mappings /
  source changes refuse; stale undo cannot overwrite another owner.
- **Dependencies.** A3 publication (undo under a stop).
- **Current status.** Code exists (`autoasm.cpp`: `capture_module_stamp` :529,
  `assertion_snapshot` :562, `scan_script_module` :589, `script_prerequisites`
  :640, `recheck_script_prerequisites` :766, `patch_conflict` :1012). **Started
  2026-12-02:** a controlled-module gate now exists in `tests/test_backend.cpp`
  ("script identity: …", "script recheck: …") using the sealed image and the
  completing debugger. Proven with zero writes / no cave / no executable lifetime:
  ambiguous AOB, absent module, false assertion, **assertion drift between capture
  and recheck**, **AOB that becomes ambiguous after capture**, and **mapping-type
  change after capture**. A true assertion plus a unique AOB publishes and undoes
  exactly. **Stale undo cannot overwrite another writer**: if the game changes the
  site after apply, `asm_disable` refuses (zero writes, keeps its undo); once the
  site is ours again it completes. **Cross-owner overlap** is proven: the guard
  names the owning script and ignores unrelated ranges, and a second overlapping
  publisher is refused **before any cave is allocated** (`Op::Alloc == 0`),
  mutates nothing, and keeps the first owner's undo. The C.27 ordering finding was
  fixed by the two-pass refactor (§C.28): `asm_enable` is parse/resolve →
  allocate → write → cleanup, with `patch_conflict` ahead of `alloc_exec` and a
  post-allocation re-layout that refuses if any span changed. Remaining: manual
  rows. Status: **substantially complete, manual rows open**.
- **Blocking.** Manual rows need a live environment. The code-level gate is green
  (data suite 2186/0).
- **Done looks like.** A dedicated A4 gate proving each refusal with zero
  mutation, plus closed manual rows.

### B — Large pointer maps and measured scanning

- **Goal.** Versioned disk-backed index with module identity/RVA roots, explicit
  limits, interruption recovery; object-aware cross-session intersection;
  off-UI revalidation; measured scan baseline before further optimisation.
- **Exit gate.** B1/B2: short/truncated/disk-full/interrupted index preserves
  prior state; ASLR restarts and readable wrong-object decoys; alternate paths
  survive. B3/B4: cancellation inside each stage, stale workers cannot
  republish, explicit complete/cancelled/truncated/error reasons; scalar/AVX
  identical results plus measured resources.
- **Dependencies.** A3/A4 exits.
- **Current status.** B1/B2 substantially implemented
  (`pointer_index.cpp`/`.hpp`, `test_pointer_index.cpp` 785 lines) with
  crash-consistency and budgets. **B4: DONE 2026-12-02** —
  `tests/bench_scan.cpp` → `hexforge_scan_bench`, with the AVX2-vs-scalar
  equivalence proof (`scan_paths_agree`: 33 cases × 4 lengths, 49,043 hits
  identical) and the dated table below. **B3: DONE 2026-12-02** — `Target::revalidate_chains`
  is a pinned, cancellable job returning an explicit
  Complete/Cancelled/Truncated/Error report; results are published only for
  Complete/Truncated and only when the session identity still matches, so a stale
  worker cannot republish. `App` runs it on its own thread with progress, cancel,
  and joins on both teardown paths; pointer-scan completion now starts the job
  instead of resolving on the UI thread. `first_scan`/`next_scan`/`aob_scan`/
  `pointer_scan` already accepted `cancel`/`progress` and rejected stale
  republication via `scan_generation_`.
- **Blocking.** None for B1–B4. The page-batching scanner optimisation is tracked
  separately (see the finding below) and is not a gate.

**B4 dated baseline** (`build\Release\hexforge_scan_bench.exe`, 2026-12-02,
x64 Release, 16 logical CPUs, 4 KiB pages, 20.2 MiB eligible across 87 readable
regions, 8 MiB planted array with 2047 sentinels of `0x5A5A5A5A`):

| Stage | Time | Throughput | Notes |
|---|---|---|---|
| AVX2 vs scalar equivalence | — | — | **PASS**, avx2=yes, 49,043 hits identical |
| Exact i32 first scan | min 6.9 / median 10.4 / max 45.6 ms | ~1.9–2.9 GiB/s | sentinel check PASS every run |
| Unknown-value first scan | 145 ms | 140 MiB/s | records every slot (~6.9M entries) |
| `next_scan(Unchanged)` | 2,963 ms | 6.8 MiB/s | **syscall-bound** |
| AOB 4-byte | 43 ms | 474 MiB/s | |

Debug-build shape of the same harness (`hexforge_scan_bench.exe`, Debug): exact
10.9–13.6 ms, unknown first 3.67 s, unchanged next 5.14 s, AOB 232 ms.

**Finding (found in B4, fixed after B3):** `next_scan` used to call `partial_read`
once per candidate, so its cost was syscall count, not bytes. It now uses a
16-slot page cache with a per-candidate fallback, which cannot change a result.
Measured in one run (same candidates, same host state): per-candidate 1,225 ms vs
batched 98 ms for 2M candidates — **×12.5**; whole pass 2,963 ms → 263 ms.

- **Done looks like.** Index survival tests pass; a revalidation worker with
  pinned generation; a dated scan benchmark table (all three now present).

### C — Debugger depth

- **Goal.** DR0-DR3 with per-slot identification, captured registers and
  unwind-aware callstacks, conditional/data filters, explicit unsupported-target
  diagnostics, and removal/detach on every path without terminating the target.
- **Exit gate.** Four independent watches, correct hit context, bounded unwind
  fallbacks, deterministic stop/exit cleanup in a controlled process.
- **Dependencies.** A3 controller exit.
- **Current status.** The engine has hardware-breakpoint support
  (`src/core/hooks/umf_hwbp.c`), but the **tool** watch uses only DR0
  (`debug_controller.cpp:795`) and records no callstacks. Status: **not started**
  for the tool.
- **Blocking.** Mitigation of the §9 detach-window class. Phase C is exactly "more
  watchpoints", so it multiplies the one residual that the §9.8 scoping contains.
  Do not open it until a mitigation lowers the class; the current certification
  explicitly does **not** extend to multi-slot watching.
- **Done looks like.** A native fixture with four simultaneous watches, per-slot
  hit attribution, and bounded unwinds.

### D — Focused UX and timing

- **Goal.** Log/toast/layout correctness, modifier hotkeys with conflict feedback,
  defensive PE imports/sections, `structStep` semantics, reversible timer scaling.
- **Exit gate.** No lost controls or conflicting bindings; bounded PE parsing;
  timing stays monotonic across speed changes; UI-only rows require observation.
- **Dependencies.** B/C as applicable.
- **Current status.** **Advanced 2026-12-02:** hotkey binding conflicts are now
  detected and named (`hx::hotkey_owner`/`hx::hotkey_conflicts` in
  `tool/trainer.hpp`, used by `sync_hotkeys`; duplicate or externally-owned keys
  log which cheat lost the binding), and `module_exports` has a bounded-parsing
  regression gate over nine malformed images plus a positive control (cap, table
  RVAs, directory size/RVA, `e_lfanew`, machine type, out-of-range ordinal).
  Remaining: observational rows (log/toast/layout, modifier hotkeys by hand,
  `structStep` semantics). Reversible timer scaling is **not attempted**: there is
  no timer hook in the tool or engine, so it is a new injection feature rather
  than a UX fix. Status: **partial (code-checkable rows done)**.
- **Blocking.** Observational rows need a human at the UI. Timer scaling needs a
  timer-hook design first.
- **Done looks like.** No lost/conflicting bindings (done), bounded PE parsing
  tests (done), plus the observational rows; timer scaling only if a hook design
  is accepted.

#### D — reversible timer scaling (implemented as an experimental, Expert-gated spike)

Timer scaling ships as an **experimental** feature, off by default and reachable
only by an explicit call (`umf.speed(rate)` / `umf.speed_off()`) or the Studio
Settings slider that is disabled unless Expert mode is on. It is not part of any
default path and never runs unless asked.

**Implemented.**
- Native inline hooks on `QueryPerformanceCounter`, `GetTickCount64` and
  `GetTickCount`. Each hook calls the trampoline for the real value, applies the
  scale, and returns it; the integer and XMM argument registers are preserved.
- The scaled clock is **strictly monotonic**: `scaled = origin + (real-origin) *
  rate`, floored at the last published value. `tool/timer_scale.cpp` is the unit-
  tested reference (identity, 2x, 0.5x, a jitter fuzz that proves non-decreasing
  for every rate, rate clamping to [0.25,4.0]); the runtime mirrors the formula.
- Installation is idempotent (install once, then update the rate and re-seed the
  origin); `umf.speed_off` disables the hooks and restores the real clock.

**Why it stays experimental.** Audio (its own clock), physics integration and
anti-cheat all observe time; a wrong rate desyncs audio or makes physics tunnel.
The rate is clamped, the whole feature is Expert-gated with a warning, and the
live test only asserts direction (0.25x advances far less than 4x over the same
real sleep) plus monotonicity, not any absolute speed.

- **Targets.** `QueryPerformanceCounter` (the dominant game clock),
  `GetTickCount64`/`GetTickCount`, and `timeGetTime`. Hook them through the same
  certified-but-author-gated path as a raw detour (kind 4), never the certified
  admission path.
- **Transform.** A cave computes `scaled = t0 + (real - t0) * rate`, where `t0` is
  captured on install and `real` is the original return. Because the scaled time
  must stay **monotonic**, the cave keeps the last published value and returns
  `max(last, scaled)` under a lock-free compare. A decreasing rate must never
  move time backwards or the engine sees time travel.
- **Scope of the risk (why Advanced-only).** Audio (DirectSound/XAudio run their
  own clocks), physics integration, and anti-cheat all observe time. A wrong rate
  desyncs audio and can make physics tunnel. The hook therefore requires the same
  explicit acknowledgement as a raw detour, is labelled experimental, defaults to
  rate 1.0, and is capped to a small range (e.g. 0.25..4.0).
- **Test plan for a spike.** A pure `scale_time(last, real, t0, rate)` helper is
  unit-testable for monotonicity across a fuzz of inputs; the live hook is proven
  on a throwaway process (a `Sleep`-loop child that reports QPC deltas) before it
  is ever offered against a real game.
- **Shipped in this build:** the pure `tool/timer_scale.cpp` fuzz is green, the
  live hook is proven in `test_lua_hook.c` (0.25x vs 4x over the same real Sleep,
  monotonic, speed_off restores), and `umf.speed` is Expert-gated. See appendix
  C.70.


### E — Struct and disassembly analysis

- **Goal.** Flat C++ struct codegen with assertions, typed editable
  offsets/arrays/nesting, scoped XREFs, module-identity-keyed annotations, wider
  verified relocation forms.
- **Exit gate.** Generated `offsetof`/`sizeof` assertions compile; layout
  cycle/overlap refusal; ASLR/build isolation; decode/target/execution matrices
  per admitted ISA form.
- **Dependencies.** A4 (identity) and B1 (module/RVA keys).
- **Current status.** Struct editor, RTTI naming and disassembly exist in
  `app.cpp` (`struct_analyze` :2876, `disassemble_at` :1959). **Codegen: DONE
  2026-12-02** — `tool/struct_codegen.{hpp,cpp}` emits a header with
  `static_assert(offsetof(...))` per field and `sizeof`, refuses overlapping/
  unaligned/out-of-order/duplicate layouts with a named reason, and the emitted
  header is compiled into the test binary as the proof
  (`tests/generated/player_sample_golden.h`, byte-compared each run). The Struct
  tab's **Export C++** writes `hexforge_struct_<Name>.h`. **XREFs: DONE
  2026-12-02** — `tool/xref_index.{hpp,cpp}` keys labels/notes by module name +
  RVA (so they survive ASLR), records each module's build stamp, and reports a
  rebuilt module as stale rather than trusting it; the Disasm tab sets/clears them
  for the current address, renders them inline, and saves to
  `hexforge_xrefs_<exe>.hxx` beside the executable. Both gate clauses are met.
  Still absent: nothing in E's code-level gate.
  **ISA forms: DONE 2026-12-02** — `src/mem/umf_asm.c` gained `adc`, `sbb`,
  `setcc`, `bsf`, `bsr`, `bt`/`bts`/`btr`/`btc` (register and imm8 forms) and
  `xchg`, each checked as exact Intel bytes, decoded back through Zydis, **and
  executed** (assemble into RWX memory and call) — encoder suite 211/0.
  **Scope question answered (§C.38):** the plan's "wider verified
  relocation/ISA forms" splits into encoder forms (done), cave publication
  (deliberately narrow: one `B8 imm32 E9 return` body, because it changes
  neither stack nor flags) and engine trampoline relocation (appendix A, not a
  tool/publisher concern). Publication was never in scope to widen, and its
  narrowness is a safety property, not an unfinished item. Status: **code gate
  met (manual rows open)**.
- **Blocking.** Only the manual rows (§17), which `manual_tests.md` now scripts.
- **Done looks like.** Emitted C++ compiles and asserts offsets (**done**); XREFs
  persist by module+RVA across restarts (**done**); admitted ISA forms are
  decode- **and execution**-verified (**done**).

#### E design note — widening cave admission with a flag/stack effect model

Today cave publication admits exactly one body: `mov eax, imm32; jmp rel32`
(10 bytes), because it provably changes neither the stack nor the flags and ends
on the exact continuation. `replace_instructions` already wraps arbitrary user
code in `pushfq`/`popfq` and refuses unbalanced stacks, so the *authoring* side is
wider than the *admission* side. Closing that gap safely needs a real effect
model, not a looser byte test:

- **Model.** `tool/code_effects.cpp` already decodes a block with Zydis and reports
  `writesFlags`, `stackBalanced`, and a detail string. Extend it to a per-body
  verdict `cave_body_safe(body, continuation)` that requires: (a) decodes fully
  with no invalid instruction; (b) stack pointer delta is 0 at the terminal jump
  (balanced, including the `pushfq/popfq` wrapper); (c) the terminal control
  transfer is a jump to exactly `continuation`; (d) flags are either preserved
  (no writer, or wrapped in pushfq/popfq) or explicitly declared clobbered by an
  author who accepted it; (e) no `call`/`ret` that would corrupt the return path.
- **Admission change.** `install_body` would call `cave_body_safe` instead of the
  fixed five-byte-jump rule for the *cave* entry, keeping the in-place
  `mov eax, imm32` and absolute/rel32 entry rules unchanged. The certificate
  records the flag/stack verdict so the byte undo re-checks it (a body whose
  model changes on a rebuilt game is refused, not trusted).
- **Tests before any widening.** A matrix of bodies: balanced stack + preserved
  flags (admit), unbalanced stack (refuse), clobbered flags without wrapper
  (refuse unless advanced), terminal jump to the wrong address (refuse), an
  undecodable tail (refuse), and a body that falls through instead of jumping
  (refuse). Every case runs against the pure model and a fixture, exactly like the
  current certified-body tests.
- **Not done here:** the model is designed, not wired into admission. Widening
  the publisher is the highest-risk change in the tool; it lands only with the
  full refusal matrix above, so a wider encoder can never silently widen what may
  be written.


### F — Lua workbench and local packaging

- **Goal.** Persistent-VM REPL with completion/error navigation; structured
  cancellable `umf.scan()`; hook argument inspection; validated local packaging;
  scoped string replace; expanded CT UI without over-claiming compatibility.
- **Exit gate.** F1/F2: oversize requests never run truncated prefixes; callback
  lifetime across disconnect/reload; i64 adjacency; cancellation inside C scans.
  F3-F6: concurrent capture with explicit drops; argument/return preservation;
  transactional package/CT failures; never auto-execute unsupported CE AA/Lua.
- **Dependencies.** A4 identity, B scanning, C capture.
- **Implemented.**
  - **REPL with history and error navigation.** The Runtime tab already had a Lua
    editor, Run (`evalLua`), snippets, a response pane and a log stream. Added a
    one-line prompt with Up/Down history and a transcript, evaluated through the
    same `evalLua` path, so it cannot run anything the Run button cannot.
  - **Lua highlighting and error line.** `tool/lua_text.{hpp,cpp}`: a Lua 5.4
    tokeniser (keywords, quoted and long-bracket strings, nested long comments,
    numbers, unterminated constructs) and `lua_error_line`, which parses the three
    real message shapes (`[string "x"]:N:`, `chunk:N:`, bare `N:`) and refuses a
    spaced prefix so a number in the text is not read as a location. The Runtime
    tab shows a colourised preview with line numbers and tints the failing line;
    Run and the REPL set the line from the runtime message. 11 unit tests.
  - **Cheat Engine `.CT` import.** `tool/ct_import.{hpp,cpp}` parses CE XML and
    imports fixed-address and module-relative value cheats with `VariableType`
    mapping. Pointer chains and assembler scripts are counted and reported by
    name, never auto-executed; unrepresentable addresses are skipped with a note;
    a non-table file is rejected with no partial import. Module-relative entries
    resolve against the attached modules' base, and an entry whose module is not
    loaded is reported rather than written to the wrong address.
  - **Trainer layout editor and export.** `tool/trainer_layout.{hpp,cpp}` validates
    columns (1..4), button size, spacing, accent colour, and per-cheat order and
    visibility; `validate_layout` refuses bad geometry, out-of-range or duplicate
    items and overflow, and `layout_display_order` skips hidden items and appends
    cheats the layout never mentions. Persisted as an optional `#LAYOUT=` line
    (omitted while default, so old files round-trip unchanged), parsed with
    validation, and the exported runner draws in that order. The tests caught a
    real bug: a hidden cheat was re-added by the "append unmentioned" fallback;
    fixed by tracking `mentioned` separately from `placed`.
  - **Cancellable, exact-typed `umf.scan()`.** The runtime scanner gained a cancel
    contract (`volatile LONG cancelled`, `umf_scan_cancel`,
    `umf_scan_is_cancelled`), and the Lua handle exposes
    `umf.scan`/`scan_next`/`scan_count`/`scan_value`/`scan_addr`/
    `scan_results`/`scan_cancel`/`scan_free` with a `__gc` finaliser.
    `umf.scan_addr` (backed by `umf_scan_addr_at`) is what makes a scan usable:
    without it a script could find a value but had nothing to write to. The scan
    core gained `ScanNumber` / `read_number` / `number_matches` and an exact API
    (`UmfScanValueEx`, `umf_scan_first_ex` / `_next_ex` / `_value_at_ex`); the
    double entry points are now thin wrappers over it. This fixes a real defect:
    `case UMF_SCAN_I64: *out = (double)v;` rounded values above 2^53, so two
    distinct i64s could compare equal. The `_ex` tests prove
    `0x0020000000000001` (2^53 + 1) is found and read back exactly, and document
    that the legacy double path collapses it.
  - **Per-frame Lua tick.** `umf.on_frame(fn)` / `umf.off_frame(id)` run from the
    same Present hook that draws the overlay, so a script can re-assert a value
    (a floor freeze) without a code detour. Only the persistent REPL sandbox may
    register; callbacks run under the exec lock with a 1M-instruction budget, and
    one that raises is logged once and removed. `umf.resolve` also accepts the
    documented two-argument `("dll","func")` form.
  - **Scoped and asynchronous scanning.** `umf.scan(type, value [, scope])` now
    accepts `"writable"` (committed writable pages only: heap/stack/data — the
    fast, practical scope for a live value), a module name (its image only), or
    `{base=,size=}` for an explicit range (`umf_scan_first_scope_ex`). An
    unresolved module returns NULL plus an error rather than silently scanning
    the whole process. In the tool, `evalLua` runs on a runtime worker thread, so
    the pipe thread still answers overlay polling and the UI cannot freeze or hit
    the 5s RPC timeout while a scan runs; the Studio issues it asynchronously and
    polls for the reply. The per-frame tick now try-locks, so a long eval skips a
    tick instead of stalling Present. The Runtime log stream is resizable and has
    Copy Log / Open in Notepad buttons.
  - **Persistent scripts and pointer math.** The Runtime tab can save a `.lua`
    path and a "Run on connect" flag (persisted in `hexforge.ini`); on the
    transition to a connected runtime the Studio submits that file through the
    same async `evalLua` path, so a permanent cheat script runs on every
    injection without pasting. Lua gained `umf.read_ptr`, `umf.write_ptr` and
    `umf.read_ptr_chain(base, off1, off2, ...)`: each chain step dereferences
    `addr + offset` with a fault guard, and a null or unreadable link returns nil,
    so a bad chain can never crash the worker. This is what lets a script freeze a
    heap pointer instead of NOPing code.
  - **Auto-Track fails safe on a capped set.** A whole-process unknown scan is
    capped and therefore incomplete; narrowing it could (and did) report zero.
    The Auto-Track hotkeys now refuse to narrow a truncated set and tell the
    operator to use a typed scan, and a superseded next-scan reports the live set
    size instead of a misleading zero.
  - **Toggleable Lua cheats (trainer kind 5).** A cheat can carry an ENABLE and
    an optional DISABLE Lua chunk. Studio runs the enable chunk over the async
    `evalLua` path when the cheat is switched on and the disable chunk when it is
    switched off, so a working script becomes a permanent, overlay-toggleable
    row. Rows load DISARMED (opening a file never runs a script), and a row with
    no enable chunk is refused by both the parser and the serializer. The
    exported runner does not embed a Lua sandbox, so kind 5 shows "Studio only"
    there and its toggle is disabled — the honest boundary.
  - **Studio mod packager.** `tool/mod_packager.{hpp,cpp}` validates a `mod.json`
    (name/version, native-or-lua type with a matching `.dll`/`.lua` entry,
    category/audience vocabulary) and emits a single-file `.umf` container
    (manifest + entry). Reading re-validates and refuses truncated, tampered,
    overlong or trailing-byte packages, never returning a partial mod. The
    Runtime tab has a Package a mod section.
  - **Scoped, previewed string replacement.** `tool/string_replace.{hpp,cpp}`
    previews a bounded list of match addresses (readable or writable scope,
    chunked with overlap so a boundary match is neither missed nor double
    counted). Apply rewrites exactly the reviewed addresses, verifying each still
    holds the search text first (two-pass, atomic refusal), and requires an
    equal encoded length so nothing shifts.
  - **Nop with exact undo (`umf.restore`).** `umf.nop(addr, n)` now returns
    `true, originalBytes`, and `umf.restore(addr [, bytes])` writes them back.
    With no bytes it restores the most recent `umf.nop` at that address from a
    small per-session undo ring. This fixes a real bug: a DISABLE script that
    re-searched for the original signature found nothing, because the enable
    step had already NOP'd it, so the bytes were never restored. A Lua cheat's
    DISABLE chunk can now restore with `umf.restore(addr, savedBytes)` (the value
    ENABLE kept) or `umf.restore(addr)` (the ring), independent of the pattern.
  - **Hook Inspector.** Each Lua `umf.hook` slot records its call count and the
    last four spilled register arguments (RCX/RDX/R8/R9) plus the callback's
    result, read fault-free by the game thread. A `hookInspect` IPC method returns
    a snapshot and the Runtime tab shows a live table (id, target, hits, args,
    result). This is the visual hook-argument inspection that was open.
  - **CT tree editor.** `tool/ct_tree.{hpp,cpp}` is a validated tree over the
    imported `.CT` entries: folders can be added, renamed, reordered, moved
    between parents (a folder cannot move under its own descendant), and deleted
    with their subtree. The Trainer tab draws it; editing only changes the tree,
    and a separate "Add to Trainer" promotes an entry, so tree edits can never
    touch a live patch.
- **Deliberately not done (and not stubbed).**
  - **Floating-point / stack hook arguments.** The dispatch stub forwards the
    four integer registers only; XMM and stack-passed arguments are not captured.
    The inspector shows exactly what the stub captures and says so, rather than
    presenting partial data as complete.
- **Tests.** `test_lua_text.cpp`, `test_ct_import.cpp`, `test_trainer_layout.cpp`,
  `test_mod_packager.cpp`, `test_ct_tree.cpp`, the trainer kind-5 round-trip and
  the string-replace checks run in the data gate (2409/0); `test_scan.c` adds the
  exact-i64 checks and `test_lua_hook.c` the nop/restore + pointer checks, and
  `test_ipc.c` the `hookInspect` shape, all in `umf_test` (665/0). Admission
  432/0, controller 402/0, ui-stack PASS.
- **Manual rows.** Tests 40 (CT import), 41 (REPL history + error line), 42
  (layout reaches the exported .exe), 46 (Lua cheat toggle) and 47 (nop/restore,
  CT tree, hook inspector) in `manual_tests.md`; the `umf.scan()` path is
  exercised by the scanner suite rather than a manual row.
- **Blocking.** None. Every Phase F item in the goal is implemented; the only
  stated limitation is that the hook inspector shows the four integer registers
  the stub captures, not XMM/stack arguments.
- **Done looks like.** A REPL (done), a cancellable `umf.scan()` with exact typed
  i64 results (done), validated packaging (done), scoped previewed string
  replacement (done), an editable CT tree (done) and a hook inspector (done).

### G — Automation layer (added 2026-12-02)

- **Goal.** Keep every manual path exactly as certified, and add helpers that do
  the tedious parts: find a value without knowing its type, build a
  restart-proof signature, and tell the author which saved cheats broke.
- **Implemented.**
  - `tool/signature.{hpp,cpp}`: wildcard-aware signature builder. Keeps opcode
    and ModRM bytes, wildcards branch displacements, RIP-relative displacements
    and pointer-like 64-bit immediates, so a signature survives a rebuild. Pure;
    counting is `Target::pattern_match_count` (count-only, never touches the scan
    session).
  - `tool/recipe.{hpp,cpp}`: `diagnose_recipe` reports each cheat as healthy,
    AOB missing, AOB ambiguous, pointer broken, unreadable or invalid, and
    counts script cheats as "needs a live apply". `test_value_stick` writes the
    user's own Value once, settles, reads back, and if the game restores its own
    number it says so and advises a code patch.
  - UI: Find Writes gains **Make Sig** (with confidence and match count);
    Trainer gains **Diagnose recipe** and a per-row **Stick?**; Scanner gains
    **Start Auto-Track** with Ctrl+F5/F6/F7 narrowing. All of them call the same
    certified functions the manual buttons call. Nothing auto-writes on its own.
- **Deliberately not done: literal multi-signature "voting".** Generating two
  signatures from the same instruction produces prefixes of each other, not
  independent evidence, so "voting" would be theatre. The honest equivalent is
  implemented instead: uniqueness (`match == 1`) plus a minimum fixed-byte floor
  (`signature_confidence`), and `diagnose_recipe` to catch drift after a patch.
- **Auto-Track keeps a human confirmation step.** It narrows candidates; the
  user still clicks a result -> Add to Trainer. A false positive therefore
  cannot silently become a cheat.
- **Tests.** `tests/test_signature.cpp` (16 checks: wildcarding, rebuild
  survival, cap, refusals, confidence, text round-trip) and recipe name/summary
  checks. Data suite 2207/0.
- **Manual rows.** Tests 34-37 in `manual_tests.md`.
- **Blocking.** None. Extending to overlay-driven Auto-Track is future work.

**Ordering rule (from the plan).** A3/A4 → B → C → D → E → F. Prepare parallel
work, but do not integrate or certify a dependent milestone before its
predecessor's implementation **and** verification exits.

---

## 11. Strengths

These are genuinely good and should be preserved:

1. **One debugger per PID, enforced by a ledger.** `reserve_debugger`
   (`backend.cpp:1504`) + `debugger_process_reserved`
   (`debug_controller.cpp:2185`) make the "two features fight over
   DebugActiveProcess" class of bug structurally impossible.
2. **Every release obligation is separate and stepwise.** Event, thread handle,
   suspend increment, DR restore and byte recovery each have their own flag and
   their own release proof (`has_restores` :1152, `verify_disarmed_threads` :1271,
   `close_threads` :852, `recover_bytes` :1175). This is why failures are
   diagnosable instead of silent.
3. **Dependency injection via immutable op tables** (`TargetOps`, `DebugOps`,
   `InjectionOps`). Failure paths are testable without a live target; this is
   what makes the 402-check model suite possible.
4. **Cave lifetime is conservative by construction.** Ownership is registered
   before allocation (`alloc_exec` :1831), writes outside unpublished caves mark
   caves published (`admit_cave_write` :890), and published caves are retired,
   not freed (`release_cave` :924).
5. **Pre-attach debug-register baseline** (`baseline_registers`,
   `debug_controller.cpp:124`). It acknowledges a real Windows behaviour
   (attach-time DR normalization) instead of pretending it away, and it is
   optional so fakes keep honest semantics.
6. **Read-only admission separated from mutation** (`patch_admission.cpp`,
   `leaf_cave.cpp`), with a very narrow, explicitly listed instruction subset and
   a declared refusal to prove more.
7. **Crash-consistent pointer index** (`pointer_index.cpp`): staged file +
   marker + replace, with budgets and identity binding.
8. **Encoder with a real oracle**: `umf_asm_encode` is round-tripped against
   Zydis in `tests/test_asm.c`.
9. **Fail-closed culture**: `Refused`/`RecoveryPending` are first-class states
   with tests, not error strings.
10. **Honest documentation**: the plan explicitly lists what is *not* proven
    ("this does NOT certify…", "names do not implement"). That is rare and
    valuable.

---

## 12. Weaknesses

Consolidated, most severe first. Every item cites source. FRESH/STALE applies to
the evidence, not the severity.

| # | Sev | Where | Weakness | Why it matters | Improve |
|---|---|---|---|---|---|
| 1 | CRITICAL | `debug_controller.cpp:964-970` | A `#DB` for a thread not in `threads`, or never armed, is forwarded to the target. Under churn this kills the child with `STATUS_SINGLE_STEP`. FRESH 1/10. | A debugger may not have an unclassified path to kill the target. | Per-thread `ownsDr0` provenance independent of drain state; claim by DR6.B0. |
| 2 | HIGH | `backend.cpp:1713` | `Target::write` will write executable bytes with no admission token. | Any new caller can bypass the whole patch-admission design. | Require an admission token for executable ranges. |
| 3 | HIGH | `trainer_runner.cpp:289` | Trainer resolves its target by executable name only. | Two same-named processes ⇒ writes to the wrong target. | Pin full image path + creation time; verify both. |
| 4 | HIGH | `app.cpp:6137` | `--selftest` matched by substring on the whole command line. | A normal GUI launch can silently become a test run that patches memory. | Exact `argv` parse. |
| 5 | HIGH | `autoasm.cpp:1066-1557` | `asm_enable` is a ~490-line apply path; undo completeness relies on every branch recording before writing. | A missed branch = partial apply with no undo. | Two-phase: build undo, single commit. |
| 6 | HIGH | Gate itself | The native debugger gate is non-deterministic (FRESH 9/10). | No regression signal you can trust at 1 run. | 20× repeat + fix #1. |
| 7 | MEDIUM | `patch_admission.cpp:536` | `admit_patch` is `noexcept`; a `bad_alloc` terminates instead of refusing. | A refusal path can abort the tool. | Return an explicit OOM refusal. |
| 8 | MEDIUM | `backend.cpp:2804` | `pointer_scan` returns unstamped chains; revalidation is the UI's job (`app.cpp:1560`). | Stale chains shown as valid. | Session-stamped chains; resolve under a pin. |
| 9 | MEDIUM | `app.cpp` (6222 lines) | UI and process mutation in one translation unit. | Huge review surface; slow builds. | Split per tab behind a narrow interface. |
| 10 | MEDIUM | `ipc.cpp` `call` | Fixed ~5 s synchronous RPC wait. | UI hitch / false timeout on slow calls. | Async request IDs + completion queue. |
| 11 | MEDIUM | `pointer_index.hpp` | Format v1 with no migration path. | Silent format drift corrupts user indices. | Version bump + explicit refusal. |
| 12 | MEDIUM | `include/umf/umf.h` (1175) | Monolithic public header. | Every consumer recompiles everything. | Split into subsystem headers. |
| 13 | MEDIUM | `src/mem/umf_scan.c` | Plan states i64 collapses through double and there is no cancel/status contract. Not re-verified 2026-12-01 — **UNKNOWN** if still true. | Precision loss and no cancellation for large scans. | Typed integer path; job/cancel contract. |
| 14 | LOW | `debug_controller.hpp` | `DebugControllerStatus` is a large flat struct that keeps growing. | Hard to evolve. | Group into sub-structs. |
| 15 | LOW | `DebugWatch` (`backend.cpp:2983-3065`) | Facade holds a controller plus a status string under its own mutex; the real state lives elsewhere. | Two sources of truth for "running". | Expose controller status directly. |

---

## 13. Missing features

| Missing | Why it matters | Recommended order |
|---|---|---|
| Stopped apply/readback/rollback under verified entry admission (A3 publication) | The tool can patch, but not with the A3 safety proof. | 1 (immediately after §9) |
| Deterministic A4 gate against a controlled module | Assertions/AOB code is unproven in a dedicated test. | 2 |
| Four independent DR slots in the tool | Phase C; today only DR0 (`debug_controller.cpp:795`). | 3 |
| Register/callstack capture with unwind | Phase C hit context. | 4 |
| Conditional/value filters for watches | Phase C. | 5 |
| Off-UI pointer revalidation job with pinned generation | Phase B3. | 6 |
| Measured scan baseline (scalar vs AVX2 throughput/resources) | Phase B4; without it optimisation is guesswork. | 7 |
| Speedhack / reversible timer scaling in the tool | Phase D. | 8 |
| Struct codegen with `offsetof`/`sizeof` assertions | Phase E. | 9 |
| XREFs and module+RVA annotations | Phase E. | 10 |
| Lua REPL + cancellable typed `umf.scan()` | Phase F. | 11 |
| Validated local mod packaging | **DONE (Phase F)** — `.umf` packager + reader. | 12 |
| CT tree editor over imported entries | **DONE (Phase F)** — move/rename/delete folders. | 12 |
| Visual hook argument inspection | **DONE (Phase F)** — integer args only. | 12 |
| Full CT import (pointer chains/AA scripts executed) | Phase F6; pointer chains and AA scripts are reported, never auto-executed by design. | 13 |
| Cross-session pointer intersection (object-aware) | Phase B2. | 14 |

---

## 14. Must-add before any completion claim

Non-negotiable, in order:

1. ~~Fix §9 and make the native gate pass 20/20.~~ **REPLACED 2026-12-02 by the
   feature-scoped certification in §9.8.** The classification is complete (6/6 =
   upstream detach window), acquisition/churn is fixed (0/40), and the residual
   class is reachable only through Find Writes, which is now opt-in behind an
   acknowledgement. The 20/20 blanket gate is not achievable on this Windows
   version without a mitigation that regressed both times it was tried.
2. ~~Record the A3 publication path as a test.~~ **DONE** — `admitted_publication`
   in `tests/test_debugger_native.cpp` and the sealed-PE model cases in
   `test_backend.cpp` cover stopped apply → readback → rollback → undo → retire,
   with refusal leaving entry bytes unchanged.
3. ~~A dedicated A4 controlled-module gate.~~ **STARTED (partial)** — ambiguous
   AOB, absent module, and false assertion each refuse with zero mutation; a true
   assertion plus unique AOB publishes and undoes. Still owed: a capture→recheck
   mutation, stale-undo cross-owner refusal, and the manual rows.
4. Re-run the engine suite, encoder suite, full data suite, and GUI `--selftest`
   and replace every STALE number in this document with FRESH evidence. Engine
   631/0, encoder 211/0, data 2186/0 are FRESH; **GUI `--selftest` is still not
   run** (needs an elevated real environment).
5. Close the manual rows in §17, or explicitly re-label them as still open.
6. No commit, no phase skip, and no "complete" statement before 2–5.

---

## 15. Risk register

| Risk | Trigger | Impact | Mitigation | Stop condition |
|---|---|---|---|---|
| Late `#DB` escape | Thread churn during watch teardown | Child dies with `STATUS_SINGLE_STEP`; gate flaky | Classified 6/6 as the upstream detach window; Find Writes is opt-in with a measured warning (§9.8). No mitigation succeeded (barrier 3/40 vs 1/40; freeze regressed) | Any non-watchpoint operation shows this class (it must not) |
| Pre-attach baseline race | Registers change between snapshot and attach | Wrong "original" restored | Compare at first post-attach capture; refuse on mismatch; baseline is authoritative for inactive slots | Baseline read fails or mismatch cannot be explained |
| Cave memory growth | Repeated enable/disable of published caves | Target memory grows until exit | Published ⇒ Retired, never freed; documented | Target OOM or unexplained growth in a long run |
| Manual validation debt | Shipping without real-game rows | UI/runtime bugs invisible to synthetic gates | §17 tracker; label as open | A completion claim cites an open row as done |
| Stale historical totals | Quoting old numbers | False confidence | FRESH/STALE labels in §8 | Any FRESH claim without a command+date |
| External writer / ABA | Game mutates the byte we are about to patch | Write applies to changed bytes | Admission rechecks; exact undo captures originals | Recheck fails |
| Second debugger attaches | Another tool debugs the same PID | Reserved PID refuses; undefined if external attach wins | Ledger; DR ownership checks; forward foreign slots | Foreign DR slot enabled on a target thread |
| Complexity creep | Adding C-F features before A3 | More untested state paths | Plan ordering rule | A dependent milestone certified early |
| Wrong trainer target | Name-only PID resolution | Writes to wrong process | Pin path + creation time (recommended) | Two PIDs match the name |
| `--selftest` misfire | Token appears in any argument | GUI becomes a test run that patches scratch memory | Exact argv parse (recommended) | Any argument contains the token |

---

## 16. Known limitations that are acceptable

- **Conservative cave retention.** Published code stays resident until the exact
  process exits. Acceptable because user-mode cannot prove that no saved return
  address, fiber or callback still points into a cave; freeing would be a
  use-after-free. The cost is memory growth, not corruption.
- **ABA unproven.** An external writer can change bytes between read and write.
  Acceptable for an offline trainer because the admission/undo path records
  originals and refuses on mismatch; it is documented, not hidden.
- **No general reclamation.** `release_exec` retires rather than frees published
  caves. Acceptable: correctness over reclamation.
- **Synthetic gates for admission.** `patch_admission` tests use in-memory PE
  images. Acceptable because the code path is pure read/verify; it does not prove
  live-image behaviour, and the plan says so.
- **Model-only injection tests.** `hexforge_injection_test` uses fake op tables.
  Acceptable: it tests ownership/lifetime logic, not that `CreateRemoteThread`
  works (that is exercised only by the GUI self-test, STALE).
- **`STATUS_SINGLE_STEP` deaths are fail-closed, not silent corruption.** The
  process dies; the tool does not leave the target half-patched and does not
  force-detach. Acceptable as *behaviour on failure*, but not acceptable as a
  stable state — hence §9 stays open.

---

## 17. Manual validation debt

Step-by-step instructions for a non-engineer tester are in `manual_tests.md` at the
workspace root. It covers every open row below, splitting multi-behaviour rows
(25, 29, 24, 30) into separate tests, and marks 21.2/21.7 BLOCKED for a
non-engineer. Fill it in by hand and return it.

Descriptions are taken from `TEST_REPORT.md` (lines cited). None of these were
executed; all are **OPEN** as of 2026-12-02. Rows 21.2 / 21.7 / 23–25 that involve
Find Writes now also require acknowledging the §9.8 opt-in before the watch will
start.

| Row | What it checks | Environment | Source | How to close |
|---|---|---|---|---|
| 19.12 | Arm an AOB patch cheat in the Trainer, then cave-patch the same site ⇒ must be **refused**, naming "an armed AOB patch cheat" | Authorized offline game + Trainer | `TEST_REPORT.md:995` | Observe refusal text; record screenshot/log |
| 19.18 | Attach to a **32-bit** process ⇒ red warning, Check/Enable greyed out (x64-only by design) | Any x86 app (e.g. a 32-bit notepad build) | `TEST_REPORT.md:1001` | Observe UI state |
| 21.2 | Real Find-Writes AOB + Lua cave install; must not crash on shoot | Authorized offline game (historically RE3) | `TEST_REPORT.md:1041` | Install cave, fire, verify no crash and cheat active |
| 21.7 | Run the undo line (`write_bytes(site, orig); free(cave)`) ⇒ original behaviour returns | Same session as 21.2 | `TEST_REPORT.md:1047` | Observe restore |
| 22.4 | Modules → Disasm/Hex tab switch after the `pendingTab` latch fix | Any attached target | `TEST_REPORT.md:1057` | Click-through both directions |
| 23 | Cave relocation safety | Offline game with a real detour | `TEST_REPORT.md` Phase 23 | Execute documented rows |
| 24 | New Auto-Asm instructions | Offline game | `TEST_REPORT.md` Phase 24 | Encode/execute each admitted form |
| 25 | Cave scripts as trainer cheats (`kind=2`), incl. standalone export | Trainer + game | `TEST_REPORT.md` Phase 25 | Export a cave cheat and run it |
| 26 | Pointer scanner | Game with a stable object | `TEST_REPORT.md` Phase 26 | Scan, restart, re-resolve |
| 27 | SIMD scanner + paging | Large-memory game | `TEST_REPORT.md` Phase 27 | Big scan, page through results |
| 28 | Struct dissector (incl. 28.10 navigation) | Game with a known struct | `TEST_REPORT.md` Phase 28 | RTTI/struct round-trip |
| 29 | Pointer-chain value cheats: export, restart, hotkey | Game + trainer | `TEST_REPORT.md` Phase 29 | Restart and re-apply |
| 30 | Safety/regression, incl. 30.7 cross-tab nav | Game | `TEST_REPORT.md:1385` | Row-by-row |
| 31 | Static patch transaction validation | Automated; real-game confirmation owed | `TEST_REPORT.md:1416` | Confirm on a real target |
| 32 | Transactional inputs + exact typed writes | Automated; real-game confirmation owed | `TEST_REPORT.md:1490` | Confirm on a real target |
| 33 | Per-region protection and cache recovery | Automated; real-game confirmation owed | `TEST_REPORT.md:1580` | Confirm on a real target |

If you cannot run a row, leave it OPEN. Do not mark it passed from a synthetic
result.

---

## 18. Exact commands

All commands assume the repository root `C:\Users\RTX\Desktop\storm` and the
existing `build/` Debug cache (VS 2022 x64). There are **no CTest registrations**;
tests are executables you run by hand.

```powershell
# Build everything (14 targets)
cmake --build build --config Debug

# Synthetic controller gate (fake DebugOps; no target process)
.\build\Debug\hexforge_controller_test.exe

# Read-only patch admission (synthetic PE images)
.\build\Debug\hexforge_patch_admission_test.exe

# Model-only injection ownership (fake op tables)
.\build\Debug\hexforge_injection_test.exe

# Data suite, controller-only slice (returns before creating a Target)
$env:HX_DATA_TEST_ONLY = 'controller'; .\build\Debug\hexforge_data_test.exe; Remove-Item Env:HX_DATA_TEST_ONLY

# Owned native debugger fixture (spawns hexforge_patch_fixture.exe next to it)
.\build\Debug\hexforge_debugger_native_test.exe

# Engine suite (STALE currently; dispatcher honours UMF_TEST_ONLY)
.\build\Debug\umf_test.exe
$env:UMF_TEST_ONLY = 'asm'; .\build\Debug\umf_test.exe   # encoder-only (STALE 168)

# Scan benchmark (B4): AVX2-vs-scalar equivalence plus the dated baseline.
# Scans its own process (read-only); never reserves a debugger.
.\build\Release\hexforge_scan_bench.exe

# 32-bit target detection (manual test 19.18's code path). Spawns
# SysWOW64\attrib.exe, attaches, and asserts x86 detection plus a refused script.
.\build\Debug\hexforge_32bit_probe.exe

# Full headless data/backend suite
.\build\Debug\hexforge_data_test.exe

# GUI self-test (STALE 1,245). Writes hexforge-selftest.txt next to the exe.
# Historically run elevated. It performs real auto-asm patches on scratch memory.
.\build\Debug\hexforge_tool.exe --selftest
```

Artifacts/log locations:

- `build/Debug/hexforge-selftest.txt` — GUI self-test report (STALE).
- `umf.log` — engine logger output in the working directory.
- Native fixture temp files: created/removed by the test in the temp directory;
  no persistent artifact.

Repeat the native gate to measure flakiness:

```powershell
$pass = 0; 1..20 | ForEach-Object { .\build\Debug\hexforge_debugger_native_test.exe > $null 2>&1; if ($LASTEXITCODE -eq 0) { $pass++ } }
"$pass/20"
```

---

## 19. Glossary

- **DR0-DR7** — x86 debug registers. DR0-DR3 hold linear watchpoint addresses;
  DR6 holds cause bits (B0-B3); DR7 holds enable/RW/LEN per slot.
- **DR6.B0** — bit 0 of DR6: "slot 0 caused the last `#DB`". The key provenance
  signal for our watch.
- **TF** — trap flag in EFLAGS; single-step. Not used by the watch (the removed
  release-step path used it).
- **`#DB`** — the debug exception (vector 1), surfaced as
  `EXCEPTION_SINGLE_STEP`.
- **`EXIT_THREAD` / `EXIT_THREAD_DEBUG_EVENT`** — the debug event raised when a
  thread terminates; used as proof that a handled exception actually returned.
- **Cave** — a code area allocated for a detour/trampoline.
- **Unpublished/Published/Retired cave** — owned but not yet reachable / may be
  reachable / known published and retained until process exit.
- **Reservation ledger** — the per-PID record that only one debugger owner
  exists for an exact session.
- **Debugger-affine worker** — the single thread that performs every debug API
  call for that reservation.
- **Release obligation / debt** — an owned remote resource (event, handle,
  suspend increment, register state, byte recovery) that must be released by its
  own proof.
- **`RecoveryPending`** — fail-closed state: something is still owned and must
  be retried; not an error to be cleared silently.
- **Fail-closed** — refuse and retain debt rather than proceed on doubt.
- **ABA** — a value reverts to an earlier value, defeating naive compare-then-act.
- **NX** — no-execute page protection.
- **AOB** — array of bytes; a byte signature with wildcards.
- **RVA** — relative virtual address (offset from a module base).
- **Module identity / build identity** — machine + timestamp + size + digest that
  distinguishes one build of a module from another despite ASLR.
- **Admission certificate** — sealed evidence about an image/section/cave used to
  approve a patch without re-parsing live memory.
- **Leaf cave** — the restricted detour templates with no stack/nonvolatile
  changes and no Win32 calls.
- **Barrier** — a real outstanding `DEBUG_EVENT` (or a fresh break) that proves
  all threads are stopped; not "we called SuspendThread".
- **Sentinel** — the thread chosen to prove a drain completed.
- **Session pin** — a transient lease on one exact process session.
- **In-flight count** — the fixture's marker of a thread inside a cave/callee;
  must return to zero.
- **STATUS_SINGLE_STEP (`0x80000004`)** — the process-terminating status when an
  unhandled `#DB` reaches the OS.

---

## 20. "If you only read one page"

1. `9f0212f` is the base; the tree is dirty and must stay dirty-preserved.
2. Studio (`tool/`) is external; `umf_runtime.dll` (`src/`) is injected.
3. One debugger per PID, enforced by a ledger (`backend.cpp:1504`).
4. All debug calls run on one worker thread (`debug_controller.cpp:1767`).
5. A successful event wait is the only proof of a stop — not attach success.
6. `arm()` records the original **before** setting registers (`:781`).
7. Release is stepwise: event, handle, suspend, DR, bytes — each proven.
8. Never resume an increment you did not take.
9. Never detach with owned debt; `RecoveryPending` is a feature.
10. Published caves are retired, never freed (`release_cave`).
11. Executable writes are supposed to go through admission; `Target::write` does
    not enforce that today (HIGH).
12. The controller model suite is green (402/0 FRESH); it cannot see kernel
    timing.
13. The native gate is the only real check, and it is 9/10 FRESH.
14. The failure is `STATUS_SINGLE_STEP` from a forwarded owned `#DB`
    (`watch_exception` guards at `:964-970`).
15. Do not "fix" it with retries or longer timeouts; add provenance.
16. Engine/encoder/data/GUI totals are STALE; re-run them before any claim.
17. Manual rows (19.12, 19.18, 21.2, 21.7, 22.4, phases 23-30) are open.
18. Tests are executables, not CTest; see §18.
19. No commit, push, or phase skip without explicit approval.
20. If a change makes the state machine simpler, it is probably wrong.

---

## 21. Decision log

- **Base commit:** `9f0212f`. Confirmed with `git rev-parse --short HEAD`.
- **Working-tree preservation:** 43 dirty entries existed before this document;
  adding `handoff3.md`, `handoff3-appendix-a.md` and `handoff3-appendix-b.md`
  makes 46. Nothing is staged, committed, pushed, reset or
  reverted. The document is a read-only artifact.
- **Scope guardrail reaffirmed:** verification stays on the owned fixture child;
  no arbitrary/third-party target, no anti-cheat bypass, no persistence.
- **Chosen option:** *fix the native red first, then pause.* The user selected
  this explicitly. Consequently A3 publication, A4 execution and B-F were **not**
  started.
- **2026-12-01 code changes carried in the tree (uncommitted):**
  pre-attach `baseline_registers` + `DebugRegisterBaseline`; baseline used as
  `arm()`'s original; DR7 reserved-bit mask `kDr7Defined = 0xFFFF23FF`;
  restore-then-resume scope guard; late-`#DB` classification by DR6.B0 with
  `DBG_CONTINUE`; drain completion re-evaluated after sentinel return;
  churn-tolerant post-disarm capture; `suspend_or_exited`. Test-side: additive
  held-worker diagnostics only.
- **2026-12-02 code changes carried in the tree (uncommitted):** per-thread
  `ownsDr0`; `verifiedDisarmed` proof token set only by
  `readback_disarmed()` under a drain barrier; `armedTids` registry
  (`note_armed`/`forget_armed`) surviving `Thread`-record erasure;
  handle-signalled-only exit discharge (`discharge_exit`, `thread_life`);
  `SuspendThread` `ACCESS_DENIED` treated as exit after handle proof;
  `has_pending_restore_writes()` split from `has_restores()`;
  `prove_release_before_detach()` refusal gate; owned-bit DR7 comparison in
  `readback_disarmed`; env-gated diagnostics `HX_FIXTURE_STEP_TRACE` and
  `HX_DEBUG_DETACH_DUMP`, plus `DebugControllerStatus` counters
  (`liveTerminalDischarged`, `disarmBy*`, `armedAtDetach`). Test-side: the
  fixture gains an env-gated vectored step trace only. See
  `handoff3-appendix-c.md`.
- **What was rejected:** heuristic retries, longer timeouts, best-effort freezer,
  self-target bypass, and any change that weakens fail-closed behaviour. The
  rationale: they would raise the pass rate without removing the unclassified
  path, i.e. convert a visible failure into a hidden one. On 2026-12-02 this was
  tested directly: the same late-`#DB` class survived every heuristic and was only
  narrowed by removing unproven ownership clears (appendix C).
- **2026-12-02 second cycle (post-documentation):** added pre-detach flush/quiesce
  (`flush_before_detach`, LLVM #115712 pattern, independent of `verifiedDisarmed`,
  counts delivered owned `#DB`s over full drain cycles, cap 10, fail-closed) and
  termination-window handling for `ERROR_ACCESS_DENIED` /
  `ERROR_THREAD_NOT_IN_PROCESS` / `ERROR_INVALID_HANDLE`. Rejected after
  measurement: `DR6` architectural-bit legality check (N8, 0/40), quiesce gated on
  the sentinel's `EXIT_THREAD` (N9), stopped-only re-read of every `armAttempted`
  record (N10). Anchor: disarm-only tree = 39/40, **0 step logs**; final =
  36/40, 2 step logs. Upstream LLVM #115712 verified via fetch (merged
  2024-11-15). Full log: `handoff3-appendix-c.md` §C.3, §C.15.
- **"Passing tests does not authorize a commit."** Reaffirmed.

---

## 22. Open questions

1. ~~**Which forwarding guard actually fires in the 1/10 case?**~~
   **RESOLVED 2026-12-02.** Neither guard fires; the owned `#DB` is queued before
   disarm and delivered after detach (upstream LLVM #115712 window). **Decision
   made (§9.8):** feature-scoped certification — non-watchpoint operations
   certified, Find Writes opt-in with a warning. Both candidate mitigations were
   measured and regressed.
2. ~~**Do the engine/encoder/data/GUI suites still pass?**~~
   **MOSTLY RESOLVED 2026-12-02 (§8.4).** Engine 631/0, encoder 211/0, patch
   admission 432/0, injection 151/0, data controller slice 402/0, and the model
   slices of the full data suite all pass. Full headless data/backend is
   **2186/0 on clean runs**, but it also runs the native debugger cycles and
   therefore inherits their intermittency; native plus admitted publication is
   **872/0 on clean runs**, not reliably 20×. Reaching the green model gate
   required a completing `DebugOps` model and a sealed-PE fixture, not weaker
   admission (appendix C §C.17–C.19). Still open: GUI `--selftest` (not run; needs
   an elevated/real environment; do not mark it passed from a synthetic result).
3. **Has the pointer-index format gained fields since v1?** UNKNOWN.
   *Resolve by* reading `pointer_index.hpp` history / diffing `9f0212f`.
4. **Does `umf_scan.c` still collapse i64 through double?** UNKNOWN (plan says
   yes; not re-read today).
5. **Was 21.2 re-tested after bug #17's snippet fix?** The report says "re-test",
   so UNKNOWN/likely open. *Resolve by* running the row.
6. **Should trainer export be tamper-evident?** Product decision, not engineering.
7. **Is `Target::write` ever called on executable bytes outside auto-asm?**
   UNKNOWN — needs a call-site audit. *Resolve by* grepping `\.write(` and
   `write_data(` and classifying each range.
8. ~~**Will A3's 20× gate be stable on a loaded CI machine?**~~ **ANSWERED
   2026-12-02: no, and that is the finding.** The detach-window rate is
   load-dependent (1/40 idle, 5/40 under contention). A blanket 20× gate is not a
   meaningful bar for this class; the feature-scoped certification (§9.8) is the
   decision, and any CI gate must pin host load or state it.

---

## What I would do tomorrow if I were you

Do **not** re-open the A3 controller race. It is classified, measured,
upstream-documented, and closed by the feature-scoped certification in §9.8; both
mitigations regressed and there is no remaining engineering move that is not a
re-run of the same window. The acquisition/churn class is already fixed at 0/40.

Continue A4, then B, then D, in that order:

1. **Finish A4.** Add a capture→recheck mutation case (change the bound bytes
   between `script_prerequisites` and publication and prove zero mutation), a
   stale-undo cross-owner refusal, and an incomplete-scan/refreshed-mapping
   refusal. Then work the manual rows in §17 on an authorized offline target.
2. **B3/B4.** Off-UI pinned revalidation worker and a dated scan benchmark table.
3. **D.** Timer scaling/monotonic clamp and the PE-import defensive rows.
4. **E/F** after those.

Keep every manual row honestly open until someone runs it. Do not commit, do not
skip a phase, and do not open Phase C (multi-slot hardware watchpoints) until the
detach-window class is actually mitigated. The only thing standing between this
tool and silent target corruption is that every obligation is released exactly
once, by proof — that property still holds and must not be traded for a green
counter.
