# Architecture

HexForge is one core split across two programs plus a build-time template:

- `hexforge_tool.exe` — the Studio. Owns the window, scanning, disassembly,
  patch authoring, Find Writes, struct work and trainer export.
- `umf_runtime.dll` — injected into the target. Owns the Lua sandbox, hook and
  trampoline engine, overlay and JSON-RPC server.
- `hexforge_trainer.exe` — the standalone one-file runner template (ADR-035).
  Statically linked against the MSVC CRT, Zydis, Zycore, and Dear ImGui, and
  embeds `umf_runtime.dll`, bundled fonts, and OFL licence texts as RCDATA
  resources. Runs value, AOB, pointer, raw-detour, and Kind 5 Lua cheats with no
  Studio or sibling DLLs installed.

The Studio and the runtime share no address space. They exchange newline-
delimited JSON-RPC over a named pipe. Pure logic (encoder, admission, trainer
model, struct codegen) is header-friendly and compiled into both sides and the
tests.

## Module map

| Module | Purpose | Key files | Public surface | Depends on |
|---|---|---|---|---|
| Studio shell | Window, frame, tab dispatch, hotkeys, close/undo ordering | `tool/app.cpp`, `tool/app_state.hpp`, `tool/ui_*.cpp` | `App`, tab renderers | every tool module |
| Target access | Process/module sessions, memory, write journal | `tool/backend.cpp`, `tool/backend.hpp` | `Target`, `TargetSessionPin` | Win32, Zydis |
| Scanner | Typed and unknown scans, AOB, pointer scan | `tool/backend.cpp`, `src/mem/umf_scan.c`, `tool/pointer_index.cpp` | `Target::scan`, `umf_scan_*` | memory layer |
| Patch admission | Certified PE origin, byte evidence, cave ownership | `tool/patch_admission.cpp`, `tool/leaf_cave.cpp` | `admit_patch`, `recheck_patch_admission`, `admit_leaf_cave` | PE reader, debugger |
| Auto Asm | Script parse, two-pass resolve, body proof, publish, undo | `tool/autoasm.cpp`, `tool/app_worker.cpp`, `tool/ui_autoasm.cpp` | `asm_enable`, `asm_disable`, `replace_instructions` | admission, encoder, target |
| Encoder / disasm | Emit bytes; decode and follow code | `src/mem/umf_asm.c`, `tool/ui_disasm.cpp` | `umf_asm_encode`, `asm_block` | Zydis |
| Debugger watch | Hardware read/write watch, thread-stop barrier, full hit context | `tool/debug_controller.cpp`, `tool/ui_watch.cpp` | `DebugController`, `DebugWatch`, `DebugHit` | Win32 debug API |
| Trampoline engine | Prologue relocation, near pool, unwind, GC | `src/core/hooks/umf_trampoline_builder.c`, `umf_trampoline_pool.c`, `umf_unwind.c` | `umf_build_trampoline_code`, pool API | Zydis, unwind |
| Hook strategies | Inline, IAT/EAT, vtable, HWBP, batch | `src/core/hooks/*.c` | `umf_hook_*` | trampoline engine |
| Lua sandbox | Restricted VM, allocator, hook bridge, reload | `src/sandbox/umf_lua_sandbox.c`, `umf_lua_hook.c`, `umf_lua_reload.c` | `umf_lua_*`, `umf.hook` | Lua 5.4, hooks, IPC |
| IPC | JSON-RPC transport and method dispatch | `src/ipc/umf_ipc.c`, `tool/app_ipc.cpp`, `tool/ipc.cpp` | pipe server/client | memory, sandbox, hooks |
| Overlay | In-game DX11/GDI presentation and input | `src/overlay/*` | present hook, overlay model | DXGI, ImGui |
| Trainer model | Cheat document, `#VERSION` health, export, standalone runner | `tool/trainer.cpp`, `tool/trainer_runner.cpp`, `tool/trainer_layout.cpp`, `tool/cheat_health.cpp`, `tool/ui_health.cpp` | `.hexforge` format, `apply_patch_cheat`, `validate_cheat_health` | admission, target |
| Embedded runtime | Static runtime/font/OFL RCDATA extraction, hash verify, injection, cleanup | `tool/embedded_runtime.cpp`, `tool/fonts.cpp`, `CMakeLists.txt` (generated `.rc`) | `extract_runtime`, `inject_runtime`, `cleanup_runtime` | backend `inject_dll`, IPC |
| Snapshots / diff | Read-only memory capture, chunked semantic diff, `HXSNAP01` persistence | `tool/snapshot.cpp`, `tool/ui_snapshot.cpp` | `capture_snapshot`, `diff_snapshots`, `save_snapshot`/`load_snapshot` | Target read path |
| Entity clustering | Read-only weighted field match from a seed object (cap 200) | `tool/cluster.cpp`, `tool/ui_cluster.cpp` | `sample_seed_fields`, `cluster_from_seed` | Target read path |
| Call tracer | Observation-only detour hook, lock-free 16K ring, histograms/timing/JSON | `src/core/hooks/umf_trace.c`, `tool/ui_trace.cpp` | `umf_trace_*`, IPC `trace*` methods | hook engine, IPC |
| Struct / codegen | Offset layout, RTTI naming, header emit | `tool/struct_codegen.cpp`, `tool/ui_struct.cpp` | `emit_header`, layout checks | Zydis |
| XREF notes | Persistent module+RVA labels and comments | `tool/xref_index.cpp` | `XrefStore` | build stamp |
| Packaging | `.umf` package and table import/tree | `tool/mod_packager.cpp`, `tool/ct_import.cpp`, `tool/ct_tree.cpp` | package read/write, CT tree | manifest, backend |
| Runtime init | Injection entry, mitigation checks, logging | `src/umf_init.c`, `src/mitigations/*`, `src/util/*` | `umf_init` | Win32 |

## Data flows

### Scan

```mermaid
flowchart LR
  UI[Scanner tab] -->|type, compare, value| T[Target]
  T --> M[Memory layer]
  M --> S[Scan engine]
  S -->|bounded candidate list| T
  T --> UI
```

### Patch admission and publish

```mermaid
flowchart LR
  A[Auto Asm script] --> P[Parser and two-pass resolve]
  P --> E[Encoder]
  P --> C[Cave allocation]
  C --> AD[Patch admission]
  E --> AD
  AD -->|certificate or refusal| W[Target write]
  W -->|threads stopped, readback| R[Retained undo record]
  R --> D[Disable: exact restore]
```

### Hook install

```mermaid
flowchart LR
  L[Lua umf.hook] --> H[Hook registry]
  H --> B[Stub builder]
  H --> T[Trampoline builder]
  T --> N[Near pool]
  B --> P[Target patch]
  P --> H
  N --> U[Unwind registration]
```

### IPC round trip

```mermaid
sequenceDiagram
  participant UI as Studio
  participant Pipe as Named pipe
  participant RT as Runtime
  participant Lua as Lua sandbox
  UI->>Pipe: JSON-RPC request (<= 1 MiB line)
  Pipe->>RT: dispatch allowlisted method
  RT->>Lua: run chunk or query
  Lua-->>RT: result
  RT-->>Pipe: JSON-RPC response (<= 64 KiB)
  Pipe-->>UI: poll result
```

### Trainer export

```mermaid
flowchart LR
  Doc[Trainer document] --> V[Validate entries]
  V --> S[Serialize .hexforge]
  S --> R[Runner template]
  R --> X[Standalone trainer .exe]
  X -->|AOB resolve, pointer chain| G[Target]
```

### Lifecycle

```mermaid
stateDiagram-v2
  [*] --> Detached
  Detached --> Attached: attach
  Attached --> Injected: inject runtime
  Injected --> Evaluated: eval Lua / install hook
  Evaluated --> Injected: unhook / reload
  Injected --> Attached: detach runtime
  Attached --> Detached: close target
  Evaluated --> Detached: target exit
```

## Invariants

1. A target write happens only after admission, with target threads stopped.
2. Every byte written is snapshotted; undo restores it exactly or reports a
   recovery obligation.
3. A published cave is retained until that exact process exits.
4. A refusal writes nothing and returns a reason.
5. The Lua exec lock serializes callbacks, eval and teardown.
6. Every parser and transport has an explicit bound.

## Generated file tree

The block below is rewritten by `tools/update_map.ps1`. Do not edit it by hand.

<!-- BEGIN GENERATED FILE TREE -->
```text
HexForge/
  AGENTS.md
  README.md
  CONTRIBUTING.md
  ACCESSIBILITY.md
  CMakeLists.txt
  CMakePresets.json
  vcpkg.json
  LICENSE
  include/
    umf/
      umf.h
      umf_asm.h
      umf_dr_slots.h
      umf_ptrmath.h
  src/
    core/
      hooks/
        umf_dll_watchdog.c
        umf_eat.c
        umf_hook_batch.c
        umf_hook_registry.c
        umf_hwbp.c
        umf_iat.c
        umf_profiler.c
        umf_thread_freezer.c
        umf_trace.c
        umf_trampoline_builder.c
        umf_trampoline_pool.c
        umf_unwind.c
        umf_veh_watch.c
        umf_veh_watch.h
        umf_vtable.c
        umf_xfg.c
    discovery/
      umf_discovery.c
    ipc/
      umf_ipc.c
    launcher/
      umf_launcher.c
    mem/
      umf_aob.c
      umf_asm.c
      umf_ct.c
      umf_mem.c
      umf_scan.c
    mitigations/
      umf_mitigations.c
    mods/
      umf_manifest.c
      umf_mod_loader.c
    overlay/
      umf_overlay_dx11.cpp
      umf_overlay_dx12.cpp
      umf_overlay_dx12.hpp
      umf_overlay_gdi.c
      umf_overlay_model.c
      umf_overlay_model.h
    proxy/
      umf_proxy.c
    sandbox/
      umf_lua_hook.c
      umf_lua_reload.c
      umf_lua_sandbox.c
    util/
      umf_arch.c
      umf_crash.c
      umf_launch.c
      umf_log.c
      umf_platform.c
    umf_init.c
  tool/
    aob_migrator.cpp
    aob_migrator.hpp
    app.cpp
    app_ipc.cpp
    app_ipc.hpp
    app_patch.cpp
    app_patch.hpp
    app_runtime.hpp
    app_selftest.cpp
    app_selftest.hpp
    app_state.hpp
    app_utils.cpp
    app_utils.hpp
    app_worker.cpp
    app_worker.hpp
    asm_docs.hpp
    autoasm.cpp
    autoasm.hpp
    backend.cpp
    backend.hpp
    brand.hpp
    call_graph.cpp
    call_graph.hpp
    cheat_health.cpp
    cheat_health.hpp
    cli_main.cpp
    cluster.cpp
    cluster.hpp
    code_editor.cpp
    code_editor.hpp
    code_effects.cpp
    code_effects.hpp
    ct_import.cpp
    ct_import.hpp
    ct_tree.cpp
    ct_tree.hpp
    debug_controller.cpp
    debug_controller.hpp
    embedded_runtime.cpp
    embedded_runtime.hpp
    entity_split.cpp
    entity_split.hpp
    fonts.cpp
    fonts.hpp
    hexforge.rc
    hook_expr.cpp
    hook_expr.hpp
    ipc.cpp
    ipc.hpp
    leaf_cave.cpp
    leaf_cave.hpp
    lua_docs.hpp
    lua_text.cpp
    lua_text.hpp
    mod_packager.cpp
    mod_packager.hpp
    patch_admission.cpp
    patch_admission.hpp
    pe_target.cpp
    pe_target.hpp
    pointer_index.cpp
    pointer_index.hpp
    project.cpp
    project.hpp
    ptrmap_io.cpp
    ptrmap_io.hpp
    re_workflows.cpp
    re_workflows.hpp
    recipe.cpp
    recipe.hpp
    region_timeline.cpp
    region_timeline.hpp
    signature.cpp
    signature.hpp
    snapshot.cpp
    snapshot.hpp
    string_replace.cpp
    string_replace.hpp
    struct_codegen.cpp
    struct_codegen.hpp
    symbol_store.cpp
    symbol_store.hpp
    theme.cpp
    theme.hpp
    theme_id.hpp
    timer_scale.cpp
    timer_scale.hpp
    trainer.cpp
    trainer.hpp
    trainer_layout.cpp
    trainer_layout.hpp
    trainer_runner.cpp
    ui_autoasm.cpp
    ui_cluster.cpp
    ui_disasm.cpp
    ui_health.cpp
    ui_help.cpp
    ui_log.cpp
    ui_memorymap.cpp
    ui_modules.cpp
    ui_runtime.cpp
    ui_scanner.cpp
    ui_settings.cpp
    ui_snapshot.cpp
    ui_struct.cpp
    ui_struct.hpp
    ui_tabs.hpp
    ui_trace.cpp
    ui_trainer.cpp
    ui_trainer.hpp
    ui_watch.cpp
    update_check.cpp
    update_check.hpp
    xref_index.cpp
    xref_index.hpp
  tests/
    generated/
      player_sample_golden.h
    mod_native/
      native_mod.c
    plugin/
      test_plugin.c
    bench_scan.cpp
    heavy_lua_stress.lua
    patch_fixture.asm
    patch_fixture.cpp
    patch_fixture.hpp
    probe_32bit.cpp
    probe_code_write.cpp
    probe_practice.cpp
    run_heavy.ps1
    test_aob.c
    test_arch.c
    test_asm.c
    test_backend.cpp
    test_backend.hpp
    test_call_graph.cpp
    test_cheat_health.cpp
    test_cluster.cpp
    test_completing_debugger.hpp
    test_crash.c
    test_ct.c
    test_ct_import.cpp
    test_ct_tree.cpp
    test_debug_controller.cpp
    test_debug_controller.hpp
    test_debugger_native.cpp
    test_debugger_native.hpp
    test_discovery.cpp
    test_dll_watchdog.c
    test_eat.c
    test_embedded_runtime.cpp
    test_framework.h
    test_gdi_overlay.c
    test_hook_expr.cpp
    test_hook_inline.c
    test_hook_races.c
    test_hwbp.c
    test_iat.c
    test_injection.cpp
    test_injection.hpp
    test_ipc.c
    test_launch.c
    test_log.c
    test_lua_hook.c
    test_lua_reload.c
    test_lua_text.cpp
    test_main.c
    test_manifest.c
    test_mem.c
    test_mitigations.c
    test_mod_loader.c
    test_mod_packager.cpp
    test_overlay_dx11.cpp
    test_overlay_dx12.cpp
    test_overlay_model.cpp
    test_patch_admission.cpp
    test_patch_admission.hpp
    test_pe_target.cpp
    test_pointer_index.cpp
    test_pointer_index.hpp
    test_profiler.c
    test_project.cpp
    test_proxy.c
    test_re_workflows.cpp
    test_runtime_unload.cpp
    test_scan.c
    test_script_native.hpp
    test_signature.cpp
    test_snapshot.cpp
    test_struct_codegen.cpp
    test_struct_codegen.hpp
    test_suite_selection.ps1
    test_symbols.cpp
    test_timer_scale.cpp
    test_trace.cpp
    test_trainer.cpp
    test_trainer.hpp
    test_trainer_layout.cpp
    test_trampoline_pool.c
    test_ui_stack.cpp
    test_veh_watch_native.cpp
    test_vtable.c
    test_xfg.c
    test_xref_index.cpp
  samples/
    umf_host/
      umf_host.c
  tools/
    gen_index.py
    update_map.ps1
  docs/
    audits/
      v2.1.0-audit.md
    demo/
      re3_20_option_plan.md
    images/
    releases/
      v1.1.0.md
      v1.2.0.md
      v1.2.1.md
      v2.0.0.md
      v2.1.0.md
      v2.2.0.md
      v2.3.0.md
      v2.3.1.md
      v2.4.0.md
      v2.4.1.md
      v2.5.0.md
      v2.6.0.md
      v2.7.0.md
      v2.8.0.md
    ARCHITECTURE.md
    DEBUG_PLAYBOOK.md
    DECISIONS.md
    ROADMAP.md
    SYMBOLS.md
    TEST_MAP.md
```
<!-- END GENERATED FILE TREE -->

## Generated dependency graph

Edges are drawn from local `#include` directives, grouped by module. The block
below is rewritten by `tools/update_map.ps1`.

<!-- BEGIN GENERATED DEPENDENCY GRAPH -->
```mermaid
flowchart LR
  n0["include"]
  n1["src/core"]
  n2["src/discovery"]
  n3["src/ipc"]
  n4["src/launcher"]
  n5["src/mem"]
  n6["src/mitigations"]
  n7["src/mods"]
  n8["src/overlay"]
  n9["src/proxy"]
  n10["src/root"]
  n11["src/sandbox"]
  n12["src/util"]
  n13["tool"]
  n1 -->|17| n0
  n2 --> n0
  n3 --> n0
  n3 --> n1
  n3 --> n8
  n4 --> n0
  n5 -->|5| n0
  n6 --> n0
  n7 -->|2| n0
  n8 -->|4| n0
  n9 --> n0
  n10 --> n0
  n10 --> n1
  n11 -->|5| n0
  n12 -->|5| n0
  n13 -->|4| n0
```
<!-- END GENERATED DEPENDENCY GRAPH -->

## Extending safely

- **New tab:** renderer in `tool/ui_<name>.cpp`, declaration in
  `tool/ui_tabs.hpp`, dispatch entry in `tool/app.cpp`, sources in
  `CMakeLists.txt`.
- **New Lua method:** implement in `src/sandbox/umf_lua_hook.c`, register it in
  the `umf` table, add an IPC method only if the Studio must call it, and test in
  `tests/test_lua_hook.c`.
- **New admission rule:** add it to `tool/patch_admission.cpp` with a named
  refusal and extend `tests/test_patch_admission.cpp`; record the decision in
  `docs/DECISIONS.md`.
- **New test suite:** add the target in `CMakeLists.txt`, add the binary to
  `tests/run_heavy.ps1` and `.github/workflows/ci.yml`, then map it in
  `docs/TEST_MAP.md`.
