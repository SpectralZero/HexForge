# Architecture Decision Log

This file is the project's decision memory. It records **why** the code is shaped
the way it is, so a future session can change it deliberately instead of
rediscovering the constraints.

## Rules

- One entry per architectural decision. A small bug fix does not need one.
- Newest entries go at the top of the index; append the entry body below.
- Every entry uses the same five fields: **Date**, **Status**, **Context**,
  **Decision**, **Consequences**, **Alternatives**.
- Changing a decision requires a new entry that supersedes the old one. Do not
  rewrite history; mark the old entry `Superseded by ADR-NNN`.
- If code and this log disagree, the code is the current truth and the log is a
  bug: fix both in the same change.

## Index

| ID | Title | Status |
|---|---|---|
| [ADR-066](#adr-066) | Four-tier Pro-Ultra `.CT` engine: proven byte patches, parent-stack resolution, bounded Lua AOB mining, and live batch validator | Accepted |
| [ADR-065](#adr-065) | Two-tier `.CT` AOB-NOP auto-import and read-only AOB/symbol blueprint extractor | Accepted |
| [ADR-064](#adr-064) | DirectX 12 in-game overlay backend with zero `d3d12.dll` static import and per-swapchain table | Accepted |
| [ADR-063](#adr-063) | Watch 10 Hz sparklines and 1-click Promote to Trainer Option | Accepted |
| [ADR-062](#adr-062) | One-click Split Player vs Enemy offset finder and team hook codegen | Accepted |
| [ADR-061](#adr-061) | In-game transient HUD toasts and live `< val >` overlay steppers | Accepted |
| [ADR-060](#adr-060) | Categorized 2-column trainer grid and honest Pre-Flight Readiness Audit | Accepted |
| [ADR-059](#adr-059) | Pointer Scanner 2 `.ptrmap` compare modal with deviation slider and module filter | Accepted |
| [ADR-058](#adr-058) | Multi-client concurrent named pipe (max 4) with overlay ownership handoff | Accepted |
| [ADR-057](#adr-057) | Headless read-only CLI (`hexforge_cli.exe`; `--mcp` removed in v2.6.0) | Accepted |
| [ADR-056](#adr-056) | Pointer Scanner 2 multi-map compare and bounded Region Timeline | Accepted |
| [ADR-055](#adr-055) | C3 Zydis-semantic AOB update migrator (unique-match-only) | Accepted |
| [ADR-054](#adr-054) | Parameterized standalone trainer controls and live runtime `umf.param` / `umf.capture_ptr` | Accepted |
| [ADR-053](#adr-053) | Opt-in in-process VEH + DR0 Find Writes with permanent VEH and shared DR slot arbitration | Accepted |
| [ADR-052](#adr-052) | Fail-closed runtime deactivate (Stage A) and verified DLL unload (Stage B) | Accepted |
| [ADR-051](#adr-051) | .hxproj session workspace with reference-only canonical files and hard freeze sanitization | Accepted |
| [ADR-050](#adr-050) | External symbol import (.map, Ghidra JSON, Il2CppDumper script.json) | Accepted |
| [ADR-049](#adr-049) | FF 15 / FF 25 indirect-call XREFs for IAT imports | Accepted |
| [ADR-048](#adr-048) | Read-only PE Import Table (IAT) enumeration | Accepted |
| [ADR-047](#adr-047) | Module string discovery and RIP-relative string XREFs | Accepted |
| [ADR-046](#adr-046--live-evidence-lua-hook-codegen-bridge) | Live-evidence Lua hook codegen bridge | Accepted |
| [ADR-045](#adr-045--live-struct-diff-and-side-by-side-instance-compare) | Live Struct Diff and side-by-side Instance Compare | Accepted |
| [ADR-044](#adr-044--differential-function-call-tracer-trace-diff) | Differential function call tracer (Trace Diff) | Accepted |
| [ADR-043](#adr-043--external-ct-multi-level-pointer-chain-import) | External `.CT` multi-level pointer-chain import | Accepted |
| [ADR-042](#adr-042--non-destructive-static-pe-byte-patching-and-save-patched-copy) | Non-destructive static PE byte patching and Save Patched Copy | Accepted |
| [ADR-041](#adr-041--pdata-function-boundaries-and-static-call-tree) | `.pdata` function boundaries and static call tree | Accepted |
| [ADR-040](#adr-040--local-pdb-symbol-loading-via-dbghelp) | Local PDB symbol loading via dbghelp | Accepted |
| [ADR-039](#adr-039--read-only-static-pe-file-target-mode) | Read-only static PE file Target mode | Accepted |
| [ADR-038](#adr-038--memory-mapped-hxsnap01-snapshot-streaming) | Memory-mapped HXSNAP01 snapshot streaming | Accepted |
| [ADR-037](#adr-037--hardware-aware-dynamic-limits-and-explicit-large-cap-confirmation) | Hardware-aware dynamic limits and explicit large-cap confirmation | Accepted |
| [ADR-036](#adr-036--x64-encoder-isa-completeness-for-general-reverse-engineering) | x64 encoder ISA completeness for general reverse engineering | Accepted |
| [ADR-035](#adr-035) | Standalone full-parity trainer with static deps and embedded runtime | Accepted |
| [ADR-034](#adr-034) | Function call tracer: observation-only detour, lock-free ring, bounded analysis | Accepted |
| [ADR-033](#adr-033) | Entity clustering from a seed is a read-only weighted field match | Accepted |
| [ADR-032](#adr-032) | Cheats carry optional version records; health is read-only validation | Accepted |
| [ADR-031](#adr-031) | Snapshots are read-only captures with chunked semantic diffs | Accepted |
| [ADR-030](#adr-030) | One shared theme/font module serves the Studio and exported trainers | Accepted |
| [ADR-029](#adr-029) | Expert cave admission tolerates a vendor-shaped PE section table | Accepted |
| [ADR-028](#adr-028) | Entity offsets come from hit context and snapshot diff, not a stepper | Accepted (deferred) |
| [ADR-027](#adr-027) | Exported trainers defer Lua; automated logic uses admitted code caves | Superseded by ADR-035 |
| [ADR-026](#adr-026) | Find Writes captures full hit context and a bounded stack window | Accepted |
| [ADR-025](#adr-025) | Expert cave admission uses a decoded stack/flag effect model | Accepted |
| [ADR-024](#adr-024) | Mutable Lua hooks are opt-in and separate from observation | Accepted |
| [ADR-023](#adr-023) | Defer the interactive debugger, caller discovery and decompiler | Accepted (deferred) |
| [ADR-022](#adr-022) | Widen the certified cave publisher with an effect model | Superseded by ADR-025 |
| [ADR-021](#adr-021) | No third-party product names in user-facing content | Accepted |
| [ADR-020](#adr-020) | Keep the project map live, not hand-maintained | Accepted |
| [ADR-019](#adr-019) | Lua trainer cheats stay Studio-only | Superseded by ADR-035 |
| [ADR-018](#adr-018) | XREF notes are module+RVA annotations, not a discovery engine | Accepted |
| [ADR-017](#adr-017) | Raw detour is the exported "trust-the-author" path | Accepted |
| [ADR-016](#adr-016) | Widen the encoder, keep cave publication narrow | Accepted |
| [ADR-015](#adr-015) | Use Zydis for decode and a local encoder for emit | Accepted |
| [ADR-014](#adr-014) | Near trampolines must be granularity-aligned | Accepted |
| [ADR-013](#adr-013) | Verified publisher is fail-closed | Accepted |
| [ADR-012](#adr-012) | Reject N8/N9/N10 detach mitigations; certify by feature scope | Accepted |
| [ADR-011](#adr-011) | Defer trampoline slot reclamation | Accepted |
| [ADR-010](#adr-010) | IPC request line may be 1 MiB; reject oversize | Accepted |
| [ADR-009](#adr-009) | Keep large module snapshots off the stack | Accepted |
| [ADR-008](#adr-008) | Golden struct header is LF and byte-compared | Accepted |
| [ADR-007](#adr-007) | Lua memory is budgeted and auditable | Accepted |
| [ADR-006](#adr-006) | Sandbox removes os/io/debug and rejects bytecode | Accepted |
| [ADR-005](#adr-005) | CI tests run RelWithDebInfo | Accepted |
| [ADR-004](#adr-004) | Find Writes is opt-in and feature-scoped | Accepted |
| [ADR-003](#adr-003) | Lua hooks are observational; force-return is integer-only | Accepted |
| [ADR-002](#adr-002) | Cave publication admits only a proven leaf body | Superseded in part by ADR-025 |
| [ADR-001](#adr-001) | One core, two programs: Studio and injected runtime | Accepted |

---

<a id="adr-066"></a>
## ADR-066 — Four-tier Pro-Ultra `.CT` engine: proven byte patches, parent-stack resolution, bounded Lua AOB mining, and live batch validator
- **Date:** 2026-12-27 · **Status:** Accepted (extends ADR-043 and ADR-065)
- **Decision:** Upgrade `tool/ct_import.hpp`, `tool/ct_import.cpp`, `tool/app_state.hpp`, `tool/app.cpp`, and `tool/ui_trainer.cpp` into a bounded, fail-closed 4-tier `.CT` engine with zero auto-execution:
  1. **Tier 1C (Proven Non-NOP Byte Patches):** Admit pure non-NOP byte patches (`db EB 14`, `sym+off: db 90 90`) ONLY when `[DISABLE]` proves exact equal-length original bytes at the exact same offset (`1..32` bytes, zero `{$lua}`, zero `alloc`, single AOB). Import as certified `Kind 2 (Auto Asm)` rows with `assert(hx_patch+off, origBytes)` + exact byte undo, always sanitized OFF.
  2. **Tier 2 (Recursive Parent-Stack + Clean Symbol Routing):** Walk nested `<CheatEntry>` elements recursively (depth cap 32) and resolve explicit relative child addresses (`+4`, `+0x10`, `-8`) against the nearest non-group parent without leaking `<GroupHeader>1</GroupHeader>` addresses to unrelated children. Require quotes or an explicit extension (`.exe`/`.dll`) for unquoted `module+RVA` so dotless script symbols (`pPlayer+0x8`) route cleanly to Symbol Structs instead of fake unresolved module rows.
  3. **Tier 3 (Bounded Linear Lua AOB Mining, Zero Regex):** Scan `<AssemblerScript>` `{$lua}` blocks and top-level `<LuaScript>` (256 KiB per script, 2 MiB total Lua cap) with a single-pass linear parser that strips Lua `--` / `--[[...]]` comments, handles long-bracket `[==[...]==]` strings, normalizes wildcards (`?`, `??`, `*`, `**`, `x`, `xx` -> `??`), requires >=6 bytes (>=4 concrete), deduplicates, and never executes Lua.
  4. **Tier 4 (Off-UI-Thread Live Batch Validator + Zydis 1-Click Promotion):** Provide `Check All on Target` on a cancellable background thread (`UNIQUE` / `AMBIG` / `MISSING`), persistent `CT Summary (N)` reopen + clear controls, Zydis `+NOP` (exact decoded instruction length + `#VERSION` capture, OFF), Zydis `+Capture` register-picker modal (`rax` via `ctx.rax` with `{mutate=true}` observational read, or `rcx`/`rdx`/`r8`/`r9`, generating `umf.capture_ptr(sym, reg)`, OFF), verified `umf.aob()` `+Lua` (OFF), and read-only Zydis `Migrate` on `MISSING` blueprints.

<a id="adr-065"></a>
## ADR-065 — Two-tier `.CT` AOB-NOP auto-import and read-only AOB/symbol blueprint extractor
- **Date:** 2026-12-27 · **Status:** Accepted (extends ADR-043)
- **Decision:** Extend `tool/ct_import.hpp`, `tool/ct_import.cpp`, and `tool/ui_trainer.cpp` with a bounded, fail-closed 2-tier extractor for external `.CT` tables (capped at 256 KiB per script, 512 AOB-NOPs, 512 deduplicated blueprints, 1024 symbol fields):
  1. **Tier 1 (Pure AOB-NOP Auto-Import):** Strips `//` and `/* */` comments safely, allows harmless directives (`registersymbol`, `label`, `assert`, `define`, `fullaccess`), refuses `{$lua}`, `alloc`/`globalalloc`, branches, non-NOP bytes, and `sym+offset:` patches; imports pure offset-0 `nop`/`db 90` scripts as native HexForge `Kind 1 (AOB NOP)` Trainer rows **always sanitized OFF**.
  2. **Tier 2A (Deduplicated AOB Blueprints):** Normalizes wildcards (`?`, `??`, `*`, `**`, `x`, `xx` -> `??`) and extracts unique `aobscanmodule` / `aobscan` / `aobscanregion` sites with 1-click **Scan**, unique-match **Disasm**, and **+Lua Hook (OFF)** generating verified `umf.aob("<pattern>", "<module>")` + `umf.hook` + `umf.unhook`.
  3. **Tier 2B (Dynamic Symbol Struct Fields):** Extracts script-registered symbol fields (`player_ptr`, `[player_ptr]+C`, `<Offsets>`) grouped by symbol name with 1-click **Load into Struct** for the Struct Dissector.

<a id="adr-064"></a>
## ADR-064 — DirectX 12 in-game overlay backend with zero `d3d12.dll` static import and per-swapchain table
- **Date:** 2026-12-26 · **Status:** Accepted
- **Decision:** Add a self-contained Dear ImGui `ImDrawData*` -> DirectX 12 renderer (`src/overlay/umf_overlay_dx12.hpp`, `src/overlay/umf_overlay_dx12.cpp`) routed seamlessly from the shared DXGI `Present` / `ResizeBuffers` vtable hooks (`src/overlay/umf_overlay_dx11.cpp`). Never statically link `d3d12.lib` — resolve `D3D12SerializeRootSignature` dynamically from `GetModuleHandleW(L"d3d12.dll")` so DX11-only targets never load `d3d12.dll` and Agility SDK (`D3D12Core.dll`) targets use their own live `ID3D12Device`. Maintain a bounded per-swapchain table (up to 8 `IDXGISwapChain3*` slots) with per-backbuffer `FrameCtx` upload VB/IB rings (grown only after bounded 500 ms fence wait, preventing `OBJECT_DELETED_WHILE_STILL_IN_USE`), explicit `PRESENT -> RENDER_TARGET -> PRESENT` barriers, dynamic backbuffer `DXGI_FORMAT` matching (HDR/10-bit/sRGB), verified queue binding (exact registration or live-device `ExecuteCommandLists` vtable capture preferring the most recently submitted `DIRECT` queue on the swapchain's exact device; fail-closed on unverified queues), and full Stage A/B quiesce + vtable page-protection restoration. Verified headlessly on WARP in `tests/test_overlay_dx12.cpp`.

<a id="adr-063"></a>
## ADR-063 — Watch 10 Hz sparklines and 1-click Promote to Trainer Option
- **Date:** 2026-12-25 · **Status:** Accepted
- **Decision:** Add a zero-allocation 60-sample 10 Hz sparkline column (`ImGui::PlotLines`, capped at 64 watch rows) to `tool/ui_watch.cpp` and a `+Promote` button + modal in `Find Writes` (`tool/app.cpp`) that converts a writer site into a categorized Trainer option (`AOB NOP`, `Lua Multiplier < val >`, or `Lua Capture Ptr APPLY`) always inserted sanitized OFF.

<a id="adr-062"></a>
## ADR-062 — One-click Split Player vs Enemy offset finder and team hook codegen
- **Date:** 2026-12-25 · **Status:** Accepted
- **Decision:** Add `tool/entity_split.hpp` and `tool/entity_split.cpp` providing strictly read-only Player-vs-Enemy discriminator ranking (aligned vtable/u64 + int32 exact splits) and team-checked Lua hook generation (God Mode / Damage Multiplier / One-Hit Kill) surfaced in `tool/ui_struct.cpp`.

<a id="adr-061"></a>
## ADR-061 — In-game transient HUD toasts and live `< val >` overlay steppers
- **Date:** 2026-12-25 · **Status:** Accepted
- **Decision:** Extend `src/overlay/umf_overlay_model.h`, `src/overlay/umf_overlay_model.c`, `src/overlay/umf_overlay_dx11.cpp`, `src/ipc/umf_ipc.c`, and `tool/trainer_runner.cpp` with a bounded 4-slot SRWLOCK-guarded 1.8s non-interactive HUD toast ring (visible even when `Insert` hides the main overlay panel) and live in-overlay `< val >` steppers mutating `umf_param_set` directly.

<a id="adr-060"></a>
## ADR-060 — Categorized 2-column trainer grid and honest Pre-Flight Readiness Audit
- **Date:** 2026-12-25 · **Status:** Accepted
- **Decision:** Add `hx::split_cheat_category` (parsing `[Category] Name` into deterministic first-seen section dividers in `tool/trainer_runner.cpp`) and `hx::audit_trainer_readiness` in `tool/trainer.hpp` and `tool/trainer.cpp`, surfaced in `tool/ui_trainer.cpp` Export Preparation with honest offline reporting (`"unchecked (not attached)"`), empty Lua DISABLE warnings, duplicate hotkey detection, and raw-address advisories.

<a id="adr-059"></a>
## ADR-059 — Pointer Scanner 2 `.ptrmap` compare modal with deviation slider and module filter
- **Date:** 2026-12-25 · **Status:** Accepted
- **Decision:** Wire `Compare maps...` in `tool/app.cpp` (Pointer Scan tab) reusing `HEXPTR1` `.ptrmap` files and `hx::compare_pointer_maps` with a 0..256 B deviation slider, module-only filter, live preview, and one-click `Apply to Results`.

<a id="adr-058"></a>
## ADR-058 — Multi-client concurrent named pipe (max 4) with overlay ownership handoff
- **Date:** 2026-12-25 · **Status:** Accepted
- **Decision:** Refactor `src/ipc/umf_ipc.c` to support up to `UMF_IPC_MAX_CLIENTS = 4` concurrent pipe clients (enabling Studio + exported Trainer to share one injected runtime without double-injecting), with strict lock ordering (`g_dispatch_lock` -> `g_clients_lock` -> `client->write_lock`; `g_dispatch_lock` always before `umf_lua_exec_lock`), overlay ownership handoff (`handoffPreserved:true` on non-owner disable), and atomic `active_clients > 1` refusal inside `runtimeUnload`.

<a id="adr-057"></a>
## ADR-057 — Headless read-only CLI (`hexforge_cli.exe`; `--mcp` removed in v2.6.0)
- **Date:** 2026-12-25 · **Status:** Accepted (updated in v2.6.0)
- **Decision:** Ship `hexforge_cli.exe` (`tool/cli_main.cpp`) as a strictly read-only, pure scriptable JSON CLI (`pe-info`, `disasm`, `strings`, `imports`, `build-aob`, `migrate-aob`, `snapshot-diff`) with defined exit codes (0 ok, 1 error/refusal, 2 usage). In v2.6.0 the experimental `--mcp` stdio server was removed to keep the CLI zero-AI and strictly scriptable; zero write/patch/inject tools exist.

<a id="adr-056"></a>
## ADR-056 — Pointer Scanner 2 multi-map compare and bounded Region Timeline
- **Date:** 2026-12-25 · **Status:** Accepted
- **Decision:** Add `hx::compare_pointer_maps` (deviation tolerance + module filter) in `tool/trainer.cpp` and a bounded read-only `hx::RegionTimeline` (64 frames × 4 MiB max) plus normalized float (`0..1`) and small-enum (`0..20`) hard-logic discovery helpers (`tool/region_timeline.hpp`, `tool/region_timeline.cpp`) surfaced in the Struct Dissector.

<a id="adr-055"></a>
## ADR-055 — C3 Zydis-semantic AOB update migrator (unique-match-only)
- **Date:** 2026-12-25 · **Status:** Accepted
- **Decision:** Add `tool/aob_migrator.hpp` and `tool/aob_migrator.cpp` decoding recorded bytes with Zydis, wildcarding volatile 32-bit displacements and relative branch/call immediates (preserving opcodes and small struct offsets), and proposing an AOB update in `tool/ui_health.cpp` **only** when a unique (1-of-1) match exists with explicit user review.

<a id="adr-054"></a>
## ADR-054 — Parameterized standalone trainer controls and live runtime `umf.param` / `umf.capture_ptr`
- **Date:** 2026-12-25 · **Status:** Accepted
- **Decision:** Extend `.hexforge` (`#PARAM`, `#UPDATE_URL`) and `hexforge_trainer.exe` with 2-column grid layout, `Toggle`, `Apply + Value`, and `Stepper (< val >)` controls, `(!)` tooltips, optional WinHTTP `Check for update` (`tool/update_check.cpp`), `Insert` overlay hide/show, `Ctrl+Insert` (Trainer) / `Ctrl+Shift+Insert` (Studio) window-priority hotkeys, and a bounded thread-safe runtime parameter/pointer store (`umf.param`, `umf.set_param`, `umf.capture_ptr`, `umf.get_ptr`, IPC `setParam`/`getParam`/`getCapturedPtr`).

<a id="adr-053"></a>
## ADR-053 — Opt-in in-process VEH + DR0 Find Writes with permanent VEH and shared DR slot arbitration

- **Date:** 2026-12-23
- **Status:** Accepted
- **Context:** Hardware BP Find Writes (`DebugActiveProcess`) is exposed to the
  documented Windows debug-detach window (`STATUS_SINGLE_STEP`, LLVM PR #115712)
  under heavy thread churn. Replacing it naively with `DLL_THREAD_ATTACH` +
  `RemoveVectoredExceptionHandler` fails because `GetThreadContext` on the
  current thread returns an invalid context under the loader lock and removing
  a VEH while a `#DB` is kernel-queued recreates the same crash.
- **Decision:** Add an explicit **opt-in** in-process VEH + DR0 watch
  (`src/core/hooks/umf_veh_watch.c`, `include/umf/umf_dr_slots.h`) exposed via
  IPC (`vehWatchStart` / `vehWatchStop` / `vehWatchPoll`) while keeping
  Hardware BP as the default fallback:
  - Shared `DR0`–`DR3` slot-owner table between `umf_hwbp.c` and
    `umf_veh_watch.c`, plus shared DR7 length/RW encoding.
  - Dedicated 15 ms sweep worker tracking armed threads by `HANDLE` + `TID`,
    skipping self, saving/restoring exact per-thread `Dr0`/`Dr7` baselines,
    refusing threads with `(Dr7 & 3) != 0`, holding zero locks while suspended.
  - Permanent first-chance VEH registered once (zero locks/allocs/CRT in the
    handler; owns only `EXCEPTION_SINGLE_STEP` with `Dr6.B0` and owned DR0;
    captures exact post-instruction `Rip`, registers, `Xmm0..3`, and SEH-guarded
    4-qword `[Rsp]` stack snapshot into a 256-entry coalesced ring).
  - Stop restores baselines with readback verification and enters a bounded
    draining state; once a VEH has been registered in a target, Stage B DLL
    unload refuses cleanly (staying in Stage A until target exit).
  - Studio blocks concurrent code patches, trainer ticks, target switches, and
    de-inject while a VEH watch is active.
- **Consequences:** 40/40 tight-loop stress iterations survive with zero
  `STATUS_SINGLE_STEP` deaths and full hit-evidence parity. Short-lived threads
  created and destroyed within one 15 ms sweep interval may be missed; anti-tamper
  targets may detect DR0/VEH.
- **Alternatives:** `DLL_THREAD_ATTACH` arming (rejected: invalid context +
  loader lock); `RemoveVectoredExceptionHandler` on stop (rejected: late-`#DB`
  crash); hooking `NtCreateThreadEx` (deferred to its own ADR if ever needed).

---

<a id="adr-052"></a>
## ADR-052 — Fail-closed runtime deactivate (Stage A) and verified DLL unload (Stage B)

- **Date:** 2026-12-23
- **Status:** Accepted
- **Context:** Previously `umf_runtime.dll` stayed active in a target until
  process exit, keeping its DX11 overlay and IPC pipe alive. Naive
  `FreeLibraryAndExitThread` on unload is unsafe when hooks, raw Lua patches,
  in-flight `Present`/`WndProc` calls, Studio-owned retained caves (ADR-013),
  or an in-process VEH exist.
- **Decision:** Split `runtimeUnload` into a strict fail-closed armed gate
  (checking Studio patches/caves/scripts/watch/trace AND runtime hook registry,
  Lua hooks, speedhack, trace, HWBP hooks, `umf.nop` undo ring, and a new
  bounded ledger for `umf.detour`/`umf.protect`) followed by two stages:
  - **Stage A (always safe):** drain IPC response, stop IPC, destroy the Lua
    sandbox (`umf_lua_shutdown`), quiesce DX11 `Present`/`ResizeBuffers`/`WndProc`
    via an atomic in-flight counter (`umf_overlay_dx11_quiesce`), destroy the
    probe window/class, clear overlay rows, and stop the DLL watchdog.
  - **Stage B (verified unload):** run `FreeLibraryAndExitThread` (via
    `GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS)`) ONLY if zero
    armed state, zero Studio retained caves, zero VEH ever registered, zero
    in-flight overlay calls, zero active/pending trampoline slots, and zero
    other thread RIP inside the runtime image. Otherwise remain cleanly in
    Stage A and report honestly that the DLL remains mapped until target exit.
  Studio-owned retained caves are NEVER freed.
- **Consequences:** Operators can deactivate/unload the runtime and re-inject
  across sessions without crashing the target or violating ADR-013.
- **Alternatives:** Unconditional `FreeLibraryAndExitThread` (rejected: races
  in-flight `Present`/`WndProc` and violates ADR-013 / VEH lifetime safety).

---

<a id="adr-051"></a>
## ADR-051 — `.hxproj` session workspace with reference-only canonical files and hard freeze sanitization

- **Date:** 2026-12-23
- **Status:** Accepted
- **Context:** Operators analyzing multiple targets previously had to manually
  re-open per-tab files (`.hxx` annotations, `.hxs` struct layouts, `.hexforge`
  trainers, traces, and editor buffers) across sessions, and Static PE targets
  carried a `" [PE]"` suffix in `attachedName` that broke live-vs-static target
  identity matching.
- **Decision:** Add a tiny (`<= 1 MiB`), LF-only `HXPROJ1` manifest
  (`tool/project.hpp` and `tool/project.cpp`) that references canonical per-tab
  files (`.hxx`, struct `.hxs`, `.hexforge`, snapshots, traces, symbols) by
  type-tagged relative path and inlines only state with no standalone file
  (Auto Asm/Lua buffers, module+RVA disasm position, module+RVA watch entries,
  user note, theme slug). Parsing is staged and commits atomically;
  `sanitize_project_cheats` forces all cheat and watch `freeze` / runtime flags
  off on load and never triggers `luaRunOnConnect`. When a project is active,
  `xref_file` routes saves through the project's canonical `.hxx` path and
  suppresses attach auto-load overwrite. Static PE display labels are separated
  from canonical target exe names.
- **Consequences:** Switching between multi-game workspaces is atomic and
  isolated with zero cross-game xref drift, zero auto-enabled cheats, and all
  existing per-tab save/load workflows intact.
- **Alternatives:** Embedding `.hxx` / `.hxs` inside `.hxproj` (rejected:
  breaks the 1 MiB cap and creates two drifting sources of truth since label
  edits auto-save to `.hxx`).

---

<a id="adr-050"></a>
## ADR-050 — External symbol import (.map, Ghidra JSON, Il2CppDumper script.json)

- **Date:** 2026-12-22
- **Status:** Accepted
- **Context:** Shipping games and third-party binaries rarely ship local PDBs,
  yet operators routinely have symbols from MSVC `.map` files, Ghidra/IDA JSON
  exports, or engine metadata tools such as Il2CppDumper (`script.json`).
  Building engine-specific dumpers inside HexForge would add fragile version-
  coupled maintenance, whereas importing their symbol outputs is read-only and
  universal.
- **Decision:** Extend `SymbolStore` (`tool/symbol_store.hpp` and `tool/symbol_store.cpp`) with
  bounded, fail-closed loaders (`load_map_file`, `load_json_symbols`,
  `load_external_symbols`; 32 MiB file cap, 500,000 symbol cap) backed by
  sorted RVA tables and O(log N) binary search in `resolve()` (capped at 64 KiB
  displacement). Expose `Import symbols (.map/.json)...` in the Modules tab.
- **Consequences:** Imported symbols resolve inline as `[name+0xDisp]` across
  Disasm, Find Writes, Trace, and String/IAT XREFs in both live and Static PE
  modes, with zero target writes and zero engine-dumper debt.
- **Alternatives:** Embedding Unity/Unreal engine dumpers in HexForge
  (rejected: breaks per engine minor version and expands scope unnecessarily).

---

<a id="adr-049"></a>
## ADR-049 — FF 15 / FF 25 indirect-call XREFs for IAT imports

- **Date:** 2026-12-22
- **Status:** Accepted
- **Context:** ADR-041's `.pdata` call graph only follows direct `E8`/`E9`
  `rel32` calls and misses `CALL/JMP qword ptr [rip+disp32]` (`FF 15`/`FF 25`),
  which is how x64 binaries invoke every Win32/CRT IAT import.
- **Decision:** Add read-only `find_indirect_callers` in `tool/call_graph.cpp`
  that walks `.pdata` functions (with an executable-section fallback for PE32)
  using a fast `FF 15`/`FF 25` `disp32` prefilter followed by full Zydis
  instruction-boundary decode verifying `ZydisCalcAbsoluteAddress == iatSlotAddr`.
  Wire directly to `Callers` / `Show callers of this import` on every row of the
  Modules `Imports` sub-tab, with one-click jump to Disasm.
- **Consequences:** Operators can go from `Modules -> Imports -> Callers -> Disasm`
  in one click on both live processes and Static PE images, with zero target
  writes and zero false positives from immediates. Register-indirect calls
  (`call rax`) remain dynamically resolved.
- **Alternatives:** Extending `find_callers` to resolve every indirect call
  unconditionally during 2-hop tree builds (rejected: keeps call-tree latency
  bounded; IAT callers are queried on demand per import slot).

---

<a id="adr-048"></a>
## ADR-048 — Read-only PE Import Table (IAT) enumeration

- **Date:** 2026-12-22
- **Status:** Accepted
- **Context:** Modules previously listed only exports (`IMAGE_DIRECTORY_ENTRY_EXPORT`),
  leaving operators unable to inspect which Win32/CRT DLLs and APIs a module
  imports or locate their IAT slots without opening an external PE viewer.
- **Decision:** Add `enumerate_module_imports` in `tool/call_graph.cpp` to parse
  `IMAGE_DIRECTORY_ENTRY_IMPORT` (both PE32 and PE32+, ILT/IAT thunk walk,
  named and ordinal imports, bounded to 512 DLL descriptors and 32,768 imports),
  capturing each entry's DLL name, function/ordinal, IAT slot RVA/VA, and live
  resolved pointer (when attached to a live process). Expose in the Modules
  tab's `Imports` sub-tab.
- **Consequences:** Works identically in live-target and Static PE modes with
  zero writes and zero new dependencies. Delay-loaded imports and dynamically
  hashed `GetProcAddress` imports are not enumerated by the standard IAT table.
- **Alternatives:** Calling `dbghelp` or external PE libraries (rejected:
  unnecessary dependency; direct bounded `Target::read` works uniformly across
  live and Static PE targets).

---

<a id="adr-047"></a>
## ADR-047 — Module string discovery and RIP-relative string XREFs

- **Date:** 2026-12-22
- **Status:** Accepted
- **Context:** Searching for a string literal and jumping to the code that
  references it is the primary entry point for both game and Windows binary
  analysis. Scanner could find strings, and `.pdata` call graph could find
  code-to-code callers, but there was no way to list a module's strings and
  resolve RIP-relative `LEA` references from code into `.rdata`/`.data`.
- **Decision:** Add read-only `enumerate_module_strings` (UTF-8/ASCII and
  UTF-16LE across readable non-executable PE sections, bounded to 64 MiB and
  65,536 strings, cancellable) and `find_string_xrefs` (fast `disp32` prefilter
  followed by Zydis instruction-boundary decode checking `ZYDIS_REGISTER_RIP`
  memory operands against `stringAddr` over `.pdata` functions, with an
  executable-section fallback for PE32/stripped modules). Expose under the
  Modules tab's `Strings` sub-tab with right-click `Show references` and
  one-click jump to Disasm.
- **Consequences:** Works identically in live-target and Static PE modes with
  zero target writes, zero new dependencies, and zero impact on fail-closed
  patch invariants. Indirect/computed string tables (jump tables, encrypted
  strings) are not resolved statically.
- **Alternatives:** Raw byte scan for `48 8D` without Zydis (rejected: false
  positives from immediates and missed non-`LEA` RIP-relative memory operands);
  building a full static analysis database (rejected: out of scope).

---

<a id="adr-026"></a>
## ADR-026 — Find Writes captures full hit context and a bounded stack window

- **Date:** 2026-12-15
- **Status:** Accepted
- **Context:** A hit used to surface only RIP, thread and count in the UI even
  though the controller already requested `CONTEXT_FULL` for its ownership
  checks. Without registers and stack, an entity pointer cannot be identified
  and the operator must guess.
- **Decision:** Keep the full register context on every hit and add a bounded
  four-qword snapshot at `RSP`, read while the thread is stopped by the debug
  event. The read is optional (`read_process` op); a model or a failed read
  reports zero stack words instead of refusing the hit. The Find Writes table
  shows RCX/RDX/R8/R9, the low 64 bits of XMM0–3, RSP and the four stack words,
  and a right-click menu opens Hex or Struct at `[reg+offset]`.
- **Consequences:** Entity discovery takes one hit instead of a manual address
  copy. The snapshot adds one bounded remote read per hit; it never changes the
  hit validity or the register evidence. XMM4–15 and full 128-bit lanes remain
  stored in the context but are not displayed yet.
- **Alternatives:** Read the stack later from the UI (rejected: memory can change
  after the thread resumes); widen XMM display now (deferred: the low lanes cover
  the common float argument case and the full context is already retained).

---

<a id="adr-025"></a>
## ADR-025 — Expert cave admission uses a decoded stack/flag effect model

- **Date:** 2026-12-15
- **Status:** Accepted
- **Context:** ADR-002 admitted one 10-byte leaf body, which blocked multi-
  instruction float/conditional logic. The encoder already emits SSE, integer
  arithmetic, conditional branches and calls, and `replace_instructions` already
  had a flag/stack model. The missing piece was an admission proof for a cave
  body, not more encoding.
- **Decision:** `analyze_cave_body` decodes the whole body and requires: every
  instruction decodes; RSP has the same value at the terminal jump as at entry;
  the terminal instruction is a direct jump to the exact continuation; every
  other direct branch lands inside the body or on the continuation; no
  `ret`/`leave`/`enter`/interrupt/halt; and no RIP-relative memory operand. It
  reports flag writes, calls, internal branches and a `pushfq`/`popfq` wrapper.
  `verify_cave_body` admits the body under an explicit Expert acknowledgement;
  without it, a body that writes flags, calls, or branches internally is refused.
  The structural checks are never bypassed, including in Expert mode. The leaf
  body remains the default and still passes without acknowledgement.
- **Consequences:** Auto Asm can publish conditional/float logic that keeps the
  stack balanced and returns to the continuation. The live code-write probe
  proves a flag-writing body is refused by default, admitted under Expert, runs
  in a threaded child (returns the expected value), produces zero bad results and
  disables to the exact original bytes. Calls are admitted only under Expert and
  only when the cave itself has no return; the callee's ABI is the author's
  responsibility. The publish check is not re-derived on undo, but the cave is
  retained immutable and the entry undo restores exact bytes.
- **Alternatives:** Keep leaf-only (rejected: blocks the target workflow); allow
  any body under Expert (rejected: structural corruption is not a policy choice);
  require a full control-flow graph before allowing branches (deferred; direct
  branches are resolved and bounded, indirect branches are refused).

---

<a id="adr-021"></a>
## ADR-021 — No third-party product names in user-facing content

- **Date:** 2026-12-15
- **Status:** Accepted
- **Context:** Documentation, UI copy and code comments accumulated comparisons
  to other tools by name. The product must stand on its own vocabulary and must
  not imply affiliation, endorsement or parity with a named third party.
- **Decision:** New user-facing text, docs, comments and test descriptions use
  neutral terms ("auto-assembler script", "reference trainer suite", "external
  disassembler", "struct layout tool"). No new occurrence of a third-party
  product name is added. Existing occurrences are removed when the surrounding
  file is touched, and a dedicated cleanup may remove the rest.
- **Consequences:** Slightly longer prose in exchange for brand neutrality. No
  behavior change. Tests must not assert on third-party names.
- **Alternatives:** Keep names for familiarity (rejected: brand and legal risk);
  purge everything in one sweep (deferred: a large mechanical diff that would
  obscure functional commits).

---

<a id="adr-020"></a>
## ADR-020 — Keep the project map live, not hand-maintained

- **Date:** 2026-12-15
- **Status:** Accepted
- **Context:** Hand-written architecture notes go stale as files move. A stale
  map is worse than no map because it sends a new session to the wrong place.
- **Decision:** `docs/ARCHITECTURE.md` owns a generated file-tree block and
  `docs/SYMBOLS.md` is generated by `tools/gen_index.py`. `tools/update_map.ps1`
  regenerates both, verifies that every referenced path exists and every local
  Markdown link resolves, and exits non-zero in `--check` mode when the
  checked-in output differs. CI runs the check.
- **Consequences:** Contributors run one command after moving a file. Generated
  sections must not be edited by hand. The check is deterministic and offline.
- **Alternatives:** A wiki (rejected: drifts and is not reviewed with code); a
  full documentation generator dependency (rejected: overkill for this tree).

---

<a id="adr-019"></a>
## ADR-019 — Lua trainer cheats stay Studio-only

- **Date:** 2026-12-05
- **Status:** Superseded by ADR-035
- **Context:** Trainer cheat kind 5 runs an arbitrary Lua chunk. The standalone
  runner has no injected runtime, no sandbox, and no IPC server.
- **Decision:** Kind 5 is executed only by the Studio. The runner skips it and
  labels it "Studio only". Complex exported logic uses kind 4 (raw detour), which
  embeds code and an AOB location in the document.
- **Consequences:** A trainer that needs Lua cannot be exported yet. Exporting
  must not silently run a partial script. Revisit only if kind 4 cannot express
  a required behavior, and record a new ADR.
- **Alternatives:** Embed the Lua VM in the runner (deferred: a second sandbox,
  allocator and lifecycle to secure); translate Lua to code (rejected: unsound).

---

<a id="adr-018"></a>
## ADR-018 — XREF notes are module+RVA annotations, not a discovery engine

- **Date:** 2026-12-02
- **Status:** Accepted
- **Context:** Labels and comments must survive ASLR and process restarts but must
  not be trusted after a rebuild.
- **Decision:** `XrefStore` keys entries by module name + RVA, records a build
  stamp per module, and marks a rebuilt module's entries stale instead of showing
  them as current. It stores author labels and comments only; it does not scan
  the image for callers or build a call graph.
- **Consequences:** Persistent annotations are safe across restarts. Automatic
  caller discovery and a class/vtable browser are still absent and are tracked as
  a separate capability (see ADR-023).
- **Alternatives:** Absolute addresses (rejected: break on ASLR); auto-discovery
  in the same store (rejected: mixes measured evidence with author intent).

---

<a id="adr-017"></a>
## ADR-017 — Raw detour is the exported "trust-the-author" path

- **Date:** 2026-12-04
- **Status:** Accepted
- **Context:** The certified publisher intentionally admits a narrow cave body.
  Some trainer authors need a patch the tool cannot prove safe.
- **Decision:** Trainer kind 4 embeds an assembly body plus an AOB location. It is
  applied through `replace_instructions(..., advanced=true)`: the site's whole
  instructions are replaced, a back-jump is appended, and the author's explicit
  acknowledgement is required before it can be enabled or exported. It keeps
  thread-stopped writes and exact byte undo.
- **Consequences:** Exported trainers can carry complex straight-line logic
  without Lua. The body has no labels, no relative branches and is assembled at
  address 0, so branchy logic must be expressed as a sequence that does not need
  them. This is an author-responsibility path, not a certified one.
- **Alternatives:** Loosen the certified publisher for everyone (rejected: one
  bad body would affect every user); no escape hatch (rejected: leaves complex
  trainer options impossible to export).

---

<a id="adr-016"></a>
## ADR-016 — Widen the encoder, keep cave publication narrow

- **Date:** 2026-12-02
- **Status:** Accepted
- **Context:** The reference workflow needs SSE, conditional branches and more
  integer forms, but the safety proof only covers a body that changes neither
  stack nor flags and returns to the exact continuation.
- **Decision:** Expand `src/mem/umf_asm.c` (integer, SIMD, setcc, bit-test forms)
  and verify every form by decode and execution tests. Keep cave publication on
  the proven leaf body. `replace_instructions` is the wider authoring path, and
  it wraps arbitrary code in `pushfq`/`popfq` and refuses an unbalanced stack in
  safe mode.
- **Consequences:** Authors can encode more logic than they can publish through
  the certified path. That gap is deliberate and is closed only by an effect
  model (ADR-025), not by removing checks.
- **Alternatives:** Publish whatever the encoder accepts (rejected: no effect
  proof); freeze the encoder (rejected: blocks legitimate research).

---

<a id="adr-015"></a>
## ADR-015 — Use Zydis for decode and a local encoder for emit

- **Date:** 2026-10-04
- **Status:** Accepted
- **Context:** The project needs instruction decoding for relocation and
  disassembly, and instruction emission for scripts and caves, without a
  vendored assembler.
- **Decision:** Use Zydis (vcpkg) for decoding and length measurement. Emit bytes
  with the dependency-free encoder in `include/umf/umf_asm.h`, covering a
  practical subset and refusing unknown forms with a clear message. Relative
  branches always encode as rel32 so a two-pass assembler has fixed sizes.
- **Consequences:** Every supported form is testable without a second library.
  Unsupported mnemonics fail closed instead of emitting wrong bytes. A future
  form must be added to the encoder and its decode/execute matrix.
- **Alternatives:** Vendor a full assembler (rejected: dependency, licence and
  size); use the OS disassembler (rejected: no encoder).

---

<a id="adr-014"></a>
## ADR-014 — Near trampolines must be granularity-aligned

- **Date:** 2026-12-14
- **Status:** Accepted
- **Context:** The proximity allocator walked page-aligned region ends and passed
  them to `VirtualAlloc`, which requires 64 KiB allocation granularity. On about
  one ASLR layout in five this returned `ERROR_INVALID_ADDRESS`, leaving the pool
  empty and cascading into hook failures.
- **Decision:** Align every candidate to allocation granularity and cap it to
  user space before calling `VirtualAlloc`.
- **Consequences:** Near allocation succeeds across layouts. The allocator is
  still proximity-first; a failed near allocation remains an error, not a silent
  far fallback.
- **Alternatives:** Retry with random addresses (rejected: nondeterministic);
  fall back to a far allocation (rejected: rel32 hooks cannot reach it).

---

<a id="adr-013"></a>
## ADR-013 — Verified publisher is fail-closed

- **Date:** 2026-12-02
- **Status:** Accepted
- **Context:** Early builds could write to private scratch pages and undo bytes
  the tool had not certified. A wrong write corrupts a live process.
- **Decision:** A patch origin must be inside a certified PE image with valid
  section, `.pdata` and function provenance. Code is written only while the
  target's threads are stopped, after an expected-byte recheck. Every patch
  snapshots exact original bytes. Published caves are retained until that exact
  process exits. Anything unproven is refused and nothing is written.
- **Consequences:** Some legacy NOP and uncertified byte-undo workflows are
  refused; the raw-detour path exists for authors who accept the risk. Tests
  assert the refusal paths, not just the success paths.
- **Alternatives:** Best-effort writes with a warning (rejected: converts a
  visible failure into silent corruption); free caves when a script is disabled
  (rejected: user-mode cannot prove no thread still executes them).

---

<a id="adr-012"></a>
## ADR-012 — Reject N8/N9/N10 detach mitigations; certify by feature scope

- **Date:** 2026-12-02
- **Status:** Accepted
- **Context:** Windows can deliver a queued owned `#DB` after the debugger
  detaches, terminating the target (`STATUS_SINGLE_STEP`). The pattern matches
  LLVM PR #115712 (merged 2024-11-15: detach must follow `ContinueDebugEvent` for
  the last event). Measured rate: 1/40 on an idle host, 5/40 under contention.
- **Decision:** Do not ship heuristic mitigations. Rejected after measurement:
  N8, a DR6 architectural-bit legality check (0/40); N9, quiesce gated on the
  sentinel's `EXIT_THREAD`; N10, a stopped-only re-read of every `armAttempted`
  record. Keep the pre-detach flush/quiesce as a fail-closed detector, not as a
  guarantee. Certify by feature scope: every non-watchpoint path is certified;
  Find Writes is opt-in with a measured warning.
- **Consequences:** Find Writes remains the only feature with this residual risk.
  No other feature may inherit the warning. A CI gate for this class must state
  host load or it is not meaningful.
- **Alternatives:** Silent retries and longer timeouts (rejected: hide an
  unclassified path); suspend-all-then-detach freeze (measured: regressed to
  3/40 versus the 1/40 anchor); removing Find Writes (rejected: it is a core
  discovery feature).

---

<a id="adr-011"></a>
## ADR-011 — Defer trampoline slot reclamation

- **Date:** 2026-10-04
- **Status:** Accepted
- **Context:** A thread can still be executing a trampoline when its hook is
  removed. Freeing or reusing the slot immediately is a use-after-free.
- **Decision:** Slots move `FREE -> ACTIVE -> PENDING_FREE -> GC -> FREE`.
  Release marks the slot pending instead of freeing it. The collector checks
  thread RIPs, waits for a timeout, and retries a bounded number of times before
  reclaiming. A slot owned by a live hook is never collected.
- **Consequences:** Memory is held longer than the hook lifetime. Reclamation is
  asynchronous, so a stress test must account for pending slots.
- **Alternatives:** Free on release (rejected: use-after-free); never reclaim
  (rejected: unbounded growth under reload).

---

<a id="adr-010"></a>
## ADR-010 — IPC request line may be 1 MiB; reject oversize

- **Date:** 2026-12-14
- **Status:** Accepted
- **Context:** A long Lua chunk was truncated at 8 KiB, so a stress script ran
  only its first sections and reported success on a prefix.
- **Decision:** `UMF_IPC_LINE_MAX` is 1 MiB for a full request line including the
  Lua code. The runtime sizes the chunk dynamically and refuses an oversize
  request instead of executing a truncated prefix. Responses remain bounded at
  64 KiB.
- **Consequences:** Whole-process scripts fit. The transport allocates the line
  buffer per connection, not per request. Truncation must remain impossible by
  construction, not by convention.
- **Alternatives:** Raise the old fixed chunk (rejected: still truncates);
  stream a chunk in pieces (deferred: more protocol state for little gain).

---

<a id="adr-009"></a>
## ADR-009 — Keep large module snapshots off the stack

- **Date:** 2026-12-14
- **Status:** Accepted
- **Context:** Two 4,096-entry `HMODULE` snapshots (64 KiB) lived on the stack.
  A deep `DebugWatch::start -> reserve_debugger -> modules` call chain left about
  63 KiB of stack and produced `0xC00000FD`.
- **Decision:** Keep module enumeration snapshots on the heap and keep `App` and
  other large state out of deep stack frames. The UI-stack fixture asserts that
  the path returns without exhausting the caller's stack.
- **Consequences:** Debugger attach works in deep call chains. Allocation failure
  at that point must be handled as a normal refusal.
- **Alternatives:** Raise the thread stack (rejected: hides the growth); split the
  call chain only (rejected: any new caller can recreate it).

---

<a id="adr-008"></a>
## ADR-008 — Golden struct header is LF and byte-compared

- **Date:** 2026-12-09
- **Status:** Accepted
- **Context:** The struct codegen emits a header that is compiled as proof. A
  checkout with CRLF made a byte comparison fail even though the content was
  correct.
- **Decision:** Force `tests/generated/player_sample_golden.h` to LF in
  `.gitattributes`, keep the generator's output LF, and compare bytes each run.
  `HX_WRITE_GOLDEN` regenerates the file intentionally.
- **Consequences:** The check is deterministic across platforms and editors. A
  generator change is an explicit golden update, never a silent rewrite.
- **Alternatives:** Compare normalized lines (rejected: weakens the proof);
  exclude the file from version control (rejected: the compile proof needs it).

---

<a id="adr-007"></a>
## ADR-007 — Lua memory is budgeted and auditable

- **Date:** 2026-10-06
- **Status:** Accepted
- **Context:** A script must not exhaust the target's address space or make
  memory accounting unverifiable.
- **Decision:** The sandbox installs a custom allocator with a 64 MiB limit.
  Fresh allocations ignore Lua's type-tag `osize`; shrink never fails; an
  over-budget grow is refused and leaves the counter unchanged. Accounting is
  exposed for tests (`umf_lua_bytes_in_use`) and self-tested.
- **Consequences:** A script that exceeds the budget fails cleanly. The limit is
  per state, not global, so a reload gets a fresh budget after the old state is
  destroyed.
- **Alternatives:** Rely on the OS allocator (rejected: no bound, no
  accounting); a lower limit (rejected: large scans and tables need headroom).

---

<a id="adr-006"></a>
## ADR-006 — Sandbox removes os/io/debug and rejects bytecode

- **Date:** 2026-10-06
- **Status:** Accepted
- **Context:** Mods are untrusted input. A mod that can touch the filesystem,
  load bytecode or reach the C debug API defeats the sandbox.
- **Decision:** Remove `os`, `io`, `debug`, `package`, `ffi`, `coroutine`,
  `load`, `loadstring`, `loadfile` and `dofile`; replace raw table access with
  protected-key versions; load text only (`"t"` mode rejects precompiled
  bytecode); cap each call at 100M instructions.
- **Consequences:** A mod cannot escape the VM through a standard library. Any
  new library registration must be checked against the forbidden set by a test.
  Scripts must ship source, not compiled bytecode.
- **Alternatives:** Blacklist only `os.execute` (rejected: incomplete); allow
  bytecode (rejected: it bypasses text-only validation).

---

<a id="adr-005"></a>
## ADR-005 — CI tests run RelWithDebInfo

- **Date:** 2026-12-07
- **Status:** Accepted
- **Context:** Debug binaries need the non-redistributable Debug CRT
  (`msvcp140d`/`ucrtbased`), which is not reliably present on a hosted runner.
- **Decision:** Configure and test in RelWithDebInfo on a pinned `windows-2022`
  runner, with vcpkg applocal disabled and the two third-party runtime DLLs
  staged deterministically before the tests.
- **Consequences:** CI links the release CRT already present in System32. Local
  Debug builds remain the fast inner loop. A missing staged DLL fails loudly.
- **Alternatives:** Install the Debug CRT (rejected: fragile and slower); test in
  Release (rejected: no symbols for diagnostics).

---

<a id="adr-004"></a>
## ADR-004 — Find Writes is opt-in and feature-scoped

- **Date:** 2026-12-02
- **Status:** Accepted
- **Context:** The hardware-watchpoint debugger inherits the Windows detach
  window described in ADR-012. The risk is real but confined to that feature.
- **Decision:** Arm Find Writes only after the operator acknowledges a measured
  warning. Do not present the feature as safe and do not cite the non-watchpoint
  certification as permission for it. Keep the read-watch mode available
  (DR7 RW=3); label the checkbox by intent, not by a hidden default.
- **Consequences:** Find Writes can still terminate a target under churn; the
  operator accepted that. Every other feature stays certified.
- **Alternatives:** Remove the feature (rejected: it is the primary way to find
  the writing instruction); hide the warning (rejected: dishonest).

---

<a id="adr-003"></a>
## ADR-003 — Lua hooks are observational; force-return is integer-only

- **Date:** 2026-12-05
- **Status:** Accepted
- **Context:** A Lua callback runs inside a generated stub. Letting arbitrary
  script code mutate the interrupted register state before the original
  instruction executes is a large safety and correctness surface.
- **Decision:** The detour stub saves volatile GP registers, XMM0–5 and flags,
  calls the dispatcher, restores every saved value, then jumps to the trampoline.
  The callback observes `rcx/rdx/r8/r9` and the low 64 bits of XMM0–3 and may
  return an integer. `force_return` (entry-only) returns that integer in RAX and
  skips the original. Mutation of arguments, XMM or flags is not exposed.
- **Consequences:** Hooks can log, inspect and decide whether to skip a function
  entry, but cannot edit a float argument or a return value in XMM0. Closing that
  gap is tracked as ADR-024 and must be opt-in, never the default.
- **Alternatives:** Make the detour mutable immediately (deferred: changes the
  safety contract and the stub); remove force-return (rejected: it is useful for
  entry-level toggles).

---

<a id="adr-002"></a>
## ADR-002 — Cave publication admits only a proven leaf body

- **Date:** 2026-12-02
- **Status:** Accepted
- **Context:** A published cave runs arbitrary bytes in the target. The tool can
  prove a very small body changes neither the stack nor the flags and returns to
  the exact continuation; it cannot yet prove that for arbitrary code.
- **Decision:** The Auto Asm publish path admits only the 10-byte
  `mov eax, imm32; jmp rel32` body whose jump lands on the exact continuation.
  The patch-admission certificate also has three leaf templates
  (`mov eax, imm32; ret`, the 10-byte form, and a 25-byte poll form). Everything
  else is refused with an explicit message. The wider authoring paths
  (`replace_instructions`, raw detour) are separate and carry their own checks or
  an explicit acknowledgement. Widening the certified path is governed by
  ADR-025.
- **Consequences:** Multi-instruction cave logic through the certified path is
  blocked by default until the Expert acknowledgement is given. The refusal is a
  safety property, not an unfinished encoder. ADR-025 defines the widened path.
- **Alternatives:** Admit any assembled body (rejected: no stack/flag proof);
  allow an undocumented override (rejected: becomes the default in practice).

---

<a id="adr-001"></a>
## ADR-001 — One core, two programs: Studio and injected runtime

- **Date:** 2026-10-04
- **Status:** Accepted
- **Context:** Scanning and patch authoring are best done in a desktop UI, while
  hooks, the overlay and per-frame Lua must run inside the target.
- **Decision:** Ship `hexforge_tool.exe` (Studio: ImGui/DX11, scanner,
  disassembler, patch authoring, trainer export) and `umf_runtime.dll` (injected:
  Lua sandbox, hook/trampoline engine, overlay, IPC server). They communicate
  over a named-pipe JSON-RPC protocol. Shared pure logic lives in headers so both
  sides and the tests compile the same code.
- **Consequences:** The Studio never needs to execute target code in its own
  process. The runtime can be reloaded independently. The pipe is a security
  boundary and must validate every request.
- **Alternatives:** A single injected UI (rejected: larger attack surface and
  harder debugging); a single external process with remote threads (rejected:
  unsafe and fragile).

---

<a id="adr-022"></a>
## ADR-022 — Widen the certified cave publisher with an effect model (superseded)

- **Date:** 2026-12-15
- **Status:** Superseded by ADR-025
- **Context:** ADR-002 blocks multi-instruction logic. The runtime already has a
  prologue relocator, near trampoline pool and unwind registration; the encoder
  already supports SSE, conditional branches and calls.
- **Decision (proposed):** Add an Expert-acknowledged publish path that decodes
  the cave body, computes stack/flag effects, relocates the original site
  through the existing trampoline engine, and admits only bodies whose terminal
  control transfer returns to the exact continuation. Keep the leaf path as the
  default and keep every fail-closed invariant.
- **Consequences:** Complex float/conditional cheats become publishable without
  weakening the default. The certificate must record the effect verdict so undo
  re-checks it.
- **Alternatives:** Permanently leaf-only (rejected: blocks the target use case);
  publish without an effect model (rejected: unsafe).

---

<a id="adr-023"></a>
## ADR-023 — Defer the interactive debugger, caller discovery and decompiler

- **Date:** 2026-12-15
- **Status:** Accepted (deferred)
- **Context:** The target workflow needs entity offsets and code logic, not
  necessarily a full stepping debugger or a decompiler.
- **Decision:** Do not start an interactive stepper, call-graph discovery, RTTI
  browser or decompiler now. Invest first in cave publication, hit context and
  mutable hooks. Revisit when those are in and a concrete workflow still needs
  stepping or caller lists.
- **Consequences:** Some analysis remains manual. The tool stays focused and the
  safety surface does not grow. This entry is the reason, not an oversight.
- **Alternatives:** Build a stepper first (rejected: lower marginal value for the
  stated goal); never build one (not decided; deferred).

---

<a id="adr-024"></a>
## ADR-024 — Mutable Lua hooks are opt-in and separate from observation

- **Date:** 2026-12-15
- **Status:** Accepted
- **Context:** ADR-003 keeps Lua hooks observational. A float-based damage or
  recoil cheat needs to write an XMM argument and skip the original, and a
  per-hook teardown is needed for scripts that toggle one cheat at runtime.
- **Decision:** A hook opts in with `{ mutate = true }`; the default remains the
  observed detour. A mutable hook installs a separate stub and dispatches a
  wider argument block. The callback receives the four register arguments
  first, so the `ctx` table is the **fifth** argument:
  `function(rcx, rdx, r8, r9, ctx)`. `ctx` exposes `rcx/rdx/r8/r9`, `rax`,
  `flags`, `xmm0..5` (float), `xmm0d..5d` (double) and `xmm0_bits..5_bits`
  (raw low 64 bits) for reading and writing, plus `skip` (request) and
  `can_skip` (read-only capability). Only the low 64 bits of an XMM lane are
  overlaid; the upper lane is restored from the full save, so a float write
  cannot corrupt it. `skip` is honored only when `can_skip` is set — a proven
  function entry, or a site the operator explicitly allowed with
  `{ allow_any = true }`; elsewhere it is logged and ignored. Mutate and
  force-return stay separate modes. `umf.unhook(id)` removes one hook through
  the same three phases as state detach: unpublish under the exec lock, remove
  the chain entry and apply once, then release the stub slot only after the
  target bytes are verified restored. It returns true only after that check;
  otherwise the slot stays reserved for a late in-flight hit.
- **Consequences:** Existing scripts keep their behavior. New scripts must opt
  in, declare five parameters to reach `ctx`, and are responsible for the ABI
  they touch. `UmfLuaHookHit` reports `mutate` and `canSkip` so the Studio can
  show capability alongside hits. Tests cover read-only, write-args,
  skip-original, float mutation and per-hook unhook.
- **Alternatives:** Make every hook mutable (rejected: breaks the default
  safety contract); rely on raw detours for mutation (rejected: loses Lua
  ergonomics); make `ctx` the third argument (rejected: it would shadow a
  register argument and silently disable mutation).

---

<a id="adr-027"></a>
## ADR-027 — Exported trainers defer Lua; automated logic uses admitted code caves

- **Date:** 2026-12-15
- **Status:** Superseded by ADR-035
- **Context:** The standalone runner has no injected runtime, sandbox or IPC
  server, so ADR-019 keeps Lua cheat kind 5 Studio-only. The goal is a
  20-option trainer that runs without the Studio, and B1 now admits complex
  code-cave bodies under the existing Expert acknowledgement, while B3 covers
  in-Studio mutable logic. This entry records the export decision in light of
  those capabilities.
- **Decision:** Do not embed a second Lua VM in the runner for this milestone.
  Express an exported option either as a value/freeze cheat, an AOB NOP, or a
  Kind 4 raw-detour code cave whose body was admitted by B1. Lua-authored
  options that cannot be expressed this way stay Studio-only and are marked
  "no" in the demo plan. The runner never runs a partial or translated script.
- **Consequences:** Some options will not ship in the standalone build until a
  cave form exists; the plan records exportability per option so the gap is
  explicit. The runner stays small, sandbox-free and unchanged on its trust
  boundary. Reopen only when a required option cannot be expressed as a cave
  and the cost of a second sandbox is justified.
- **Alternatives:** Embed Lua in the runner (deferred: a second sandbox,
  allocator and lifecycle to secure); translate Lua to machine code (rejected:
  unsound); drop export entirely (rejected: it is a core deliverable).

---

<a id="adr-028"></a>
## ADR-028 — Entity offsets come from hit context and snapshot diff, not a stepper

- **Date:** 2026-12-15
- **Status:** Accepted (deferred)
- **Context:** ADR-023 already defers an interactive stepper, caller discovery
  and a decompiler. The 20-option plan needs player/entity offsets (health,
  ammo, weapon state) but not single-stepping. B2 now captures the full hit
  context plus a bounded stack window at every write, and the struct tool can
  diff two snapshots field by field.
- **Decision:** Confirm the deferral. Resolve an entity offset by watching the
  write with Find Writes (B2), reading the `[reg+offset]` expression the UI
  shows, then confirming the field with a struct snapshot diff. Do not build a
  stepping debugger, call-graph discovery or decompiler in this milestone.
- **Consequences:** Some analysis stays manual and depends on a reproducible
  in-game event. The safety surface and test matrix do not grow with a debugger
  engine. Revisit only when a concrete option cannot be resolved from the write
  context and snapshot diff.
- **Alternatives:** Build a stepper first (rejected: low marginal value for
  offsets already visible at the write site); never build one (not decided;
  deferred); use an external debugger (rejected: breaks the single-tool goal).

---

<a id="adr-029"></a>
## ADR-029 — Expert cave admission tolerates a vendor-shaped PE section table

- **Date:** 2026-12-15
- **Status:** Accepted
- **Context:** A commercial packer can leave a loaded image with a section table
  that a clean-PE validator rejects — sections out of RVA order, unrelated
  overlap, raw sizes that are not file-aligned, or a rounded end that does not
  equal `SizeOfImage`. The origin, exception directory and unwind bytes can still
  be perfectly valid, so a strict table check blocked a real Expert cave on a
  protected image while the default leaf path was unaffected.
- **Decision:** Add an Expert-only `vendorTolerant` mode to `admit_patch`. It
  relaxes only the cosmetic section-table layout checks (order, RVA/file
  alignment, unrelated raw overlap, and the rounded `SizeOfImage` equality). It
  keeps every bound/overflow check, the `SizeOfImage == module.size` identity,
  and the requirement that the origin, every `RUNTIME_FUNCTION` range and every
  unwind record resolve to exactly one initialized section with the expected
  code/metadata classification. The certificate records the mode so
  `recheck_patch_admission` re-inspects with the same tolerance; all mapping,
  session, byte-state and undo gates are unchanged. Non-Expert admission stays
  strict.
- **Consequences:** Expert can certify a code cave on a vendor-shaped image, and
  the default path still refuses a malformed table. An ambiguous origin (two
  sections covering the same bytes) is still refused in both modes, so tolerance
  never guesses provenance. Covered by the vendor-layout cases in
  `tests/test_patch_admission.cpp`.
- **Alternatives:** Bypass the PE checks entirely under Expert (rejected: loses
  provenance and pdata/unwind validation); whitelist a vendor image name
  (rejected: brittle and spoofable); relax the checks for everyone (rejected:
  weakens the default admission contract).

**Amendment (v1.2.1).** Expert `vendorTolerant` admission now certifies the
origin, not optional-header metadata. Packers alter several header fields that
have nothing to do with patching one function, and each strict check revealed
another false refusal (section ranges, `AddressOfEntryPoint`, exception
directory size, function-entry equality). Under Expert tolerance the skipped
fields are: `AddressOfEntryPoint`; `SizeOfImage`/`SizeOfHeaders` alignment and
preferred image base; every data-directory RVA/size bound except the exception
directory's own RVA alignment; cosmetic section order/alignment/overlap; file raw
extents for mapped ranges (the loaded mapping is authoritative); the
exception-directory entry count; and the strict whole-leaf rules (origin must be
a `BeginAddress`, the body must end in `ret` and avoid branches/RIP-relative
operands, and the function must carry frameless leaf unwind). The exception
directory is no longer scanned: the origin's containing `RUNTIME_FUNCTION` is
found by binary search for the predecessor `BeginAddress <= origin` (entries are
sorted per the PE/COFF spec), O(log N) bounded reads clamped to the real section
bytes. Containment — not equality with `BeginAddress` — is required, so a
mid-function cave entry is admissible; only that one entry is validated
(nonempty range inside a code section, aligned unwind blob in a metadata
section, adjacent duplicates refused). An inflated declared count or size is
never a refusal reason, and containment failures name the origin RVA and the
predecessor `Begin`/`End`. Expert certifies a bounded whole-instruction window at
the origin (the whole function when it fits at the entry; otherwise the first
instruction boundary at or past the five-byte patch), and its unwind blob is
drift evidence rather than a leaf proof. Strict admission is unchanged: it still
requires a function-entry origin, a whole-instruction leaf body, frameless leaf
unwind, and a complete bounded exception-directory scan, and its bounds messages
name the field with the actual value and bound. The six safety checks that
matter are untouched in both modes: origin inside an enumerated module,
executable code-section provenance, a valid containing `RUNTIME_FUNCTION` with
valid unwind, mapping identity, exact byte state, and session identity.

---

<a id="adr-030"></a>
## ADR-030 — One shared theme/font module serves the Studio and exported trainers

- **Date:** 2026-12-15
- **Status:** Accepted
- **Context:** The Studio and the standalone exported trainer are separate
  executables, but they render the same kind of UI. Two hand-maintained style
  tables would drift, and an exported trainer with the raw ImGui default would
  not match the Studio the user just configured.
- **Decision:** Curate exactly five themes (Dracula default, Catppuccin Mocha,
  One Dark Pro, Tokyo Night, Gruvbox Dark) in `tool/theme.cpp`, compiled into
  both executables. `tool/theme_id.hpp` keeps the enum and slug conversion free
  of ImGui so the trainer document format does not depend on the GUI. The brand
  accent `#7D5CFF` is fixed and is not part of a theme. The selected slug is
  persisted in `hexforge.ini` and always serialized into the trainer document as
  `#THEME=<slug>`; a missing or unknown block resolves to Dracula. Fonts are
  loaded by the shared `tool/fonts.cpp` from `assets/fonts/` next to the running
  executable, with a built-in-font fallback.
- **Consequences:** The Studio and the exported trainer cannot disagree on
  colours, and a session-only picker in the runner lets a user preview another
  palette without re-exporting. The document format grows one optional line;
  older documents stay readable. Fonts are deployment data, not compiled-in
  blobs, and their OFL licences ship beside them.
- **Alternatives:** Duplicate the style table per executable (rejected: drift);
  ship raw ImGui or 30 themes (rejected: not a professional default); embed font
  blobs in the binary (rejected: licence and size bookkeeping for no gain).

---

<a id="adr-031"></a>
## ADR-031 — Snapshots are read-only captures with chunked semantic diffs

- **Date:** 2026-12-17
- **Status:** Accepted
- **Context:** Users need to answer "what changed in the game after I acted?"
  without attaching a debugger, suspending threads, or writing to the target.
  A naive byte-by-byte comparison of two process snapshots would allocate
  gigabytes and freeze the UI, and blindly guessing field names at changed
  offsets would present invented facts as truth.
- **Decision:** `tool/snapshot.hpp`/`snapshot.cpp` implement an immutable
  snapshot (regions + bytes + modules + thread-stack bounds) captured through
  the existing `TargetSessionPin` read path only. Capture is scoped (all,
  module, writable, {base,size}) and bounded by a configurable cap (default
  200 MB, stored in `hexforge.ini`); a whole-process capture over the cap is
  refused with a clear message before any byte is stored. Native x64 only:
  WOW64/unknown architectures are refused. Diffing is a two-pointer merge of
  address-sorted regions, page-tile `memcmp` skipping, and linear run detection
  inside changed tiles, then semantic widening of a partial change to its
  aligned 4/8-byte word so int/float deltas are meaningful, followed by a
  merge of overlapping widened blocks. Persistence is a bounded binary file
  (`HXSNAP01`) under `%LOCALAPPDATA%\HexForge\snapshots\`; malformed or
  truncated files are refused without publishing. Semantic labels come only
  from a StructLayout the user has open (or an explicit field map); unknown
  offsets stay unnamed.
- **Consequences:** Capture and diff run on a worker thread with progress and
  cancel; the UI never freezes and the target is never modified, suspended or
  debugged. Snapshots are independent of process lifetime and reloadable at
  startup. The diff is O(total bytes) and memory-bounded by the cap.
- **Alternatives:** Raw byte diffs with no alignment (rejected: missing int
  deltas and noisy adjacent blocks); in-process diff cache (rejected: stale
  after target exit); guessing field types from bytes (rejected: violates the
  no-guess rule for labels).

---

<a id="adr-032"></a>
## ADR-032 — Cheats carry optional version records; health is read-only validation

- **Date:** 2026-12-17
- **Status:** Accepted
- **Context:** A saved trainer silently breaks when the game is patched. The
  user needs to see which cheats broke, why, and what the new bytes look like,
  without the tool editing signatures on its own or refusing to open an old
  document.
- **Decision:** `hx::Cheat` gains an optional `CheatVersion` record (tag,
  module TimeDateStamp, SizeOfImage, FNV-1a exe hash, recorded AOB bytes with
  a wildcard mask, and bytes at match). `#VERSION=<index>|<tag>|<stamp>|
  <image>|<hash>|<aob>|<bytes>` blocks serialize after `#LAYOUT` and before
  rows; documents without a version record load unchanged and validate as
  health `unknown`. Validation (`tool/cheat_health.cpp`) is strictly read-only:
  it prefetches each module's PE build once, matches AOBs through the existing
  executable-only pattern finder, compares live bytes with the record, and
  reports healthy/changed/broken/paused/unknown with first diff offset, new
  bytes and (when near-match bytes are found in a bounded window around the
  live site, or otherwise the live bytes) a suggested AOB. A differing module
  TimeDateStamp raises a "game version changed" banner and lists affected
  cheats. The Trainer tab gets a Health column with a per-row detail popup
  whose Update AOB / Disable cheat / Dismiss actions run only on an explicit
  click. The exported runner validates on attach and shows the same Health
  column.
- **Consequences:** Old `.hexforge` files stay readable and are never refused
  for lacking metadata. A suggestion is never applied automatically, and a
  broken document still loads and is reported rather than blocked. The pure
  logic is shared by Studio, runner and `tests/test_cheat_health.cpp`.
- **Alternatives:** Auto-rewriting AOBs on attach (rejected: silent signature
  changes could target the wrong code); refusing documents with stale builds
  (rejected: loses the user's work); embedding a full disassembler diff
  (rejected: the byte diff + near-match suggestion is enough and stays bounded).

---

<a id="adr-033"></a>
## ADR-033 — Entity clustering from a seed is a read-only weighted field match

- **Date:** 2026-12-17
- **Status:** Accepted
- **Context:** After finding one object (for example `[rcx]` from a Find Writes
  hit), the user wants every other object of the same type in writable memory
  without hand-writing scans. A naive byte-equal scan misses objects whose
  per-instance fields differ, and an unbounded scan could produce thousands of
  candidates or freeze the UI.
- **Decision:** `tool/cluster.hpp`/`cluster.cpp` sample heuristic fields in
  8-byte lanes around the seed (linked pointers, plausible floats, int32s,
  0/1 flags), assign distinguishing weights (pointers 2.0, floats 1.5,
  non-trivial ints 1.0, zeros/ones/flags 0.25), scan bounded writable memory
  for a distinctive needle value (pointer/float/int) to form candidate object
  bases, score each candidate by the weighted matched-field fraction plus a
  0.15 surrounding-byte similarity bonus, and sort by score. The seed itself is
  included once at score 1.0. Results are capped at 200 matches; a larger set
  or a cap above 200 is refused with a clear error. Entry points are the Find
  Writes register context menu (`Cluster [rcx]` on the offset-0 register) and
  the Struct tab's "Cluster this object" button. The Cluster tab shows seed
  fields, match table (address/score/field fraction/bytes/preview) filtered by
  score >= 0.8, and bulk Set all / Freeze all / Add all to Trainer / Copy all
  addresses actions that run only on an explicit click. The scan runs on a
  worker thread with cancel; nothing is written to the seed or candidates.
- **Consequences:** Clustering is read-only, bounded and cancellable, and
  works on fake targets in `tests/test_cluster.cpp` (5 identical structs found
  and scored >= 0.9; >200 refused).
- **Alternatives:** Exact byte-equal scanning (rejected: misses per-instance
  data); unbounded scan (rejected: OOM/UI freeze risk); automatic bulk add
  (rejected: user must opt in per action).

---

<a id="adr-034"></a>
## ADR-034 — Function call tracer: observation-only detour, lock-free ring, bounded analysis

- **Date:** 2026-12-17
- **Status:** Accepted
- **Context:** Per-register argument histograms and return correlation for a
  hot function cannot be done through Lua per call: the callback overhead and
  lock traffic would distort the data and stall game threads. The tracer must
  never change behavior (no argument mutation, no skip) and must not allocate
  in the hook path.
- **Decision:** `src/core/hooks/umf_trace.c` installs an observation-only
  detour through the existing hook engine (`umf_register_hook_addr_relay`, a
  trampoline slot with a relay cell, and `umf_apply_pending_batch`). The
  generated stub saves RCX/RDX/R8/R9, XMM0..3 low 64 bits, RAX, RFLAGS and
  RBX into a fixed 16-byte-aligned frame, calls `trace_enter(&args,
  returnAddress, postStub)` (interlocked sequence reservation, per-thread
  slot claim with a TLS fast path, fixed ring `TraceRingHit[16384]`), replaces
  the caller return address with a post-return stub, restores every register
  and tail-jumps to the installer's trampoline so stack-passed arguments are
  untouched. The post stub captures RAX and XMM0 low 64 after the original
  returns and calls `trace_on_return`, which fills the ring record and returns
  the original return address. No mutex, allocation or Lua is on the path. The
  call cap (`max_calls`, 0 = unlimited) is enforced with a compare-exchange on
  the sequence counter, so an over-cap call records nothing yet still runs the
  original. Analysis (`umf_trace_histogram` top-N, `umf_trace_timing`,
  `umf_trace_correlation` 8-bucket r2, `umf_trace_write_json`) is bounded and
  runs off the hot path. IPC exposes `traceStart`/`traceStop`/`traceStatus`/
  `traceJson`/`traceReset`; the Studio Trace tab resolves `0x...` or
  `module+offset`, starts/stops, renders top-5 bars per register, the return
  histogram, strong correlations and timing, and saves JSON to
  `%LOCALAPPDATA%\HexForge\traces\trace-<fn>.json`.
- **Consequences:** `tests/test_trace.cpp` installs a trace on a C function,
  calls it 1000 times with a known distribution, verifies exact register and
  return histograms, timing, correlation, JSON, call cap, ring overflow and
  stop/restore. The path never mutates or skips. Ring memory is a fixed BSS
  array (no OOM). A target that cannot be patched is refused cleanly by the
  existing hook installer.
- **Alternatives:** Lua hook callback with inspection data (rejected: not an
  argument distribution and pays Lua cost per call); allocating per call
  (rejected: hot-path lock/alloc); mutating/skip mode (rejected: a tracer must
  be invisible).

---

<a id="adr-035"></a>
## ADR-035 — Standalone full-parity trainer with static deps and embedded runtime

- **Date:** 2026-12-18
- **Status:** Accepted (supersedes ADR-019 and ADR-027)
- **Context:** Exported trainers previously depended on sibling DLLs (`Zydis.dll`,
  MSVC/UCRT runtime DLLs) and an `assets/fonts/` folder, and could not run
  Kind 5 Lua cheats or the in-game overlay without the Studio installed.
  Sharing one standalone `.exe` requires zero non-system DLL dependencies and an
  embedded copy of the runtime, fonts, and OFL licence texts, while keeping the
  Studio itself multi-file and dynamically linked.
- **Decision:** Link `umf_runtime.dll` and `hexforge_trainer.exe` against the
  static MSVC CRT (`/MT` / `/MTd`) and static `x64-windows-static` vcpkg builds
  of Zydis, Zycore, Lua, and Dear ImGui, leaving `hexforge_tool.exe` and the
  test binaries on the dynamic `x64-windows` tree. Generate a trainer-only
  resource script (`hexforge_trainer_resources_$<CONFIG>.rc`) that embeds
  RCDATA `201` (`umf_runtime.dll`), `202` (`Inter-Regular.ttf`), `203`
  (`JetBrainsMono-Regular.ttf`), `204` (`Inter-OFL.txt`), and `205`
  (`JetBrainsMono-OFL.txt`) with build/rebuild dependencies on `umf_runtime`.
  `tool/fonts.cpp` loads fonts resource-first (`FontDataOwnedByAtlas = false`)
  with disk fallback next to the executable. Both the runner's About section and
  the Studio's Settings About section show expandable OFL licence text
  (resource-first with disk fallback). `tool/embedded_runtime.hpp`/`.cpp` hash
  the embedded runtime (FNV-1a 64), atomically extract it to
  `%TEMP%\hexforge-runtime-<hash>.dll` (reusing an existing matching copy),
  inject it via the existing verified `inject_dll` path (which accepts
  `umf_runtime.dll` or `hexforge-runtime-<1..64 hex>.dll` without loosening
  arbitrary-DLL refusal), wait boundedly for `\\.\pipe\umf-studio-<pid>`, and
  clean up on target exit / trainer exit (falling back to
  `MoveFileExW(..., MOVEFILE_DELAY_UNTIL_REBOOT)` if a still-running target
  maps the DLL, because HexForge refuses to unload live hooks from under a
  running process). In `tool/trainer_runner.cpp`, a trainer containing Kind 5
  Lua cheats automatically extracts and injects the embedded runtime on attach,
  connects `RuntimeClient`, dispatches ENABLE/DISABLE chunks via `evalLua`,
  syncs the in-game overlay, runs `scriptOff` on close, and surfaces errors.
- **Consequences:** An exported `.hexforge` trainer is a single self-contained
  `.exe` whose PE import table references only Windows system DLLs; Kind 5 Lua
  cheats, `#THEME`, saved layout, health validation, and the in-game overlay
  work with no Studio or sibling files present. `tests/test_embedded_runtime.cpp`
  and `tests/test_injection.cpp` verify hashing, atomic extraction/reuse/repair,
  basename admission/refusal, and resource-absent fail-closed behaviour.
- **Alternatives:** Manual PE mapping of `umf_runtime.dll` from memory
  (rejected: breaks standard loader/unwind invariants and triggers false-positive
  heuristics); embedding a second Lua VM directly in the runner (rejected:
  cannot execute in-target hooks/overlay/speedhack); converting the Studio itself
  into a one-file binary (rejected: unnecessary and slows iteration).

---

<a id="adr-036"></a>
## ADR-036 — x64 encoder ISA completeness for general reverse engineering

- **Date:** 2026-12-20
- **Status:** Accepted (extends ADR-018)
- **Context:** `src/mem/umf_asm.c` already covered core x64 GPR, ALU, shift,
  bit-test, branch, stack, and SSE arithmetic instructions, but lacked byte
  swapping (`bswap`) and scalar integer ↔ floating-point conversions
  (`cvtsi2ss`, `cvtsi2sd`, `cvttss2si`, `cvttsd2si`) frequently needed in
  general Windows reverse-engineering caves.
- **Decision:** Add `bswap r32|r64` (`0F C8+rd` / `REX.W 0F C8+rd`),
  `cvtsi2ss xmm, r/m32|64` (`F3 [REX] 0F 2A /r`), `cvtsi2sd xmm, r/m32|64`
  (`F2 [REX] 0F 2A /r`), `cvttss2si r32|64, xmm/m32` (`F3 [REX] 0F 2C /r`), and
  `cvttsd2si r32|64, xmm/m64` (`F2 [REX] 0F 2C /r`) per the Intel 64 and IA-32
  Architectures Software Developer's Manual (Vol. 2), with exact-byte assertions
  and Zydis decode round-trip tests in `tests/test_asm.c`. Entry-site admission
  in `tool/patch_admission.cpp` remains unchanged: admitted entry forms are
  `mov eax, imm32`, `jmp rel32` (5-byte `E9`), and 14-byte absolute indirect
  `jmp qword ptr [rip+0]` (`FF 25`); `push imm64; ret` is intentionally not
  admitted because it mutates the stack pointer at the entry boundary (ADR-025).
- **Consequences:** General RE cave bodies can endian-swap and convert between
  integers and floats/doubles without falling back to raw `db` bytes, while all
  existing fail-closed admission invariants remain untouched.
- **Alternatives:** Require users to hand-encode `db` bytes (rejected: error-prone
  in real RE workflows); admit `push/ret` entry trampolines (rejected: breaks
  stack-invariant entry proof).

---

<a id="adr-037"></a>
## ADR-037 — Hardware-aware dynamic limits and explicit large-cap confirmation

- **Date:** 2026-12-20
- **Status:** Accepted
- **Context:** Fixed low ceilings such as a 2048 MB snapshot cap, 32 Lua hook
  slots, 8 frame callbacks, and a fixed 16384-entry trace ring silently blocked
  legitimate reverse-engineering sessions on modern 16–128 GB x64 hosts without
  providing an actionable way to scale to the machine.
- **Decision:** Separate arbitrary UX limits from safety invariants:
  1. **Snapshot cap:** Query host physical memory via Win32
     `GlobalMemoryStatusEx` (`MEMORYSTATUSEX.ullTotalPhys` / `ullAvailPhys`;
     Microsoft Learn Win32 `sysinfoapi.h`). Default cap = `min(totalRAM * 0.25,
     8192 MB)`; Settings slider max = `max(2048 MB, min(totalRAM * 0.50,
     32768 MB))`. Raising the cap above 2048 MB requires an explicit modal
     confirmation detailing single-snapshot RAM, 2× diff RAM, and disk usage.
     Before capture allocates memory, refuse fail-closed if the planned size
     exceeds 80% of `ullAvailPhys` and recommend Module, Writable, or Range
     scope.
  2. **Runtime & trace limits:** Raise `UMF_MAX_LUA_HOOKS` from 32 to 128 and
     `UMF_MAX_FRAME_CALLBACKS` from 8 to 32 with actionable exhaustion errors;
     log a warning if `UMF_MAX_BATCH` (64) overflows instead of dropping
     silently. Make the lock-free trace ring configurable between 4096 and 65536
     entries (default 16384, static BSS backing, zero hot-path allocation) via
     Settings / `traceStart` IPC and report `dropped` overflow counts in JSON
     and the Trace UI.
  3. **Scanner cap:** Expose the unknown-scan candidate cap in Settings (`0` =
     Auto RAM-aware, or `1..96M` with RAM usage notice above `4M`).
  4. **Safety invariants unchanged:** Certified patch admission (ADR-002/025),
     leaf-only default, Expert acknowledgement gating, thread-stopped writes,
     and bounded parser budgets remain strictly enforced.
- **Consequences:** Expert users on large-RAM hosts can capture multi-GB
  snapshots, register up to 128 simultaneous Lua hooks and 32 frame callbacks,
  and tune trace/scan budgets in Settings while remaining protected against
  host OOM. Covered by `tests/test_snapshot.cpp` and `tests/test_trace.cpp`.
- **Alternatives:** Removing all bounds (rejected: allows accidental host OOM);
  keeping static 2048 MB / 32-hook ceilings (rejected: blocks real multi-GB
  targets and multi-hook RE sessions).


---

<a id="adr-038"></a>
## ADR-038 — Memory-mapped HXSNAP01 snapshot streaming

- **Date:** 2026-12-21
- **Status:** Accepted (extends ADR-031 and ADR-037)
- **Context:** Buffering a whole-process snapshot in `Snapshot::bytes` required
  `1x` RAM during capture and `2x` RAM during a diff, making multi-GB captures
  impractical on 8–16 GB hosts despite the dynamic cap in ADR-037.
- **Decision:** Keep the existing `HXSNAP01` binary format unchanged and add
  two low-memory disk-backed paths in `tool/snapshot.hpp` / `tool/snapshot.cpp`:
  1. `capture_snapshot_to_file()` checks free disk space (`GetDiskFreeSpaceExW`),
     writes the `HXSNAP01` metadata + region table upfront to `<path>.tmp`,
     streams region bytes directly from `TargetSessionPin::read` through a
     fixed **4 MiB** buffer to disk, and atomically publishes via
     `MoveFileExW(..., MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)`.
     `result.snapshot.bytes` remains empty.
  2. `diff_snapshot_files()` parses and validates both `HXSNAP01` headers
     (refusing truncation, trailing garbage, overlaps, and wrap-around),
     opens read-only `CreateFileMappingW(PAGE_READONLY)` handles, and slides
     paired `MapViewOfFile` windows aligned downward to
     `SYSTEM_INFO::dwAllocationGranularity` (64 KiB on Windows x64, avoiding
     `ERROR_MAPPED_ALIGNMENT` 1137; Microsoft Learn: `MapViewOfFile`). Every
     mapped copy is guarded by `__try / __except(EXCEPTION_IN_PAGE_ERROR)` so
     an externally truncated or I/O-faulting file refuses cleanly instead of
     crashing. Peak RAM stays under ~40 MiB regardless of snapshot size.
- **Consequences:** Multi-GB snapshots (e.g. 6 GB on an 8 GB host) capture and
  diff cleanly without OOM. `tool/ui_snapshot.cpp` uses the streaming paths
  directly; `tests/test_snapshot.cpp` verifies byte-for-byte equivalence with
  in-memory `diff_snapshots()` across 64 KiB granularity boundaries, truncated
  file refusal, and `.tmp` cleanup on cancel.


---

<a id="adr-043"></a>
## ADR-043 — External `.CT` multi-level pointer-chain import

- **Date:** 2026-12-21
- **Status:** Accepted
- **Context:** `.CT` table import previously imported only fixed-address and
  module-relative value entries, skipping every `<Offsets>` pointer chain.
  External XML tables store multi-level pointer `<Offsets>` in **bottom-to-top**
  order (the last `<Offset>` in XML is applied first after dereferencing the
  base address; the first `<Offset>` in XML is the final offset to the target).
- **Decision:** Extend `hx::CtCheat` (`tool/ct_import.hpp` / `tool/ct_import.cpp`)
  to parse `<Offsets><Offset>…</Offset></Offsets>` on module-relative entries
  (`"module"+RVA` or `module+RVA`), reverse the offsets into HexForge's
  base-to-leaf `PtrChain::offsets` order, enforce a strict depth cap of
  `kCtMaxPointerDepth = 16`, and reject fixed-address pointer roots or malformed
  hex offsets with an explicit note. Promoting an imported pointer entry in
  `tool/ui_trainer.cpp` creates a standard `kind = 3` (`PtrChain`) cheat that
  re-resolves before every write and pauses safely if the chain breaks.
  External `<AssemblerScript>` entries remain explicitly skipped and reported
  (never auto-converted or auto-executed, because external AA dialects differ
  from HexForge's certified Auto Asm grammar).
- **Consequences:** Real-world `.CT` pointer tables import directly as
  restart-tolerant `kind = 3` cheats with zero new runtime code or weakened
  invariants. Covered by `tests/test_ct_import.cpp`.


---

<a id="adr-039"></a>
## ADR-039 — Read-only static PE file Target mode

- **Date:** 2026-12-21
- **Status:** Accepted
- **Context:** HexForge previously required a running process (`OpenProcess`)
  to use the Scanner, Disasm, Hex, Struct, Modules, or Memory Map tabs, which
  blocked static binary analysis of executables and DLLs on disk.
- **Decision:** Add `tool/pe_target.hpp` / `tool/pe_target.cpp` providing
  `load_pe_image()` and `make_pe_target_ops()` (attached via
  `Target::attach_custom` with sentinel PID `kPeStaticPid = 0xFFFFFFFEu`).
  A PE32 / PE32+ file (capped at 512 MiB on disk, 1 GiB `SizeOfImage`) is
  parsed and mapped into a contiguous virtual image at `OptionalHeader.ImageBase`
  with BSS sections zero-filled and section protections synthesized for
  `query_memory`. All mutation callbacks (`write_memory`, `protect_memory`,
  `alloc_memory`, `free_memory`, `flush_cache`) fail closed with
  `ERROR_ACCESS_DENIED`, and thread/debugger callbacks (`enumerate_threads`,
  `debugger`) are `nullptr`.
  - **.NET / managed binaries:** A PE containing a non-empty CLR header
    (`IMAGE_DIRECTORY_ENTRY_COM_DESCRIPTOR`) opens cleanly as a read-only raw
    byte image (Scanner, Hex, and Disasm operate on the raw bytes) and is
    flagged `isClr = true` in the log/UI; managed IL and .NET metadata tables
    are not semantically analyzed.
- **Consequences:** Existing read-only surfaces (Scanner, AOB, Disasm, Hex,
  Modules/Exports, Memory Map, Struct, Xrefs, Call Graph) work unmodified on
  static PE files, while live-only actions (`Inject runtime`, `Find Writes`,
  `Auto Asm Enable`, `write_data`, `write_code`) refuse fail-closed. Switching
  back to a live process via `Attach` restores `TargetOps::win32()`. Covered
  by `tests/test_pe_target.cpp`.


---

<a id="adr-040"></a>
## ADR-040 — Local PDB symbol loading via dbghelp

- **Date:** 2026-12-21
- **Status:** Accepted
- **Context:** Resolving virtual addresses to human-readable function names in
  Disasm, Modules, Find Writes, and Trace dramatically accelerates analysis of
  native binaries built with debug symbols, in both live processes and Static
  PE mode.
- **Decision:** Add `tool/symbol_store.hpp` / `tool/symbol_store.cpp` wrapping
  Windows `dbghelp.dll` (`SymInitializeW`, `SymLoadModuleExW`, `SymFromAddrW`,
  `SymCleanup`) behind a process-wide `std::mutex` (all `dbghelp` APIs are
  single-threaded; Microsoft Learn) and an internal address-lookup cache so
  60 FPS UI rendering never contends on `dbghelp`.
  - Every `load_pdb()` call validates the on-disk MSF header (`Microsoft C/C++
    MSF 7.00` / `2.00`) upfront so missing or corrupt files fail closed with a
    clear error, and passes explicit `BaseOfDll` + `DllSize` to
    `SymLoadModuleExW` so PDBs resolve identically in both live processes and
    Static PE mode.
  - `load_module_auto()` checks `<module_stem>.pdb` next to the binary and the
    embedded PE CodeView `RSDS` PDB path on disk. Remote HTTP symbol server
    downloads (`symsrv.dll`) are not bundled (roadmap).
  - Studio runs PDB loading on a background worker thread (`App::symThread`)
    and renders resolved `Symbol+0xDisp` inline in Disasm and Trace.
- **Consequences:** Local PDBs load non-blocking and resolve symbols across
  live targets and Static PE images with zero target mutation. Covered by
  `tests/test_symbols.cpp`.


---

<a id="adr-041"></a>
## ADR-041 — `.pdata` function boundaries and static call tree

- **Date:** 2026-12-21
- **Status:** Accepted
- **Context:** Flat linear disassembly and raw `E8`/`E9` byte scans suffer from
  false positives (immediate operands containing `0xE8`/`0xE9`) and lack
  function-level navigation (function start, callees, and multi-hop call trees).
- **Decision:** Add `tool/call_graph.hpp` / `tool/call_graph.cpp` (read-only,
  working on both live targets and Static PE mode):
  1. `enumerate_pdata_functions()` parses the x64 PE `IMAGE_DIRECTORY_ENTRY_EXCEPTION`
     (`.pdata` `RUNTIME_FUNCTION` table, capped at 262,144 entries), validates
     bounds, sorts, and deduplicates `BeginAddress..EndAddress` ranges.
  2. `find_callees()` and `find_callers()` walk function bodies with **Zydis
     instruction-boundary decoding** (`ZydisDecoderDecodeFull`) so `0xE8`/`0xE9`
     bytes inside immediate operands never produce false positives, and require
     resolved targets to land on a known `.pdata` `BeginAddress`.
  3. `build_call_tree()` constructs a bounded (default 2-hop, max 4) call tree
     with an explicit `activePath` visited set so mutual recursion (`A -> B -> A`)
     and self-recursion (`C -> C`) terminate cleanly with `recursive = true`.
  - **Known limitation:** Static rel32 analysis discovers direct `E8 CALL` and
    `E9` tail-call edges only; indirect calls (`call rax`, `call [rbx+0x10]`,
    `FF 15` IAT thunks) are not resolved statically. Leaf functions without
    `RUNTIME_FUNCTION` entries are not enumerated — calls to them are not shown
    in caller/callee lists.
- **Consequences:** Disasm gains a filterable `Functions (.pdata)` browser,
  `Go to function start`, and a clickable 2-hop `Call Tree` modal (paired with
  ADR-040 PDB symbols when loaded). Covered by `tests/test_call_graph.cpp`.

---

<a id="adr-042"></a>
## ADR-042 — Non-destructive static PE byte patching and Save Patched Copy

- **Date:** 2026-12-21
- **Status:** Accepted (extends ADR-039)
- **Context:** In Static PE file mode, analysts frequently want to test small
  in-place byte/NOP patches and export a patched executable copy without
  risking corruption of the original binary or invalidating its PE header
  checksum.
- **Decision:** Add an in-memory patch journal (`PeImageInfo::stagedPatches`)
  and three pure operations in `tool/pe_target.hpp` / `tool/pe_target.cpp`:
  1. `stage_pe_patch()` validates that every byte maps contiguously to
     file-backed bytes (refusing unbacked BSS / OOB ranges), snapshots exact
     original bytes, updates `virtualImage` for immediate Hex/Disasm feedback,
     and leaves `rawFile` and disk untouched.
  2. `undo_last_pe_patch()` / `undo_all_pe_patches()` restore exact original
     bytes before save.
  3. `save_patched_pe_copy()` refuses to overwrite `img.path` in place
     (canonical full-path check via `GetFullPathNameW`), applies staged patches
     to a copy of `rawFile`, recomputes `OptionalHeader.CheckSum` via
     `imagehlp.dll::CheckSumMappedFile` (serialized behind a mutex; Microsoft
     Learn), writes atomically via `<dest>.tmp` + `FlushFileBuffers` +
     `MoveFileExW`, and surfaces a clear warning when `IMAGE_DIRECTORY_ENTRY_SECURITY`
     is present (Authenticode signature invalidated).
- **Consequences:** Static PE editing is 100% non-destructive, reversible, and
  produces valid checksummed copies. Section resizing and import-table
  rebuilding remain out of scope (roadmap). Covered by `tests/test_pe_target.cpp`.


---

<a id="adr-044"></a>
## ADR-044 — Differential function call tracer (Trace Diff)

- **Date:** 2026-12-21
- **Status:** Accepted (extends ADR-034)
- **Context:** Tracing a shared function often captures background calls from
  unrelated entities, burying the specific register values triggered by the
  analyst's action.
- **Decision:** Add pure read-only Studio-side histogram diffing
  (`hx::diff_trace_json()` in `tool/re_workflows.hpp` / `tool/re_workflows.cpp`)
  over two `traceJson` captures (Baseline A vs Action B). Values exclusive to B
  or spiked `>= 1.5x` sort to the top in `tool/ui_trace.cpp`, with one-click
  `Struct[val]`, `Cluster[val]`, and `Copy Lua filter` actions. Zero runtime
  changes; no new hooks.
- **Consequences:** Isolates action-specific `rcx`/`rdx`/`r8`/`r9`/`ret` values
  in seconds without weakening any runtime invariant. Covered by
  `tests/test_re_workflows.cpp`.

---

<a id="adr-045"></a>
## ADR-045 — Live Struct Diff and side-by-side Instance Compare

- **Date:** 2026-12-21
- **Status:** Accepted
- **Context:** Identifying which fields in a 64+ field unknown struct respond
  to an action or distinguish two peer instances (e.g., player vs NPC) required
  manual eyeballing across flickering values.
- **Decision:** Add read-only **Baseline Diff** (`Capture Baseline`,
  `Clear Baseline`, `Changed only` filter) and **Instance B Compare**
  (`Compare B: <hex>`) directly in `tool/ui_struct.cpp`, backed by
  `hx::struct_bytes_differ()` in `tool/re_workflows.cpp`. Differing fields
  highlight in amber/cyan with side-by-side live values.
- **Consequences:** 100% read-only; turns unknown-offset discovery into a
  two-click workflow. Covered by `tests/test_re_workflows.cpp`.

---

<a id="adr-046"></a>
## ADR-046 — Live-evidence Lua hook codegen bridge

- **Date:** 2026-12-21
- **Status:** Accepted
- **Context:** Moving from a Find Writes hit or Disasm instruction to a
  working Lua observation or `{mutate=true}` hook required repetitive manual
  copying of module+offset, AOB bytes, RCX instance filters, and `umf.unhook`
  teardown.
- **Decision:** Add `hx::generate_lua_hook_script()` (`tool/re_workflows.cpp`)
  wired into Disasm right-click (`Generate Lua observation hook` / `Generate
  Lua {mutate=true} hook`) and Find Writes hit context menu (`Generate Lua hook
  (this hit)`). Emits editable Lua 5.4 source directly into the Runtime Lua IDE;
  never auto-executes or bypasses sandbox/admission gates.
- **Consequences:** Eliminates glue friction between discovery and scripting
  while keeping execution 100% user-initiated. Covered by
  `tests/test_re_workflows.cpp`.
