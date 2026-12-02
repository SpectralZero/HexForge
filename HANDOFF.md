# Hexforge — Engineering Handoff

_Last updated: 2026-11-18 UTC. Repo: `SpectralZero/Falcon_Hock`, branch `main`.
This handoff includes the working-tree A1 and A2 input/typed-write tranches, the earlier
pointer-cheat checkpoint and roadmap phases. Use `git log -1 --oneline` for the
exact committed checkpoint; the new tranche has not been committed._

This is a deep, self-contained handoff for whoever continues Hexforge (human or AI).
Read `IMPLEMENTATION_PLAN.md` for the current sequenced plan and acceptance gates,
`HEXFORGE_REPORT.md` for the product/status overview, `LUA_DEMO.md` for the
scripting walkthrough + end-to-end test checklist, and `TEST_REPORT.md` (bottom
section) for the test-by-test resolution status.

`handoff2.md` now contains the current robustness checkpoint, exact verification,
remaining manual rows and the researched A3 implementation gate. Its opening
section and TEST_REPORT Phase 34 supersede older counts and roadmap estimates.

## Latest Verified Checkpoint - 2026-12-01

- All **14** declared Debug targets build (exit 0). `CMakeLists.txt` now declares
  14 targets; the historical "9 targets" is obsolete.
- Actually executed this checkpoint: synthetic controller **402/0** (exit 0),
  patch admission **432/0** (exit 0), model-only injection **151/0** (exit 0),
  `HX_DATA_TEST_ONLY=controller` **402/0** (exit 0). Owned native debugger fixture
  **9/10 runs green (855/0)**; ~1/10 still fails on a late-`#DB` churn race, so
  A3 remains uncertified. The earlier 4 deterministic failures were removed by a
  real pre-attach debug-register baseline (`DebugOps::baseline_registers`) that
  now survives Windows' attach-time DR normalization.
- The debugger watch-release state machine was repaired: removed the extra
  staged-disarm/TF acknowledgement barrier, restored one post-disarm barrier with
  an `EXIT_THREAD` sentinel, discharged terminal-thread register obligations,
  preserved a pending exit-confirmation across detach, and resumed safe
  suspensions after a failed drain. The nine previously failing controller
  assertions now pass.
- NOT re-run this checkpoint: full `umf_test` (569), encoder (168), elevated GUI
  `--selftest` (1,245), full headless data suite. Those totals are historical and
  must not be cited as current.
- A3 baseline is now implemented (pre-attach DR snapshot, used as the restore
  `original`, masked reserved DR7 bit 10, baseline forwarded through the native
  test bridge). Release fixes in the same tranche: restore-then-resume scope guard
  (no suspension leak), late owned `#DB` acknowledged instead of forwarded (was
  killing the child with `STATUS_SINGLE_STEP`), and churn-tolerant post-disarm
  capture. Residual: ~1/10 runs still lose a late `#DB`; A3 is NOT certified and
  A3 publication must not start. No best-effort freezer or self-target bypass.
- Existing dirty work is preserved. Nothing was staged, committed or pushed.

## Earlier Verified Checkpoint - 2026-11-18

- All 9 Debug targets build; elevated tool self-test: **1,093 checks, 0 failed**;
  headless data/backend: **573 checks, 0 failed**; engine: **569 checks, 0 failed**;
  focused encoder: **168 checks, 0 failed**. Headless/encoder subsets overlap their
  parent suites and must not be counted twice.
- Fixed the duplicate TargetOps declaration/build blocker, exact signed-int64
  scanner queries/history and bounded preflight UI input, native float-range/SIMD
  boundaries, fail-closed architecture detection, and debugger worker replacement.
- Native debugger regressions use only a fixture-owned subprocess, verify owned
  child handle closure, and preserve exact repeated handle-count balance after
  one-time native initialization. LOAD_DLL event-file handles are now closed.
- A3 remains **not implemented/certified**; no best-effort freezer or private-NTDLL
  workaround was shipped. All pending real-game/UI rows remain unexecuted.
- Existing dirty work is preserved. Nothing was staged, committed or pushed.


---

## 1. Goal

Build an **all-in-one native memory & game-hacking toolkit** for Windows x64 that a
single user can use end-to-end:

- **External tool** (`hexforge_tool.exe`): attach to any process, scan/edit memory
  (Cheat-Engine style), pointer-scan, disassemble/patch, hardware-breakpoint
  "find what writes", build a trainer, and **export a standalone single-file
  trainer `.exe`** (FLiNG-style) that non-technical users can run.
- **Injectable engine** (`umf_runtime.dll`): in-process hooks (inline/IAT/vtable/
  EAT/HWBP), a sandboxed **Lua** API (read/write/aob/nop/hook), overlay, mod loader,
  talking to the tool over a named pipe.
- **Long-term vision**: a community platform where mid-level+ users create and share
  trainers/mods under the tool's brand, and normal users browse/install.

Guiding principle from the owner: **be proactive** — research what real mod creators
need (Cheat Engine / x64dbg / ReClass / FLiNG / BepInEx) and build toward that, not
just one-off requests. Keep every build and existing regression green; the current
engine suite has **569 checks**, including the historical 399-check core.

---

## 2. Current state (what works today)

**Build:** VS 2022 + vcpkg. Configure/build the `build/` dir.
- `cmake --build build --target hexforge_tool --config Debug` builds the tool **and**
  `hexforge_trainer.exe` (export runner).
- `cmake --build build --target umf_test --config Debug` + run `build\Debug\umf_test.exe`
  -> `569 checks, 0 failed`.
- `build\Debug\hexforge_tool.exe --selftest` → writes `hexforge-selftest.txt`,
  expect `839 checks` all `[ ok ]` and `0 failed` (exit code 0).
- `build\Debug\hexforge_data_test.exe` runs the shared data regressions headlessly:
  `343 checks, 0 failed`. The normal elevated tool suite still runs separately.
- `VCPKG_ROOT` for this machine: `C:/Users/RTX/AppData/Local/Temp/kilo/vcpkg`.
- Run `hexforge_tool.exe` **as admin**.

> ⚠️ **Reconfiguring CMake on this machine:** the vcpkg checkout is *stripped*
> (`versions/baseline.json` missing, `ports/*` empty), so a reconfigure that runs
> `vcpkg install` fails with "Port is missing control or manifest file:
> scripts/detect_compiler". The dependencies are already built in
> `build/vcpkg_installed`, so configure with manifest install disabled:
> ```
> $env:VCPKG_ROOT = "C:/Users/RTX/AppData/Local/Temp/kilo/vcpkg"
> cmake -S . -B build -DVCPKG_MANIFEST_INSTALL=OFF
> ```
> That flag is now cached, so later reconfigures are fine. **Corollary: do not add
> new vcpkg dependencies on this machine** — they cannot be resolved offline. This
> is exactly why the assembler was hand-written instead of using Keystone.

### Build Recovery (Current Machine)

As of this checkpoint the temporary vcpkg directory itself has disappeared.
`VCPKG_MANIFEST_INSTALL=OFF` alone cannot fix a missing toolchain include. The
installed libraries/headers still exist under `build/vcpkg_installed/x64-windows`.
The following command was actually used to recover and verify the Debug build:

```powershell
cmake --fresh -S . -B build -G "Visual Studio 17 2022" -A x64 "-DCMAKE_PREFIX_PATH=C:/Users/RTX/Desktop/storm/build/vcpkg_installed/x64-windows" "-DLUA_INCLUDE_DIR=C:/Users/RTX/Desktop/storm/build/vcpkg_installed/x64-windows/include" "-DLUA_LIBRARY=C:/Users/RTX/Desktop/storm/build/vcpkg_installed/x64-windows/debug/lib/lua.lib"
cmake --build build --config Debug
```

This reuses existing installed packages and runtime DLLs; it is not a dependency
installation recipe for a clean machine. The explicit Lua library is Debug-only;
provision a proper working vcpkg toolchain/configuration before a Release or fresh
checkout build. The earlier Keystone decision was an environment/workflow tradeoff,
not proof that Keystone cannot be integrated on a correctly provisioned machine.

### Current Verification

All 9 Debug targets build. The engine suite passed **569 checks**, the tool
passed **839 self-test checks** (exit code 0), and the headless data suite passed
**343 checks**, all with **0 failures**. Those 343 cases are also included in
the tool's 839, not an additional unique set. The focused encoder suite remains
**168 checks**. A1 safety and earlier pointer/export/Lua regressions remain green;
A2 adds complete-input/state, typed-byte, editor-transfer and table-target tests.
GUI/game behavior is not independently verified by those tests. Manual rows in
`TEST_REPORT.md` Phases 29-30 are explicitly pending where appropriate.

### Latest Implementation

- **A2 backend recovery gate:** Target owns a process-bound page-protection/cache
  journal. Complete committed coverage and all records are prepared before any
  acquisition; every affected page's full original protection is retained.
  Every attempted byte write is flushed, including false/short/zero-reported
  transfers. Independent failed obligations survive retry without replaying input.
- Acquisitions and executable restorations use `PAGE_TARGETS_NO_UPDATE`, retaining
  CFG metadata rather than merely restoring numeric permission bits. Eight native
  controlled RX/RO-page checks supplement the deterministic per-instance fault model.
- Four-state held-handle liveness prevents enumeration/query failures or code259
  from masquerading as exit. Failed attach/detach keeps old handles, scans and debt.
  Stable read leases permit writes while scans run; generations reject stale scan
  publication. App/runner close checks run before window destruction and recover
  both current and exceptionally retained orphan ownership by explicit IDs.
- Assembler Disable drains backend recovery before undo or cave release, including
  initialization failures without byte-restore records. This is not quiescent
  instruction patching or safe reclamation of reachable code.
- **A2 input/typed-write tranche:** complete, bounded, staged `.hexforge`,
  HXFTRN1/2, `.ptrmap` and `.hxs` parsing; malformed suffixes cannot replace prior
  data, caches, edit context or metadata. Existing legacy rows, escaped scripts,
  named types and each pointer-hop encoding remain compatible.
- Shared scalar preparation preserves exact int64 and finite float/double values.
  Scanner/Watch Set no longer narrows through double. Struct edits prepare all
  declared bytes (bool, unsigned/hex/pointer, vector and 32-byte string), retain
  round-trip editable precision, and bind edits to captured PID/type/address.
  Unsupported Struct-to-Trainer types refuse instead of writing as int32.
- AA file/trainer/template/active-script imports check the full source before
  copying into the 65,535-byte editor. Stored/executable scripts keep the shared
  1 MiB limit. Armed source replacement refuses without losing ownership.
- Saves and exports prepare complete data, stage a sibling file, preserve existing
  file metadata when replacing, and publish by one same-directory rename. No
  destructive copy-to-final-file occurs before export validation.
- Loaded table target metadata is separate from the current attachment. Wrong-
  target freezes/code activation and manual/hotkey Set pause before writes;
  attaching another process cannot silently retarget save/export. Incoming empty
  branding fields clear the preceding table's data.
- **Next gate:** genuine A3 thread-quiescent patch lifecycle, including saved return
  paths and safe cave reachability, followed by A4 script identity/manual gates.
- **Phase A1 validation tranche:** shared script planning checks integer/address
  arithmetic and every instruction range before writes. Source/expanded-line/
  aggregate-cave budgets are 1 MiB / 65,536 / 64 MiB; per-cave limit stays 16 MiB.
  Embedded NUL and truncating encoder input are refused, not accepted as prefixes.
- Allocation records retain base, declared size and page-rounded ownership. Cave
  overruns, padding writes, repeated/overlapping origins and cross-owner cave writes
  are refused. Auto Asm, Disasm and trainer arming share the same busy collector.
- All required originals and host bookkeeping are prepared before publication.
  Caves are fully NOP-initialized and filled before entry patches; initialization,
  early validation, dry-run and apply failures use retryable cleanup. An already
  owning output cannot be overwritten. This is not thread-quiescent reclamation.
- The tool self-test writes live results and an explicit check-count footer. A new
  failed-release fixture's vector assertion was corrected: an unaligned address
  can release successfully on Windows, so it is not a deterministic failure.
- `kind=3` pointer-chain value cheats save/load/export and share one write path
  between tool and runner. Pointer Scan's Add to Trainer preserves the selected
  type and path, not a session address. Every write resolves the root and hops again.
- `.hexforge` fields 13-15 are module name, hex root offset and signed hex hops.
  Missing/invalid/excessive hops reject the table; cached addresses never persist.
- Encoder errors propagate through all ModRM callers. AH/REX conflicts, oversized
  addressing and far rel32 branches fail instead of returning wrong bytes.
- Unsafe generated relocation bodies contain a rejecting placeholder. Known-module
  branch targets stay module-relative when exported. Full RIP-relative relocation
  and arbitrary x64 instruction support are still not implemented.
- Disable keeps undo records and caves after a failed restore; retry is possible.
  Failed Enable rollback returns remaining ownership to the caller. Do not discard
  a failed cleanup record. PID ownership prevents restoring into a different target.
- NOP/cave overlap is refused in both directions. Applied code-cheat removal first
  reverts it; table replacement requires disabling code cheats. Live target changes
  cannot silently discard patches, and Attach is blocked while scan workers run.
- NOP counts must be integers from 1 to 16, never silently clamped (e.g. ammo
  `999` is not a patch length). Failed writes retain undo state if rollback fails;
  Disable always uses the captured original length, even after an invalid edit.
- Unsupported CE directives such as `assert` and `aobscanmodule` are now refused,
  not silently ignored. Register/deallocation bookkeeping remains automatic.
- Pointer completion publication and CPU-feature cache initialization are thread-safe.
  Writes flush the instruction cache and restore protection only when it was changed.


**Verified by the owner's manual test (TEST_REPORT.md): 54/61 pass, 0 fail, 7 partial.**
All 7 partials + the 9 "Issues Found" + the GUI-overflow note have since been
addressed (see TEST_REPORT.md → "Resolution Status"). Highlights now working:

- Scanner: value / unknown / increased-decreased-changed-unchanged / **AOB** / **text**,
  now **multi-threaded** (was 26 min on RE3 → should be seconds; re-test).
- Live per-row writes, Watch tab, Trainer (freeze modes, hotkeys F1–F12, notes),
  **standalone trainer export** with embedded cover image + GitHub/Discord + author/version.
- **Find Writes** (DebugActiveProcess + DR0/DR7 hardware breakpoint) → **Make AOB**
  (real signature from the caught instruction) → **+NOP cheat** (restart-proof).
- **Disasm**: reactive, follow jump/call, back-stack, NOP/patch + revert, Copy-as-AOB.
- **Hex**: paged/scrollable (256 B–4 KB), wheel/arrow paging, robust per-row reads,
  click-to-edit, live changed-byte highlight, data inspector.
- **Pointer scan**: presets + live "resolves" column; fixed to return chains on 64-bit.
- **Struct** dissector (viewer), **Memory Map** (color-coded), **Modules** (+ exports
  with Disasm/Hex jump), **Settings** (accent persisted to `hexforge.ini`), toasts.
- **Runtime/Lua**: injection fixed; Connect works; snippet library; **Quick hook
  (force return)** no-code god-mode; persistent lock-protected Lua sandbox so hooks survive;
  **`umf.alloc/free/assemble/detour/protect`** for scripted code caves.
- **Auto Asm** (new): CE-style auto assembler — code caves, labels, exact revert,
  dry-run Check, and a one-click script generator from the Disasm context menu.

**Known-good invariants to preserve:**
- Scanner results are mutex-guarded; the UI reads a **snapshot** (`results_snapshot`),
  never a live reference. Don't reintroduce a live-reference read (it caused the
  original "vector subscript out of range" crash).
- `umf_runtime.dll` must stay **self-contained at load**: its deps (`Zydis.dll`,
  `lua.dll`, CRT DLLs) are resolved via `SetDllDirectoryW(toolDir)` at inject time +
  the CRT copy step in CMake. Don't add a new runtime dependency without updating both.
- `DebugWatch` must always `disarm_all()` + `DebugActiveProcessStop()` on stop, and
  keep `DebugSetProcessKillOnExit(FALSE)`, or stopping the watch will kill the game.
- **`umf_asm.c` must stay dependency-free and non-exported.** It is compiled
  *directly* into `umf_runtime`, `hexforge_tool`, `hexforge_trainer` and `umf_test`
  (four copies, no `UMF_API`), so the tools do not have to link the engine. Adding
  `UMF_API` or a new `#include` of engine headers would break that arrangement.
- **Every encoder change must keep `tests/test_asm.c` green.** It decodes each
  encoding back with Zydis *and executes* assembled snippets — that pairing is what
  makes a hand-written assembler trustworthy. Add a case for anything new.
- **Auto-assembler write ordering:** caves are filled *before* the detour is written,
  so the game can never jump into a half-built cave. Keep that order.
- **Auto-assembler revert:** original bytes are captured *before* each game-memory
  write and restored in reverse order. `asm_disable` is also the rollback path used
  when a write fails mid-apply — don't make it assume success.
- **Never let two active scripts patch the same bytes.** `asm_enable` takes the
  active-script list and refuses an overlapping patch. Without that, the second
  script captures the first one's `jmp` as its "original", and disabling them out of
  order restores a jump into a **freed cave** → crash. Keep passing `&app.aaActive`
  from the UI, and keep the guard if you add other patch sources.

- Relative branches are **always rel32** (fixed length) so the layout fixpoint
  converges. Don't "optimise" them to rel8.
- **`autoasm.cpp` and `umf_asm.c` must stay Zydis-free.** They are linked into
  **hexforge_trainer** as well as the tool, and the trainer does not link Zydis.
  That is precisely what makes `kind=2` script cheats shippable. Instruction
  *decoding* (the relocation analysis) therefore lives in `app.cpp`, not in autoasm.
- **Never copy a relative branch into a cave.** `relocate_block()` in `app.cpp`
  re-emits it as `<mnemonic> 0x<absolute>` and the assembler recomputes rel32 for
  the cave address; RIP-relative operands cannot be re-encoded and are flagged.
  Any new "copy the original bytes" path must go through that function.
- **Code cheats must drop their transient state when the process changes.**
  `reset_code_cheat_state()` runs on detach and on every (re)attach. Without it
  `rtApplied` stays true across a game restart, so cheats never re-arm and the
  revert path writes into a dead process (bug #18). `freeze` is left ticked on
  purpose so a cheat re-applies itself when the game returns.
- **Pointer cheats are value cheats, not code cheats.** Use `is_code_cheat()` /
  `is_value_cheat()`, never `kind >= 1` to select the patch branch now that kind 3
  exists. `resolve_value_address` and `apply_value_cheat` are the shared write path.
- **Never fall back to an old pointer endpoint.** Resolve each dereference, reject
  null/invalid roots and checked-arithmetic failures, then validate the final field.
  A pending freeze may resume when the path returns; it must not write elsewhere.
- **A failed Disable is not a successful undo.** Keep caller-visible restore state
  and allocations, including after failed Enable rollback. Free caves only after
  required restores succeed. This still does not make Disable thread-quiescent.
- **`pushad`/`popad` are script-layer macros**, expanded during line collection in
  `asm_enable` (not encoder mnemonics). They use `movups`, not `movaps`, because
  rsp alignment at an arbitrary patch site is not guaranteed to be 16.
- **The AVX2 scan path must stay a prefilter.** `scan_chunk_exact` uses vector
  compares only to reject memory fast; every surviving lane is re-checked with
  `approx()`, the same predicate `scan_chunk_scalar` uses. That is what makes the
  results identical by construction. If you add a type or widen the band, keep the
  re-check and extend `scan_paths_agree()` — it differential-tests both paths on
  every build and a divergence fails `--selftest`.
- **Don't resolve every pointer chain per frame.** With a 5000-chain map that is
  thousands of `ReadProcessMemory` calls per frame. Resolution is cached in
  `app.ptrResolved` and refreshed by `ptr_revalidate()` (after a scan, after a map
  load, or from the Revalidate button); the table uses an `ImGuiListClipper`.
- **Struct layouts store type NAMES, not indices** (`kFieldTypes`). Reordering that
  table would silently reinterpret every saved `.hxs` if you stored indices — keep
  `field_type_by_name()` as the load path.
- **`rtti_class_name()` is best-effort and must stay defensive.** It walks
  `[base]` → vtable → COL → TypeDescriptor across process memory, so every step
  checks the read succeeded and the pointers look sane before dereferencing. It
  correctly returns "" for non-polymorphic objects; don't make it throw or assert.
- **Any tab that can be a cross-tab jump target must pass `tabFlags("Name")`.**
  This has now bitten twice (#15, and Find Writes). Check it whenever you add a
  `pendingTab = "..."` assignment.


---

## 3. Active files (where everything lives)

### External tool — `tool/`
| File | Lines (approx) | Role |
|---|---|---|
| `app.cpp` | ~4200 | All UI and `App` state; scanner/pointer workers, trainer/export, struct layouts, disasm relocation, Runtime/Lua, and embedded headless self-tests. Pointer Scan -> Trainer produces kind-3 value cheats. |
| `backend.hpp` / `backend.cpp` | ~1400 | External process/memory APIs, parallel/scalar/AVX2 scans, pointer scan and checked chain resolution, modules/exports, unique executable AOB sites, cave allocation and DebugWatch. No ImGui or Zydis dependency. |
| `autoasm.hpp` / `autoasm.cpp` | ~600 | **Auto assembler**: script parsing, `alloc`/`label`/`define`, address-expression resolution (`"mod.exe"+X`), symbol substitution + arithmetic folding, **fixpoint layout**, branch-reach validation, segment merge, caves-first write, original-byte capture, `asm_disable` revert, `asm_cave_template`, dry-run. Uses `umf_asm.h` for encoding — no Zydis. |
| `trainer.hpp` / `trainer.cpp` | ~400 | Shared `Cheat`/`TrainerDoc` model, `.hexforge` text format (pipe-delimited, back-compat parse), single-file **overlay** embed (v1 text, v2 text+image), `apply_patch_cheat`, `write_typed`/`fmt_value_at`, hotkey helpers. Shared by tool + trainer runner. |
| `trainer_runner.cpp` | ~690 | The exported trainer window (FLiNG-style): logo, glitch title, cover image (WIC), GitHub/Discord glyph buttons, cheat table (editable values, freeze modes, patch cheats), auto-attach, hotkeys. Reads its embedded overlay. |
| `ipc.hpp` / `ipc.cpp` | — | JSON-RPC-ish client to the runtime over a named pipe. |
| `hexforge.rc` / `hexforge.ico` / `hexforge.png` | — | App icon (resource `101`, multi-res) + 512px master. Feeds taskbar/shortcut/trainer logo. |

### Shared encoder — used by tool *and* engine
| File | Role |
|---|---|
| `include/umf/umf_asm.h` | Contract: `umf_asm_encode(line, rip, out, cap, err, errcap)`, `umf_asm_make_jmp`, `umf_asm_jmp_len`. |
| `src/mem/umf_asm.c` | Operand parser, REX/ModRM/SIB emitters and the supported instruction subset. Compiled into four targets; plain C, no new library dependencies. All encoding-error paths must return zero rather than partial code. |
| `tests/test_asm.c` | The safety net: Zydis round-trip on every form **plus execution tests** in RWX memory. |


### Injectable engine — `src/`, headers in `include/umf/umf.h`
| File | Role |
|---|---|
| `src/umf_init.c` | `umf_init`/`umf_shutdown`, `DllMain`, and the exported **`umf_runtime_start`** (bootstrap the injector runs remotely). |
| `src/ipc/umf_ipc.c` | Named-pipe server + method dispatch (`evalLua`, `listHooks`, `listMods`, `getMitigations`, `getProcessInfo`, `ping`, `subscribe`). `evalLua` uses the **persistent** sandbox. |
| `src/sandbox/umf_lua_hook.c` | The `umf.*` Lua API: `log/resolve/hook/call_original` + `read_*/write_*/read_bytes/write_bytes/aob/nop/module_base` + **`alloc/free/assemble/detour/protect`** (§ASM block). Persistent eval state + exec lock live here. |

| `src/sandbox/umf_lua_sandbox.c` | Sandbox creation (removes os/io/debug/ffi; memory + instruction budget). |
| `src/core/...`, `src/mem/umf_aob.c`, hooks | Trampoline pool, IAT/EAT/vtable/HWBP hooks, Zydis relocator, AOB (`umf_aob_scan`), overlay. |
| `tests/` | 569 checks via `umf_test`. |

### Build / docs
- `CMakeLists.txt` — targets `umf_runtime` (DLL, + CRT-copy step), `umf_test`,
  `hexforge_tool` (links imgui/Zydis/d3d11/dbghelp/comdlg32), `hexforge_trainer`
  (links imgui/d3d11/**windowscodecs/ole32/shell32**, no Zydis).
- `HEXFORGE_REPORT.md`, `LUA_DEMO.md`, `TEST_REPORT.md`, this `HANDOFF.md`.

---

## 4. Changes made (chronological, by commit)

| Commit | Summary |
|---|---|
| `2b7d5ea` | Fixed Next-Scan crash (thread-safe snapshot results); background scan + progress + cancel; first **trainer export**; **Wizard**; live Hex inspector; Memory-Map colors; Log filters. |
| `d8f90a0` | Live single-address writes from Scanner; **editable values** in the exported trainer. |
| `09c728e` | Multi-res **icon** from `hex.png`; embedded **cover image** (WIC) in trainer; GitHub/Discord glyph buttons; per-cheat **notes**. |
| `2ea305b` | **Find Writes** (`DebugWatch` HWBP); Disasm **NOP/patch + revert**; **AOB** + **text** scan; Watch/Struct/Settings tabs; pointer-scan presets + resolve; freeze types; **engine Lua memory API**; Runtime snippet library. |
| `fb102b6` | **Injection fixed** (`SetDllDirectoryW` + exported `umf_runtime_start` + CRT copy); **persistent Lua sandbox** (hooks survive); **Quick hook (force return)**; trainer author/version; LUA_DEMO §12–13. |
| `afbd22f` | **Multi-threaded scanner** (work-stealing pool, 16 MB reads, first-byte memchr); **tab auto-switch** (Browse-in-Hex / Memory-Map / Modules); clickable Modules; horizontal-scroll safety net. |
| `8bbcbed` | **Pointer scanner fixed** (committed-pointer filter + 8M cap → chains on 64-bit); **Find Writes → Make AOB** (real signature) + **+NOP cheat**; **AOB code-patch cheat kind** in tool + exported trainer. |
| `d438ba0` | **Scrollable/paged Hex** editor; **interactive Disasm** (follow jump/call, back-stack, Copy-as-AOB, reactive). |
| `69cd9c1` | **Module PE exports** (`module_exports`) with filter + Disasm/Hex jump; Help text refresh. |
| _(uncommitted)_ | **Auto Assembler pass**: dependency-free x64 encoder (`umf_asm.h/.c`) + `tests/test_asm.c` (Zydis round-trip **and** execution tests); `tool/autoasm.cpp/.hpp` (CE-style scripts, code caves, fixpoint labels, exact revert, dry-run Check); `Target::alloc_exec/free_exec/module_base`; **Auto Asm tab**; Disasm → "Create code cave here"; Lua `alloc/free/assemble/detour/protect` + snippet; `--selftest`; fixed `Disasm`/`Pointer Scan` tabs not consuming `pendingTab`. |
| _(uncommitted)_ | **Post-test fixes**: bug #15 `pendingTab` latched at frame start (also fixed Memory Map → Hex); bug #16 AOB code-patch cheats now require a **unique match in executable memory** (`aob_find_code_site`) and report a reason instead of NOP-ing unrelated memory; bug #17 Lua cave snippet reads real bytes + pads instead of assuming 5. |
| _(uncommitted)_ | **Phase 1**: cave **relocation safety** (`relocate_block`); encoder gains shifts, `imul`/`mul`/`div`/`idiv`, `cmovcc`, `jmpabs`, **`pushad`/`popad`** macros, `define()` `*` and `/`; script buffer 64 KB; **`kind=2` cave-script trainer cheats** (format field 12, autoasm linked into the trainer, "Add to Trainer", Trainer UI); bug #18 `reset_code_cheat_state()` so code cheats re-arm after a game restart. `umf_test` 526, `--selftest` 34. |
| _(uncommitted)_ | **Phase 2**: pointer scan moved to a **background worker** (progress + Cancel), cap 100 → 5000, clipper + cached resolution, **`.ptrmap` save/load + Revalidate + "only working"**; **AVX2 SIMD** fast path for int32/float scans with `scan_paths_agree()` differential proof; scanner **result paging** (500/page). `--selftest` 39. |
| _(uncommitted)_ | **Phase 3**: Struct tab rebuilt as an **explicit named-field dissector** (`StructField` list, 14 types incl. `vec3`/`string`), **Analyze** heuristic layout, **MSVC RTTI class-name** detection, per-field type override, double-click live edit, pointer **Follow** + `< Back`, **`.hxs` save/load** (types stored by name), field actions (Add to Trainer / Watch who writes / Copy offset). Fixed **Find Writes** missing `tabFlags` (same latent class as #15). `--selftest` 48. |



Format/compat note: `.hexforge` cheat line is now
`label|addrHex|type|value|freeze|hotkey|mode|note|freezeMode|kind|aob`
plus `#TITLE/#TARGET/#GITHUB/#DISCORD/#AUTHOR/#VERSION/#IMAGE` meta lines. Parsing is
back-compatible (missing trailing fields default sensibly). Overlay magic: `HXFTRN1`
(text) / `HXFTRN2` (text+image).

---

## 5. Failed attempts & course corrections (don't repeat these)

- **Single-threaded scanner** (1 MB chunks, byte-by-byte): 26 min on RE3. Replaced by
  `run_parallel` (one worker/core, 16 MB jobs) + a first-fixed-byte `memchr` skip for
  AOB. _Lesson: RPM overhead + one core dominates; batch + parallelise._
- **Pointer scanner indexing any 48-bit value**: filled the 4M cap in early heaps and
  returned **0 chains** on 64-bit. Fixed by indexing **only values that point into a
  committed region** (binary-search over sorted ranges) + raising the cap to 8M.
  _Lesson: most "pointer-like" qwords are noise; filter to real pointers._
- **`evalLua` created+destroyed the sandbox each call**: `umf.hook` stored that
  `lua_State*`, so when the hooked function later fired it used freed memory → crash.
  Fixed with a **persistent** eval sandbox + a recursive **exec lock** shared by the
  hook dispatcher. _Lesson: hook callbacks outlive the eval call; the state must too._
- **Injection "just LoadLibrary"**: failed because (a) `Zydis.dll`/`lua.dll`/Debug-CRT
  weren't on the target's search path, and (b) `DllMain` started nothing. Fixed with
  remote `SetDllDirectoryW(toolDir)` + exported `umf_runtime_start` run via
  `CreateRemoteThread` + a CMake step copying CRT DLLs next to the runtime.
  _Lesson: an injected DLL must be self-contained at load and self-bootstrapping._
- **Fake AOB in the Lua snippet** (`29 41 ?? 48 8B`) matched the wrong instruction in
  RE3. Replaced the "trust the example" flow with **Find Writes → Make AOB** that
  reconstructs the real signature (Zydis backward-decode to the RIP boundary).
- **`(int[]){...}[idx]` compound literal** for the hex-size combo: compiles in C, not
  C++ (MSVC). Replaced with a `static const int[]` lookup.
- **Hex `hexBase` as a second source of truth** next to `hexAddr`: fought external
  "Browse in Hex" navigation and clobbered typing. Reverted to **`hexAddr` only**;
  paging rewrites the text.
- **Build-time gotchas:** `OPENFILENAMEW` needs `<commdlg.h>` + `comdlg32`; WIC needs
  `<wincodec.h>` + `windowscodecs`/`ole32`; the trainer must **not** link Zydis
  (so `backend.cpp` stays Zydis-free — disasm lives only in `app.cpp`).
- **Relinking while the tool is running** fails (exe locked). Close `hexforge_tool.exe`
  before building, or expect an MSBuild "cannot open for writing" error.

### Auto-assembler pass (2026-10-14)

- **Keystone via vcpkg was abandoned, deliberately.** `ports/keystone` exists but is
  **empty**, and `versions/baseline.json` is missing from this vcpkg checkout, so
  manifest resolution can't find it; a from-source build would also need network.
  Worse, merely *touching* `CMakeLists.txt` made CMake re-run `vcpkg install`, which
  failed on `scripts/detect_compiler` and wiped the compiler out of the cache
  ("No CMAKE_C_COMPILER could be found"). Fix: configure once with
  `-DVCPKG_MANIFEST_INSTALL=OFF`. _Lesson: on this machine, new vcpkg deps are not
  an option — prefer self-contained code._
- **`uintptr_t near` does not compile.** `near` (and `far`) are legacy empty macros
  from `minwindef.h`, so `alloc_exec(uintptr_t near, ...)` became
  `alloc_exec(uintptr_t, ...)` → cryptic `C2059: syntax error ')'`. Renamed to
  `prefer`. _Lesson: avoid 16-bit-era identifiers (`near`, `far`, `small`) in Win32 code._
- **`neg`/`not` were encoded in the wrong opcode group.** I grouped them with
  `inc`/`dec` (`FE/FF`), but they live in `F6/F7` — `not eax` decoded as `call`. The
  Zydis round-trip test caught it immediately. _Lesson: this is exactly why the
  encoder is tested by decoding, not by eyeballing hex._
- **Sizing instability was a real risk.** `mov rax, label` is 7 bytes for an int32
  value and 10 for a full imm64, so a forward label that is unknown on the first
  pass can change an instruction's *length* on the second — which would shift every
  later address. Fixed by **repeating the layout walk until the symbol table stops
  changing** (max 8 iterations, then a clear error) and by keeping all relative
  branches at fixed rel32. _Lesson: a one-shot two-pass assembler is not enough;
  iterate to a fixpoint._
- **Blank/comment lines can't be an error.** `umf_asm_encode` returns `0` for both
  "nothing here" and "failed", so callers must distinguish them via `err[0]`.
  Keep that convention if you add call sites.
- **`db 29 41 40` (space-separated) initially failed**, because the data directive
  only split on commas. CE scripts and pasted AOBs both use spaces — the directive
  now accepts commas *and* whitespace.
- **Data directives needed their own number base.** Instruction immediates are
  decimal by default (`mov eax, 1000`), but `db 90` must mean `0x90`. The directive
  is therefore parsed *before* the generic operand parser, with hex as the default;
  memory displacements (`[rbx+14]`) are hex too. Documented in the tab's reference.
- **`gpr_prefixes`' return value was ignored at 12 call sites**, so an invalid
  operand size would set an error *and still emit prefix bytes*. All call sites now
  bail out. _Lesson: when a helper can fail, make every caller check it._
- **Testing an assembler by reading hex is hopeless.** What actually worked:
  (1) decode every encoding back with Zydis and compare mnemonic/length/operands,
  (2) **execute** assembled snippets in RWX memory and assert on the result, and
  (3) a `--selftest` that runs the whole cave pipeline against the tool's own
  process (so no game is needed and nothing real is patched). All three are cheap
  to extend — add to them rather than trusting a new encoding.


---

## 6. Next steps (prioritised, with concrete approach)

**Tier 1 — biggest remaining pro features**
1. ✅ **Auto Assembler + code caves — DONE.** Plus Phase 1: relocation safety, a
   fuller instruction set with `pushad`/`popad`, and **`kind=2` cave-script trainer
   cheats**, so the whole Find Writes → Disasm → Auto Asm → Trainer → Export
   pipeline is closed.
   **Remaining follow-ups:** widen the encoder further as needed (`rep` string ops,
   AVX) — always add a Zydis round-trip *and* an execution test first; and consider
   `aobscanmodule(...)` / a `{$lua}` block so scripts self-locate like CE tables.
2. ✅ **Pointer scanner usability — DONE (Phase 2).** Background worker with
   progress/Cancel, cap 5000, clipper + cached resolution, `.ptrmap` save/load,
   Revalidate, "only working" filter.
   **Remaining:** a true *disk-backed* index for games too big for the 8M-pointer
   in-memory cap, and auto-intersecting two saved maps (today you load one and
   revalidate, which covers the same workflow manually).
3. ✅ **AVX2 SIMD scanner — DONE (Phase 2)** for int32/float exact, proven against
   the scalar path by `scan_paths_agree()`. Extending it to other types or to
   `next_scan` is straightforward; keep the prefilter + re-check shape.
4. ✅ **Struct dissector — DONE (Phase 3).** Named typed fields, Analyze heuristics,
   RTTI class detection, pointer Follow + history, `.hxs` layouts, live edit.
   **Remaining:** a hex-view style visual field editor (drag to size a field),
   array/stride detection, and C++ struct codegen.
5. **Pointer-chain cheats in exported trainers (`kind=3`) - implemented.**
   Game-specific path stability
   and exported-runner behavior still need manual confirmation (Phases 29-30).
6. **Debugger depth:** DR1–DR3 (4 simultaneous watches) and register/callstack
   capture at a Find-Writes hit (`DebugWatch` currently uses DR0 only and records
   just RIP/tid/count).



**Tier 2 — competitive polish**
4. **Speedhack**: in the engine, hook `QueryPerformanceCounter`/`GetTickCount64`/
   `timeGetTime`, keep a virtual clock scaled by a factor; expose a Runtime slider +
   `umf.speed(x)`.
5. **Register + callstack at a Find-Writes hit** (capture the thread CONTEXT in the
   debug loop and surface it); support **DR0–DR3** (up to 4 simultaneous watches).
6. **Module imports + sections**; **AVX2 SIMD** compare in `run_parallel` for exact
   int32/float scans; **per-tab layout audit** on narrow windows (some rows still rely
   on the horizontal-scroll safety net).

**Tier 3 — reach**
7. **CE `.CT` import/export**, Lua **syntax highlighting**, in-game **D3D overlay**
   wired to Lua draw calls, and the **P4 online platform** (needs a real backend:
   accounts, signed trainer manifests, a browse/install client).

**Testing workflow that works well:** the owner runs the whole suite in one pass and
writes findings into `TEST_REPORT.md` (phase, test#, expected, result, repro). Keep
appending resolution status rather than rewriting. Always finish a change with a green
`hexforge_tool` build, `umf_test` = **569/569**, and `hexforge_tool.exe --selftest` =
**839 checks / 0 failed**, plus `hexforge_data_test` = **343/343**. Confirm the actual elevated process exits; a native GUI
launch that returns immediately is not proof the self-test finished.

Three of the five bugs found so far came from *writing the test matrix*, not from
running it — stating the expected result forces you to trace the code. Keep doing
that before handing a build over.

## 7. Remaining Plan From handoff2.md

This is the consolidated unfinished roadmap, not a claim that the whole tool is
complete. The priority order below puts reliability before additional power.

### Completed Or Partially Completed

| Original Item | Current State |
|---|---|
| Cave-script trainer export | Implemented (`kind=2`); shared script apply/revert and payload tests pass; live-game/export UI re-tests pending |
| Cave relocation safety | Relative branches rewritten; unsafe RIP-relative/internal branches blocked. General relocation is not complete |
| Integer/shift/cmov encoder growth | Implemented tested forms and `jmpabs`; register-save macros cover the listed volatile set, not every GPR/AVX state |
| Large script editor | 64 KB fixed buffer implemented; truly dynamic/unbounded input remains optional |
| Pointer scan background/cap/paging | Implemented; large-process cancel/progress and contention still need GUI checks |
| Pointer .ptrmap save/load | Implemented chain-list storage and re-resolution, not a disk-backed pointer index or full cross-session intersection |
| AVX2 scan | Implemented int32/float first-scan prefilter with scalar recheck; no promised 8-32x overall speedup or measured target-game benchmark |
| Struct names/type override/follow/layout | Implemented `.hxs` layouts (not JSON); C++ generation and richer layout modeling remain |
| Pointer-chain trainer values | Implemented (`kind=3`), including Set/freeze/hotkeys and binary-overlay round-trip tests |
| Wait-for-game / persistent Lua VM | Runner auto-attach and persistent IPC Lua evaluation already existed; do not implement duplicates |

### Phase A - Reliability And Retesting

- Run pending game/UI rows, particularly 21.2, 22.4, 19.12, 19.18, 21.7 and
  Phases 23-30. Do not promote an implementation fix to a manual PASS automatically.
- Make patch apply/revert and cave reclamation thread-quiescent. A thread already
  executing the cave can race a successful restore/free; write ordering alone is
  not a complete concurrency solution. Validate execution contexts before reclamation.
- Implement actual CE assertions/unique module AOB symbol binding and safe original
  instruction copying, or keep unsupported directives explicitly rejected.
  `alloc`/labels alone do not validate the intended bytes or a changed game version.
- Extend fail-closed validation to script sizes, overlapping/overflowing segments,
  cave bounds, field/layout files, and legacy UI writes. Audit all cancellation,
  target-exit, unload/reload and failed-cleanup paths with deterministic regressions.
  The script-size/range/cave/overlap validation tranche is now implemented and
  verified; persisted-file/legacy-write hardening and exhaustive operation-fault
  injection are still outstanding. Per-region protection/cache cleanup also needs
  a real transaction; the current backend stores only one old protection value.
- Finish low-level Lua cave lifecycle/undo examples. Correct instruction lengths,
  relocation, register preservation and retained undo state must not be guessed.

### Phase B - Large Pointer Maps And Scanner Performance

- Disk-backed pointer **index** with explicit resource limits, snapshot metadata,
  interruption recovery, and module-relative roots. The current in-memory index
  has an 8-million-entry cap; saving its resulting chains is not equivalent.
- Cross-session rescan/intersection against newly identified target addresses;
  filter paths that resolve to the right object, not merely any readable memory.
- Move bulk revalidation off the UI thread, expose cap/truncation reasons, preserve
  alternatives through graph search, and verify stable paths across repeated restarts.
- Benchmark existing scalar/AVX2 behavior before broadening to other types or Next
  Scan. Keep identical predicates/result sets and CPU/OS feature checks. Preserve
  cancellation and memory bounds while optimizing; no speculative speed promises.

### Phase C - Debugger Depth

- DR0-DR3 for four simultaneous address watches, distinguishing which fired.
- Capture the hit thread's registers and display them alongside RIP/TID/count.
- Capture a defensible callstack with module/symbol context and unwind-aware fallbacks.
- Conditional/data-value filters at a hit, explicit diagnostics for unsupported
  targets, and cleanup of hardware breakpoints on every stop/error/exit path.

### Phase D - Quick Wins And Timing

- Log autoscroll that respects manual scrolling; limit stacked toasts.
- Modifier hotkeys and press-to-bind, with conflict feedback in tool and runner.
- Module imports and PE sections with bounded parsing (exports already exist).
- Per-tab layout audit on narrow windows, especially long pointer/script controls.
- `structStep` is still unused: Analyze currently uses `r * 8`. The earlier
  claim that it was wired was incorrect; implement real step controls/semantics.
- Speedhack through engine timer hooks and `umf.speed(x)`/Runtime UI. Preserve
  monotonic time, multithread consistency and reversible speed-1 restoration;
  timer hooks are not guaranteed to affect every game's simulation.

### Phase E - Struct And Disassembly Analysis

- C++ struct codegen with offset assertions, padding/alignment and safe field names.
- Editable offsets, variable-length strings/arrays, nested layouts, array stride
  detection and typed write validation. Preserve parent layouts while following pointers.
- XREFs over selected executable sections, persistent labels/comments/bookmarks
  keyed by module identity and RVA, Ctrl+F search, and function-boundary heuristics.
- General original-instruction relocation (including RIP-relative operands/internal
  branches), wider tested ISA support or a maintained assembler integration.
  Keep unsupported forms blocked until their semantics are verified.

### Phase F - Lua Workbench And Local Packaging

- REPL/history, syntax highlighting/autocomplete and error-line navigation; add
  `umf.scan()` with structured results and cancellation. Reuse the existing VM.
- Mod packaging and visual hook argument inspection; fuller CE-table import/export
  in the UI. The engine already has a limited CT parser/resolver, not full CE support.
- Local overlay/mod workflow integration and string replace-all with scoped,
  previewed writes. Avoid expanding these into unsolicited system-wide actions.

### Optional Larger Work

UE4/UE5 object and IL2CPP metadata helpers require versioned, separately scoped
work and ongoing maintenance. P4 publishing/accounts/signed manifests require a
real backend and trust model. Graph/decompiler integrations and architecture
expansion are substantial projects, not small follow-up edits. Kernel/DMA or
anti-cheat bypass is not part of the current offline-tool roadmap.

`handoff2.md` remains the original planning artifact. Its line-count/effort
estimates and broad comparison claims are not verification evidence.
