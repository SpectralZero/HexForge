# Test Map

Feature -> binary -> suite/test -> what it proves. Run one row with the command
in the last column; run everything with `tests/run_heavy.ps1`.

Counts below are the v2.3.0 release figures. Treat a count change as a signal to
update this file, not as a failure by itself.

## Runtime (`umf_test.exe`)

Select one suite with `UMF_TEST_ONLY=<name>`.

| Feature | Suite | What it proves | Command |
|---|---|---|---|
| Logging | `log` | Rotation, JSON lines, level filtering, deterministic format. | `$env:UMF_TEST_ONLY="log"; .\build\Debug\umf_test.exe` |
| Mitigation detection | `mitigations` | Minimum OS and anti-cheat checks fail closed. | `$env:UMF_TEST_ONLY="mitigations"; .\build\Debug\umf_test.exe` |
| Trampoline pool | `trampoline_pool` | Near allocation, slot states, deferred GC, no double free. | `$env:UMF_TEST_ONLY="trampoline_pool"; .\build\Debug\umf_test.exe` |
| Inline hook / relocation | `hook_inline` | Prologue steal, relative-branch rebasing, unwind registration. | `$env:UMF_TEST_ONLY="hook_inline"; .\build\Debug\umf_test.exe` |
| Hook races | `hook_races` | Concurrent install/remove does not corrupt a slot. | `$env:UMF_TEST_ONLY="hook_races"; .\build\Debug\umf_test.exe` |
| DLL watchdog | `dll_watchdog` | Module unload does not leave a live trampoline. | `$env:UMF_TEST_ONLY="dll_watchdog"; .\build\Debug\umf_test.exe` |
| IAT/EAT/vtable hooks | `iat`, `eat`, `vtable` | Each strategy resolves and unhooks exactly. | `$env:UMF_TEST_ONLY="iat"; .\build\Debug\umf_test.exe` |
| Hardware breakpoint hook | `hwbp` | DR0 ownership, resume flag, per-thread arming. | `$env:UMF_TEST_ONLY="hwbp"; .\build\Debug\umf_test.exe` |
| Mod loader/manifest | `mod_loader`, `manifest` | Capability enforcement; malformed manifests refuse. | `$env:UMF_TEST_ONLY="mod_loader"; .\build\Debug\umf_test.exe` |
| Lua hook bridge | `lua_hook` | Observation, arg/result capture, force-return refusal at mid-function, opt-in `{mutate=true}` GP/XMM writes, skip-original at an entry, per-hook `umf.unhook`, allocator budget. | `$env:UMF_TEST_ONLY="lua_hook"; .\build\Debug\umf_test.exe` |
| Lua hot reload | `lua_reload` | State swap waits for callbacks; no use-after-free. | `$env:UMF_TEST_ONLY="lua_reload"; .\build\Debug\umf_test.exe` |
| XFG handling | `xfg` | Hash slot detection and refusal semantics. | `$env:UMF_TEST_ONLY="xfg"; .\build\Debug\umf_test.exe` |
| AOB scan | `aob` | Wildcards, bounds, module scope. | `$env:UMF_TEST_ONLY="aob"; .\build\Debug\umf_test.exe` |
| Memory layer | `mem` | Fault-guarded reads, capability gates, span checks. | `$env:UMF_TEST_ONLY="mem"; .\build\Debug\umf_test.exe` |
| IPC | `ipc` | Framing, allowlist, 1 MiB line, oversize refusal, async eval. | `$env:UMF_TEST_ONLY="ipc"; .\build\Debug\umf_test.exe` |
| Scanner | `scan` | First/next, typed comparisons, float predicates, cancel. | `$env:UMF_TEST_ONLY="scan"; .\build\Debug\umf_test.exe` |
| Table import | `ct` | Fixed and module-relative entries; unsupported records reported. | `$env:UMF_TEST_ONLY="ct"; .\build\Debug\umf_test.exe` |
| Launcher | `launch` | Privilege and consent helpers fail closed. | `$env:UMF_TEST_ONLY="launch"; .\build\Debug\umf_test.exe` |
| RTTI/vtable discovery | `discovery` | Class names and vtable pointers resolve. | `$env:UMF_TEST_ONLY="discovery"; .\build\Debug\umf_test.exe` |
| Proxy generator | `proxy` | Export parse and generated forwarders. | `$env:UMF_TEST_ONLY="proxy"; .\build\Debug\umf_test.exe` |
| GDI overlay | `gdi_overlay` | Layered-window fallback input and draw. | `$env:UMF_TEST_ONLY="gdi_overlay"; .\build\Debug\umf_test.exe` |
| Crash filter | `crash` | Minidump and safe-mode marker. | `$env:UMF_TEST_ONLY="crash"; .\build\Debug\umf_test.exe` |
| Hook profiler | `profiler` | Per-hook counts and timing. | `$env:UMF_TEST_ONLY="profiler"; .\build\Debug\umf_test.exe` |
| Architecture probe | `arch` | Capability matrix per architecture. | `$env:UMF_TEST_ONLY="arch"; .\build\Debug\umf_test.exe` |
| Encoder | `asm` | Every admitted form decodes back through Zydis and executes. | `$env:UMF_TEST_ONLY="asm"; .\build\Debug\umf_test.exe` |
| DX11 overlay | `overlay_dx11` | Present hook and overlay model. | `$env:UMF_TEST_ONLY="overlay_dx11"; .\build\Debug\umf_test.exe` |

`umf_test.exe` also runs the allocator self-test and the sandbox escape checks.

## Data and Studio model (`hexforge_data_test.exe`)

`HX_DATA_TEST_ONLY=core` runs the fast model slice; `controller` and `native` run
one controller slice; `all` runs everything.

| Feature | Suite | What it proves |
|---|---|---|
| Typed parse/write | `test_trainer` | Integer width, overflow, float bit preservation, span checks. |
| Trainer document | `test_trainer` | Parse/serialize round trip, `#THEME` embed/default/unknown-slug, refusal of malformed fields. |
| Trainer layout | `test_trainer_layout` | Display order, hidden items, editor up/down move (`move_layout_item`), column/geometry round trip. |
| Struct codegen | `test_struct_codegen` | Emitted header compiles and asserts every offset; golden is LF. |
| Call graph / String / IAT / FF15 XREFs | `test_call_graph` | `.pdata` function boundaries, cycle-safe 2-hop call tree, ASCII/UTF-16LE module string scan, RIP-relative string XREFs, PE IAT enumeration, and Zydis-verified `FF 15`/`FF 25` indirect callers. |
| Session workspace (`.hxproj`) | `test_project` | `HXPROJ1` round-trip, `[PE]` identity normalization, fail-closed parse refusals, hard freeze/runtime sanitization, build-mismatch notice, relative path resolution. |
| Symbols (PDB + `.map`/JSON) | `test_symbols` | Local PDB auto-discovery, MSF validation, RSDS GUID/age check, and external `.map` / Ghidra JSON / Il2CppDumper `script.json` symbol import. |
| XREF notes | `test_xref_index` | Module+RVA keys, build stamp, stale detection, budgets. |
| Signature confidence | `test_signature` | Wildcard reconstruction and match-count verdicts. |
| Recipe diagnosis | `test_recipe` | A failed recipe names the step that failed. |
| Table import | `test_ct_import` | 4-tier `.CT` engine (ADR-043/065/066): values, pointer chains, Tier 1 pure AOB-NOP & proven equal-length non-NOP byte patches, Tier 2 explicit relative parent-stack without GroupHeader leak, dotless symbol routing, Tier 3 bounded linear Lua AOB mining. |
| Lua text | `test_lua_text` | Highlight and error-line mapping. |
| Package | `test_mod_packager` | `.umf` manifest validation and refusal. |
| CT tree | `test_ct_tree` | Tree edit/import/export. |
| Hook expression | `test_hook_expr` | `dll!func` and address expression parsing. |
| Timer scale | `test_timer_scale` | Clock scaling math and bounds. |
| Overlay model | `test_overlay_model` | Overlay list mirrors trainer state. |
| Backend/scan/pointer/patch glue | `test_backend` | Scan generations, pointer index, Auto Asm publish, admission, undo. |
| Debug controller | `test_debug_controller` | Reservation, thread drain, restore obligations, status. |
| Native debugger | `test_debugger_native` | Real Windows debug events against the controlled fixture, including full register context and a four-word hit stack snapshot. |

Commands:

```powershell
$env:HX_DATA_TEST_ONLY="core";   .\build\Debug\hexforge_data_test.exe
$env:HX_DATA_TEST_ONLY="controller"; .\build\Debug\hexforge_data_test.exe
$env:HX_DATA_TEST_ONLY="native"; .\build\Debug\hexforge_data_test.exe
```

## Dedicated binaries

| Feature | Binary | What it proves | Command |
|---|---|---|---|
| Patch admission / leaf cave | `hexforge_patch_admission_test.exe` | Certified origin, exact bytes, cave forms, refusal reasons, undo recheck, Expert origin-only certification (predecessor `RUNTIME_FUNCTION` containment for mid-function origins, whole-instruction origin window, skipped entry point/exception-size/section-table/raw-extent metadata). | `.\build\Debug\hexforge_patch_admission_test.exe` |
| Debug controller ownership | `hexforge_controller_test.exe` | Barrier, orphan recovery, DR0 ownership, no false success. | `.\build\Debug\hexforge_controller_test.exe` |
| UI stack depth | `hexforge_ui_stack_test.exe` | No `0xC00000FD` in deep Studio paths. | `.\build\Debug\hexforge_ui_stack_test.exe` |
| Injection ownership | `hexforge_injection_test.exe` | Load path, patch admission glue, string replace, cleanup. | `.\build\Debug\hexforge_injection_test.exe` |
| Runtime deactivate / unload | `hexforge_runtime_unload_test.exe` | 3-cycle inject -> armed Lua hook refusal -> Stage A/B verified unload -> re-inject into same live process. | `.\build\RelWithDebInfo\hexforge_runtime_unload_test.exe` |
| VEH+DR0 Find Writes stress | `hexforge_veh_watch_native_test.exe` | 40-iteration in-process VEH+DR0 start/write/stop stress, stack/context parity, external DR0/DR7/DR6 baseline audit, Stage A refusal after VEH, host CPU load. | `.\build\RelWithDebInfo\hexforge_veh_watch_native_test.exe` |
| Native debugger | `hexforge_debugger_native_test.exe` | Real debug loop, detach window classification. | `.\build\Debug\hexforge_debugger_native_test.exe` |
| Thread-stopped write | `hexforge_code_write_probe.exe` | Code write under stopped threads, exact restore, and the live Expert cave publish/execute/disable cycle. | `.\build\Debug\hexforge_code_write_probe.exe` |
| 32-bit detection | `hexforge_32bit_probe.exe` | Architecture refusal path. | `.\build\Debug\hexforge_32bit_probe.exe` |
| Scan benchmark | `hexforge_scan_bench.exe` | AVX2 path equals scalar and stays within budget. | `.\build\Debug\hexforge_scan_bench.exe` |
| Studio selftest | `hexforge_tool.exe --selftest` | Assembler, trainer, debugwatch and close/undo fixtures. | `.\build\Debug\hexforge_tool.exe --selftest` |

## Release gate

`tests/run_heavy.ps1` runs every binary above (plus the benchmark with
`-IncludeBenchmark`), repeats it, and fails on a non-zero exit, a `[FAIL]` line,
a crash dump, or a timeout.

```powershell
.\tests\run_heavy.ps1 -Config RelWithDebInfo -Build -Iterations 3
```

## Adding a test

1. Put the suite in the owning binary (runtime -> `umf_test`, Studio/model ->
   `hexforge_data_test`, admission -> `hexforge_patch_admission_test`).
2. Register the suite name in `tests/test_main.c` (runtime) or the runner in
   `tests/test_trainer.cpp` (data).
3. Add a row to this file with the exact command.
4. Add the binary to `tests/run_heavy.ps1` if it is new.
| Snapshots / semantic diff | `hexforge_data_test.exe` (`test_snapshot`) | Read-only capture (fake + live target), cap and 32-bit refusal, scoped capture, chunked diff/classification, filters, layout labels, binary persistence round-trip/corruption refusal, 16 MB diff performance. | `.\build\Debug\hexforge_data_test.exe` |
| Cheat health / versioning | `hexforge_data_test.exe` (`test_cheat_health`) | Version record capture (stamp, image, hash, AOB mask, matched bytes), healthy/changed/missing validation, near-match suggestion, game-build change banner, `#VERSION` round-trip and old-document back-compat (`unknown`). | `.\build\Debug\hexforge_data_test.exe` |
| Entity clustering | `hexforge_data_test.exe` (`test_cluster`) | Heuristic field sampling (pointer/float/int/flag), weighted scoring from a seed, 5 identical structs found with score >= 0.9, seed self-match once, 200-match cap refusal, zero/unreadable seed refusal, cluster-address copy. | `.\build\Debug\hexforge_data_test.exe` |
| Function call tracer | `umf_test.exe` (`trace`) | Observation-only detour on a C function, 1000 calls with a known distribution, exact rcx/rdx/r8/r9/rax histograms, return correlation r2, timing min/avg/max, JSON summary, call cap, 16K ring overflow, stop/restore, zero/double-start refusal. | `$env:UMF_TEST_ONLY="trace"; .\build\Debug\umf_test.exe` |
| Standalone trainer / embedded runtime | `hexforge_data_test.exe` (`test_embedded_runtime`), `hexforge_injection_test.exe` | FNV-1a 64 reference vectors, `%TEMP%\hexforge-runtime-<hash>.dll` path validation, atomic extraction/reuse/corruption-repair/delete, resource-absent fail-closed checks, null-error safety, `inject_dll` basename admission for `hexforge-runtime-<hex>.dll` and refusal of arbitrary/non-hex names. | `$env:HX_DATA_TEST_ONLY="core"; .\build\Debug\hexforge_data_test.exe` |
| Parameterized trainer & update check | `hexforge_data_test.exe`, `umf_test.exe` (`lua_hook`) | `#PARAM` / `#UPDATE_URL` serialization round-trip, semver/GitHub JSON release parsing, live `umf.param` / `set_param` / `capture_ptr` / `get_ptr` round-trip. | `$env:HX_DATA_TEST_ONLY="core"; .\build\RelWithDebInfo\hexforge_data_test.exe` |
| C3 AOB migrator, PtrScan 2 & Region Timeline | `hexforge_data_test.exe` | Zydis semantic wildcarding, unique shifted match admission & ambiguous refusal, multi-map pointer compare with deviation + module filter, Region Timeline 4-byte deltas & normalized float / small enum helpers. | `$env:HX_DATA_TEST_ONLY="core"; .\build\RelWithDebInfo\hexforge_data_test.exe` |
| Multi-client IPC & overlay handoff (ADR-058) | `umf_test.exe` (`ipc`), `hexforge_runtime_unload_test.exe` | 2 concurrent clients, 5th-client refusal, `caps` client count, overlay ownership handoff (`handoffPreserved`), and atomic `runtimeUnload` refusal while >1 client is connected. | `$env:UMF_TEST_ONLY="ipc"; .\build\RelWithDebInfo\umf_test.exe` |
| Trainer categories, Pre-Flight Audit & Split Finder (ADR-060, ADR-062) | `hexforge_data_test.exe` (`core`) | `[Category]` parsing edge cases, offline/online Pre-Flight readiness audit, Player-vs-Enemy discriminator ranking (vtable/u64 + int32) and team Lua codegen. | `$env:HX_DATA_TEST_ONLY="core"; .\build\RelWithDebInfo\hexforge_data_test.exe` |
| HUD Toasts & overlay steppers (ADR-061) | `hexforge_data_test.exe` (`test_overlay_model`) | 4-slot bounded HUD toast ring expiry/eviction and stepper row metadata staging. | `$env:HX_DATA_TEST_ONLY="core"; .\build\RelWithDebInfo\hexforge_data_test.exe` |
| Read-only CLI (`hexforge_cli.exe`) | `hexforge_cli.exe` | `pe-info`, `disasm`, `strings`, `imports`, `build-aob`, `migrate-aob`, `snapshot-diff`, and non-zero exit (2) on removed `--mcp`. | `.\build\RelWithDebInfo\hexforge_cli.exe --help` |
| DirectX 12 overlay backend (ADR-064) | `umf_test.exe` (`overlay_dx12`) | Headless WARP DX12 (`IID_IDXGIAdapter`), unverified-queue fail-closed refusal (0 frames), COMPUTE queue rejection, two-DIRECT-queue association, 25 rendered frames across two `ResizeBuffers` with frames in flight, and clean Stage A/B quiesce. | `$env:UMF_TEST_ONLY="overlay_dx12"; .\build\RelWithDebInfo\umf_test.exe` |
| Two-tier `.CT` AOB-NOP & Blueprint extractor (ADR-065) | `hexforge_data_test.exe` (`test_ct_import`) | Wildcard normalization, all-wildcard refusal, comment stripping, Tier 1 pure AOB-NOP admission with harmless directives, Tier 2A deduplicated AOB blueprints from complex/Lua/offset scripts, and Tier 2B dynamic symbol struct field extraction. | `$env:HX_DATA_TEST_ONLY="core"; .\build\RelWithDebInfo\hexforge_data_test.exe` |
| Headless CLI & read-only MCP | `hexforge_cli.exe` | `pe-info`, `build-aob`, `migrate-aob`, and `--mcp` stdio JSON-RPC 2.0 handshake, tool listing, tool calls, and refusal of unknown/write tools (`-32601`). | `.\build\RelWithDebInfo\hexforge_cli.exe --version` |
