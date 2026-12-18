# AGENTS.md — HexForge contributor and agent map

HexForge is a Windows x64 memory toolkit and trainer framework. It scans memory,
disassembles code, publishes certified code patches, installs relocating
trampolines, and runs a sandboxed Lua engine inside the target. This file is the
five-minute orientation. Read it before opening a file.

## The one-paragraph architecture

`hexforge_tool.exe` is the Studio: Dear ImGui + DX11, scanner, disassembler,
struct dissector, Auto Asm, Find Writes, trainer authoring and export.
`umf_runtime.dll` is injected into the target: Lua sandbox, hook/trampoline
engine, overlay, and a named-pipe JSON-RPC server. The two talk over the pipe.
Pure logic (encoder, admission, trainer model, codegen) lives in headers and is
compiled into both the tools and the tests. Everything that writes to a target is
fail-closed: certified origin, thread-stopped write, exact byte undo, retained
cave lifetime.

## Repository map

| Path | What lives there |
|---|---|
| `include/umf/umf.h` | Public runtime API: hooks, trampolines, scan, Lua, IPC, mitigations. |
| `include/umf/umf_asm.h` | Dependency-free x64 encoder used by scripts, caves and tests. |
| `src/core/hooks/` | Hook strategies: inline/trampoline, IAT/EAT/vtable, HWBP, batch, unwind. |
| `src/mem/` | Memory layer, scanner, AOB, assembler, pointer/CT data. |
| `src/sandbox/` | Lua sandbox, hook bridge, hot reload, allocator budget. |
| `src/ipc/` | JSON-RPC pipe server (newline-delimited, 1 MiB request line). |
| `src/overlay/` | DX11 and GDI overlay backends. |
| `src/mods/`, `src/proxy/`, `src/launcher/` | Mod loader/manifest, proxy DLL generator, launcher. |
| `tool/` | Studio: `app*.cpp/hpp`, `ui_*.cpp`, `backend`, `autoasm`, `debug_controller`. |
| `tool/theme.*`, `tool/fonts.*`, `assets/fonts/` | One shared palette and font loader compiled into both the Studio and the exported trainer; `#THEME` in the trainer document. |
| `tool/patch_admission.*`, `tool/leaf_cave.*` | Certified patch admission and leaf-cave proofs. |
| `tool/trainer*`, `tool/trainer_runner.cpp`, `tool/embedded_runtime.*` | Trainer model, `#VERSION` health, export, standalone runner, and embedded runtime extraction/injection. |
| `tool/snapshot.*`, `tool/cheat_health.*`, `tool/cluster.*` | v2.0.0 Analysis Suite pure logic: read-only snapshots/diffs, cheat health validation, entity clustering. |
| `tests/` | Headless suites and fixtures; `tests/run_heavy.ps1` is the release gate. |
| `docs/` | Living map: decisions, architecture, playbook, symbols, test map. |
| `arch/` | Author-only engineering archive; excluded from the published tree. |

## Subsystem quick reference

| Subsystem | Primary files | Public surface | Tests |
|---|---|---|---|
| Scanner | `src/mem/umf_scan.c`, `src/mem/umf_mem.c`, `tool/backend.cpp` | `umf_scan_*`, `Target::scan` | `tests/test_scan.c`, `tests/bench_scan.cpp` |
| Pointer index | `tool/pointer_index.*` | index format and chain resolution | `tests/test_pointer_index.cpp` |
| Struct / codegen | `tool/struct_codegen.*`, `tool/ui_struct.cpp` | C++ header with `offsetof` asserts | `tests/test_struct_codegen.cpp` |
| Patch admission | `tool/patch_admission.*`, `tool/leaf_cave.*` | `admit_patch`, `recheck_patch_admission` | `tests/test_patch_admission.cpp` |
| Auto Asm | `tool/autoasm.*`, `tool/app_worker.cpp`, `tool/ui_autoasm.cpp` | `asm_enable`, `asm_disable`, `replace_instructions` | `tests/test_asm.c`, selftest |
| Disasm / xref notes | `tool/ui_disasm.cpp`, `tool/xref_index.*` | decode, follow, label/comment store | `tests/test_xref_index.cpp` |
| Debugger / Find Writes | `tool/debug_controller.*`, `tool/backend.cpp`, `tool/ui_watch.cpp` | `DebugController`, `DebugWatch`, `DebugHit` (full context + stack) | `tests/test_debug_controller.cpp`, `tests/test_debugger_native.cpp` |
| Trampoline engine | `src/core/hooks/umf_trampoline_*`, `umf_unwind.c` | `umf_build_trampoline_code`, pool, GC | `tests/test_trampoline_pool.c`, `tests/test_hook_inline.c` |
| Lua sandbox | `src/sandbox/umf_lua_*` | `umf.*` Lua API, `umf.hook` (observational default, opt-in `{mutate=true}` ctx), `umf.unhook`, `umf.call_original` | `tests/test_lua_hook.c`, `tests/test_lua_reload.c` |
| IPC | `src/ipc/umf_ipc.c`, `tool/app_ipc.cpp`, `tool/ipc.cpp` | JSON-RPC methods | `tests/test_ipc.c` |
| Overlay | `src/overlay/*`, `src/core/hooks/umf_vtable.c` | Present hook, input | `tests/test_overlay_dx11.cpp`, `tests/test_gdi_overlay.c` |
| Trainer | `tool/trainer.*`, `tool/trainer_runner.cpp`, `tool/embedded_runtime.*`, `tool/ui_trainer.cpp` | `.hexforge` document, export, one-file runner with embedded runtime/Lua | `tests/test_trainer.cpp`, `tests/test_trainer_layout.cpp`, `tests/test_embedded_runtime.cpp` |
| Snapshots / diff | `tool/snapshot.*`, `tool/ui_snapshot.cpp` | read-only capture, semantic diff, `HXSNAP01` persistence | `tests/test_snapshot.cpp` |
| Cheat health | `tool/cheat_health.*`, `tool/ui_health.cpp` | `#VERSION` metadata, Healthy/Changed/Broken validation | `tests/test_cheat_health.cpp` |
| Entity clustering | `tool/cluster.*`, `tool/ui_cluster.cpp` | read-only weighted field match from a seed (cap 200) | `tests/test_cluster.cpp` |
| Call tracer | `src/core/hooks/umf_trace.c`, `tool/ui_trace.cpp` | observation-only detour, 16K lock-free ring, histograms/timing/JSON | `tests/test_trace.cpp` |
| Codegen / xref | `tool/struct_codegen.*`, `tool/xref_index.*` | header emit, annotation persistence | `tests/test_struct_codegen.cpp`, `tests/test_xref_index.cpp` |
| Packager / CT tree | `tool/mod_packager.*`, `tool/ct_*` | `.umf` package, table import/tree | `tests/test_mod_packager.cpp`, `tests/test_ct*.cpp` |

## Build

Prerequisites: Windows 10/11 x64, Visual Studio 2022 C++ workload, CMake >= 3.21,
vcpkg with `VCPKG_ROOT` set.

```powershell
$env:VCPKG_ROOT = "C:\path\to\vcpkg"
# first time only (existing build/ tree already configured):
cmake --preset x64-debug
cmake --build build --config Debug --parallel
```

Release-shaped build (what CI uses):

```powershell
cmake --preset x64-release
cmake --build build --config RelWithDebInfo --parallel
```

Artifacts: `build\Debug\` or `build\RelWithDebInfo\` — `hexforge_tool.exe`,
`umf_runtime.dll`, `hexforge_trainer.exe`, test binaries.

## Test

Fast, targeted (use `UMF_TEST_ONLY` / `HX_DATA_TEST_ONLY` to narrow):

```powershell
.\build\Debug\umf_test.exe                       # runtime + Lua + IPC + hooks
$env:UMF_TEST_ONLY = "lua_hook"; .\build\Debug\umf_test.exe
.\build\Debug\hexforge_data_test.exe            # data/backend/model suites
$env:HX_DATA_TEST_ONLY = "core"; .\build\Debug\hexforge_data_test.exe
```

Full gate before a PR:

```powershell
.\build\Debug\hexforge_tool.exe --selftest
.\build\Debug\hexforge_data_test.exe
.\build\Debug\umf_test.exe
.\build\Debug\hexforge_patch_admission_test.exe
.\build\Debug\hexforge_controller_test.exe
.\build\Debug\hexforge_ui_stack_test.exe
.\build\Debug\hexforge_injection_test.exe
.\build\Debug\hexforge_debugger_native_test.exe
.\build\Debug\hexforge_code_write_probe.exe
.\build\Debug\hexforge_32bit_probe.exe
.\build\Debug\hexforge_scan_bench.exe
```

Release gate (repeats everything, checks timeouts and crash dumps):

```powershell
.\tests\run_heavy.ps1 -Config RelWithDebInfo -Build -Iterations 3
```

`studio-selftest` is `requireAdministrator`, so run the gate from an elevated
shell. The documented native-debugger timing flake (three `prior count watch 1`
lines plus their 826-checks summary) makes three suites report `[FAIL]` on some
hosts; `-AllowKnownNativeDebuggerFlake` tolerates exactly those marker lines and
nothing else. The default gate stays strict, and the switch still fails on any
other `[FAIL]`, crash dump, timeout or unknown exit code.

Do not mark a suite passed from a different configuration or an advisory run.
`hexforge_debugger_native_test` and `umf_test` include timing-dependent checks;
record the host condition when a failure looks environment-dependent.

## Run

```powershell
.\build\Debug\hexforge_tool.exe
```

1. Attach to a target. 2. Scan a typed value and narrow it. 3. Add to Trainer or
Find Writes. 4. For code cheats: Disasm -> NOP / cave / Auto Asm. 5. Inject the
runtime for Lua, overlay and hooks. 6. Export a standalone trainer from the
Trainer tab.

## Conventions

- **Languages:** runtime is C11; Studio is C++17. Match the surrounding style.
- **Dependencies:** none without a `vcpkg.json` entry and a stated reason.
- **No third-party product names** in new docs, UI copy, comments or tests.
  Use neutral terms: auto-assembler script, external disassembler, struct tool.
- **Safety is non-negotiable.** Never write before admission, never free a
  retained cave under a live target, never ignore a failed undo, never turn a
  refusal into a best-effort success.
- **Errors:** return a reason; refuse with nothing written. A partial write is a
  recovery obligation, not a warning.
- **Threads:** UI work stays on the UI thread; target writes happen through the
  debugger reservation with threads stopped; the Lua exec lock serializes
  callbacks, eval and teardown.
- **Budgets:** every parser and transport has an explicit bound (source size,
  mappings, threads, line length, heap). Do not add an unbounded loop.
- **Tests:** every behavior change gets a test; a bug fix gets a test that would
  have failed before. Prefer fixtures over a real game.
- **Docs:** if you add, move or rename a file, run `tools/update_map.ps1` and
  commit the regenerated map with the change.

## Where to look when...

| Question | Start here |
|---|---|
| Why is a cave body refused? | `tool/autoasm.cpp` (`verify_cave_body`), `tool/code_effects.cpp`, ADR-025 |
| Why is a patch refused? | `tool/patch_admission.cpp`, `docs/DECISIONS.md` ADR-002/013 |
| Why did Find Writes kill the target? | `tool/debug_controller.cpp`, ADR-004/012, `docs/DEBUG_PLAYBOOK.md` |
| Why does a Lua hook not change behavior? | `src/sandbox/umf_lua_hook.c`, ADR-003/024 |
| Why did a scan return nothing? | `src/mem/umf_scan.c`, `tool/backend.cpp`, playbook |
| Why is a trampoline allocation failing? | `src/core/hooks/umf_trampoline_pool.c`, ADR-014 |
| Why does an exported trainer use a different theme? | `tool/theme.cpp`, `tool/trainer.cpp` (`#THEME`), ADR-030 |
| Why did a snapshot capture or diff refuse? | `tool/snapshot.cpp`, `tool/ui_snapshot.cpp`, ADR-031 |
| Why is a cheat marked Changed or Broken? | `tool/cheat_health.cpp`, `tool/ui_health.cpp`, ADR-032 |
| Why did entity clustering cap or return no matches? | `tool/cluster.cpp`, `tool/ui_cluster.cpp`, ADR-033 |
| Why did the call tracer refuse or miss hits? | `src/core/hooks/umf_trace.c`, `tool/ui_trace.cpp`, ADR-034 |
| Why did a standalone trainer fail to extract/inject its runtime? | `tool/embedded_runtime.cpp`, `tool/trainer_runner.cpp`, `tool/backend.cpp`, ADR-035, `docs/DEBUG_PLAYBOOK.md` |
| Where is a symbol defined? | `docs/SYMBOLS.md` |
| Which test covers this feature? | `docs/TEST_MAP.md` |
| How is the whole thing wired? | `docs/ARCHITECTURE.md` |

## Living documents

- `docs/DECISIONS.md` — why the architecture is shaped this way (ADR log).
- `docs/ARCHITECTURE.md` — component map, data flows, generated file tree.
- `docs/DEBUG_PLAYBOOK.md` — symptom -> cause -> first check -> command.
- `docs/SYMBOLS.md` — generated index of exported/defined symbols.
- `docs/TEST_MAP.md` — feature -> test binary -> test -> what it proves.

`tools/update_map.ps1` regenerates `docs/SYMBOLS.md` and the file-tree block in
`docs/ARCHITECTURE.md` and verifies every referenced path and local link. CI runs
it with `-Check`; a stale map fails the build.
