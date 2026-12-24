# <picture><source media="(prefers-color-scheme: dark)" srcset="tool/hexforge.png" /><source media="(prefers-color-scheme: light)" srcset="tool/hexforge.png" /><img src="tool/hexforge.png" alt="HexForge" width="101" height="101" align="absmiddle" /></picture> &nbsp;HexForge
**A native, fail-closed Windows x64 reverse-engineering workbench and standalone trainer framework — AVX2 memory scanner, Zydis-powered Auto Asm & Lua IDEs, relocating trampoline hook engine, hardware Find Writes, struct dissector, snapshots/semantic diff, call tracer, DX11 overlay, and single-file static trainer export.**

[![release](https://img.shields.io/badge/release-v2.4.1-7D5CFF?style=flat-square)](https://github.com/SpectralZero/HexForge/releases/tag/v2.4.1)
![platform](https://img.shields.io/badge/platform-Windows%20x64-0078D6?style=flat-square)
![language](https://img.shields.io/badge/language-C17%20%2F%20C%2B%2B20-00599C?style=flat-square)
![build](https://img.shields.io/badge/build-CMake%20%2B%20vcpkg-064F8C?style=flat-square)
![runtime](https://img.shields.io/badge/runtime-DirectX%2011-107C10?style=flat-square)
![license](https://img.shields.io/badge/license-MIT-yellow?style=flat-square)

> Built by **[SpectralZero](https://github.com/SpectralZero)** for any Windows process you own or are authorized to analyze.
> See the **[v2.4.1 Release Notes](docs/releases/v2.4.1.md)** and **[Architecture Decisions (ADR-001..ADR-053)](docs/DECISIONS.md)**.

[Highlights](#highlights) · [Screenshots](#screenshots) · [Architecture](#architecture) · [Themes](#appearance--re-themes) · [Build](#build) · [Quick Start](#quick-start) · [Lua API](#lua-api-injected-sandbox) · [Safety Model](#safety-model) · [Testing](#testing) · [Known Limitations](#known-limitations)

---

## Why HexForge

Most memory tools stop at scanning and poking values. HexForge is a complete **live-process reverse-engineering workbench** engineered with strict fail-closed discipline:

1. **Discover** — scan gigabytes of memory with AVX2 fast paths, diff full-process snapshots without guessing types, or cluster peer objects from a single seed.
2. **Trace & Dissect** — catch exact writers with hardware breakpoints (full GP/XMM + stack context), disassemble with Zydis (`< Back` / `Fwd >`, static rel32 callers, `.asm`/`.map` export), dissect live structs with RTTI and `offsetof`/`sizeof` C++ codegen, or profile hot functions at `< 0.1 µs/call` with the observation-only call tracer.
3. **Patch & Script** — author code caves in a syntax-highlighted Auto Asm IDE (live per-line byte preview, autocomplete, hover ISA docs), or inject the statically linked Lua 5.4 runtime (`umf_runtime.dll`) for up to 128 relocating trampoline hooks, opt-in register mutation, and DX11 overlays.
4. **Ship** — export a **single self-contained `.exe` trainer** with static CRT/dependencies, embedded runtime/fonts/OFL licences, `#THEME`, `#LAYOUT`, and `#VERSION` build health validation — zero side DLLs and no Studio required on the host.

Every mutation path is **fail-closed**: patch sites are decoded and certified before writing, writes execute under a thread-stopped debugger barrier, original bytes are restored exactly on disable, and published caves are never freed under a live target.

---

## Highlights

| Subsystem | Capabilities |
|---|---|
| **Scanner & Hex** | Typed scans (`int8`–`int64`, `float`, `double`) with AVX2 fast paths, RAM-aware unknown scans, AOB byte signatures, UTF-8/UTF-16 strings; Hex viewer with `module+offset` navigation, Live change flash, inline hex/ASCII search, Data Inspector, and `Copy as hex / C array`. |
| **Static PE & Patching** | Open PE32/PE32+ `.exe`/`.dll`/`.sys` files from disk via `TargetOps` (ADR-039) — Scanner, Disasm, Hex, Exports, Struct, and Call Graph work without launching the binary; stage non-destructive byte/NOP patches with exact undo and **Save Patched Copy As…** with `CheckSumMappedFile` recalculation and Authenticode warnings (ADR-042). |
| **Snapshots & Diff** | Read-only memory-mapped streaming capture (`4 MiB` buffer) and 64 KiB-aligned sliding-window `MapViewOfFile` diff (`~40 MiB` peak RAM even on multi-GB captures, ADR-038), semantic diff (`Auto` / `Hex` / `Int` / `Float`), `.txt`/`.json` export, and bounded `HXSNAP01` persistence. |
| **Workspace (`.hxproj`)** | Per-target `HXPROJ1` session workspaces (ADR-051) referencing xrefs, structs, trainer, snapshots, traces, and symbols by relative path — single source of truth, target-identity gating, `--project <path>` CLI launch, and fail-closed cheat sanitization (never auto-enables freezes, patches, or Lua on load). |
| **Find Writes** | External hardware breakpoints (default) and opt-in in-process **VEH+DR0** (ADR-053) with shared DR0–DR3 slot arbitration, 15 ms sweep + exact baseline restore, and permanent-VEH Stage B interlock; captures full GP/XMM registers, 4-word stack snapshot, one-click copy, `Generate Lua hook (this hit)` (ADR-046), and direct `Struct[rcx]` / `Hex[rcx]` / `Cluster[rcx]` / `Make AOB` / `+NOP` routes. |
| **Disassembly & Call Graph** | Zydis x64 decoder with `module+offset` navigation, `< Back` / `Fwd >` history, `Compact` row density, inline local **PDB symbols** (`dbghelp`, ADR-040), persistent module+RVA labels/notes, `.pdata` **Functions browser** & cycle-safe 2-hop **Static Call Tree** (ADR-041), `.asm`/`.map` export, and Lua hook codegen (ADR-046). |
| **Auto Asm IDE** | Syntax-highlighted x64 editor with line-number error jump, autocomplete, hover ISA docs (~80 mnemonics), cached per-line byte preview, `Ctrl+F`/`H`/`Z`/`Y`, reference & templates sidebar, `#error` fail-closed guards, and `Check` / `Enable` / `Disable`. |
| **Hook Engine** | Relocating trampoline builder (RIP-relative rebasing, absolute branch lifting) with register- and flag-preserving stubs safe at mid-function sites, supporting up to **128 simultaneous Lua hooks** and **32 per-frame callbacks**. |
| **Lua IDE & Sandbox** | Shared syntax-highlighted Lua 5.4 IDE, interactive `umf.*` API browser (43 APIs), Generic RE Cookbook, snippet library, persisted 500-line REPL history, injected async sandbox (`64 MiB` heap / `100M` instruction budget), and fail-closed **De-inject runtime** (Stage A deactivate + Stage B verified `FreeLibraryAndExitThread`, ADR-052). |
| **Call Tracer & Trace Diff** | Observation-only C-speed detour tracer (`~93 ns/call`, 64-frame TLS shadow stack for recursion) with configurable lock-free ring (`4096..65536`), per-register/return histograms, bucketed `r²` correlations, entry-to-entry timing, JSON export, and **Trace Diff** (Baseline A vs Action B, ADR-044). |
| **Entity Clustering** | Weighted read-only peer discovery from a seed object (`Cluster [rcx]` in Find Writes or Struct), capped at 200 matches, with per-field distinctiveness weights, offset picker, and explicit bulk actions. |
| **Struct Dissector** | Live field type inference, RTTI class detection, editable struct/field names, `+ field` modal, **Baseline Diff (`Changed only`)** & side-by-side **Compare B** instance view (ADR-045), pointer `Follow` / `< Back`, `.hxs` layouts, and C++ header export with `static_assert(sizeof)` & `offsetof`. |
| **Cheat Health** | Optional `#VERSION` metadata (PE `TimeDateStamp`, image hash, masked AOB, live bytes) with read-only `OK` / `Changed` / `Broken` / `Paused` / `Unknown` validation and near-match AOB suggestions in both Studio and exported trainers. |
| **Trainer & Export** | Value, pointer-chain, AOB-NOP, code-cave, and Kind 5 Lua entries with multi-select, display sort, search/`[Category]` grouping, `Ctrl+Z` undo, hotkey map, Export Preparation modal, and **one-file static `.exe` export** carrying the embedded runtime, fonts, `#THEME`, and `#LAYOUT`. |
| **Appearance** | Nine curated dark RE-tool themes (`Obsidian` default) with fixed brand violet `#7D5CFF`, per-theme syntax tokens, live switching, `hexforge.ini` persistence, and bundled **Inter** + **JetBrains Mono** fonts. |

---

## Screenshots

### Auto Asm IDE — Syntax Highlighting, Live Byte Preview & Templates
![Auto Asm IDE](docs/images/3.png)

### In-Process Lua IDE — `umf.*` Autocomplete & Generic RE Cookbook
![Lua IDE and RE Cookbook](docs/images/2.png)

### Snapshots & Semantic Diff — `Auto` / `Hex` / `Int` / `Float` Views
![Snapshots and Semantic Diff](docs/images/4.png)

### Find Writes — Hardware Breakpoint Hit Context, Registers & Stack
![Find Writes Hit Context](docs/images/6.png)

### Live Struct Dissector & C++ Header Export
![Struct Dissector](docs/images/7.png)

### Entity Clustering from a Seed Object
![Entity Clustering](docs/images/5.png)

### Obsidian RE Theme & Built-in Expert Reference
![Obsidian Theme and Expert RE Help](docs/images/1.png)

### DirectX 11 In-Game Overlay
![HexForge DX11 In-Game Overlay](docs/images/overlay.png)

---

## Architecture

HexForge separates external analysis (Studio) from optional in-process execution (Runtime) over a newline-delimited JSON-RPC named pipe:

```mermaid
flowchart LR
  subgraph Studio["hexforge_tool.exe (Studio — dynamic)"]
    UI["Dear ImGui + DX11 (18 tabs)"]
    SCAN["AVX2 Scanner / Snapshots / Cluster / Struct"]
    AUTO["Auto Asm + Certified Patch Admission"]
    DBG["DebugController / Find Writes"]
  end
  subgraph Target["Target Process (x64)"]
    RT["umf_runtime.dll (static CRT/Zydis/Lua/ImGui)"]
    LUA["Lua 5.4 Async Sandbox (128 hooks)"]
    HK["Relocating Trampoline Engine + Call Tracer"]
    OVL["DX11 / GDI Overlay"]
    IPC[("\\\\.\\pipe\\umf-studio-PID")]
  end
  UI <-->|"JSON-RPC (1 MiB cap)"| IPC
  IPC <--> RT
  RT --> LUA
  RT --> HK
  RT --> OVL
  AUTO -->|"thread-stopped writes + exact undo"| Target
  DBG -->|"hardware breakpoints (opt-in)"| Target
```

- **`hexforge_tool.exe`** — the Studio (multi-file, dynamically linked): scanning, snapshots, clustering, disassembly, patching, call tracing, struct dissection, trainer authoring, and export.
- **`umf_runtime.dll`** — injectable runtime (**statically linked** `/MT` CRT, Zydis, Zycore, Lua 5.4, Dear ImGui; Windows system DLLs only): Lua sandbox, hook/trampoline engine, call tracer, overlay, and IPC server.
- **`hexforge_trainer.exe`** — standalone one-file trainer template (**statically linked**, Windows system DLLs only): embeds `umf_runtime.dll` (RCDATA `201`), Inter & JetBrains Mono fonts, SIL OFL licences, `#THEME`, `#LAYOUT`, `#VERSION`, and all five cheat kinds.

### Project Structure

| Path | Responsibility |
|---|---|
| `tool/app.cpp` | Orchestrator: DX11 window/frame loop, tab dispatch, global hotkeys, close/undo ordering, and headless `--selftest` harness. |
| `tool/app_state.hpp` | Shared `App` state across all Studio UI translation units. |
| `tool/app_ipc.cpp` | Named-pipe JSON-RPC client: async Lua submit/poll, overlay sync, hook inspector, and trainer tick. |
| `tool/app_worker.cpp` | Background scan, pointer-scan, and Auto Asm workers with cancellation and progress. |
| `tool/app_patch.cpp` | Verified patch apply/revert, detour installation, `module+offset` resolution, and instruction-block relocation. |
| `tool/code_editor.cpp` | Shared pixel-locked syntax-highlighted editor (Auto Asm & Lua): undo/redo, find/replace, autocomplete, hover docs, per-line hints. |
| `tool/theme.cpp`, `tool/fonts.cpp` | Shared 9-theme RE palette table and resource-first font loader compiled into both Studio and exported trainers. |
| `tool/embedded_runtime.cpp` | FNV-1a hashed RCDATA extraction to `%TEMP%\hexforge-runtime-<hash>.dll`, verified injection, pipe reuse, and reboot-delete fallback. |
| `tool/snapshot.cpp`, `tool/cheat_health.cpp`, `tool/cluster.cpp` | Pure analysis models: `HXSNAP01` capture/diff, `#VERSION` build validation, and weighted entity clustering. |
| `tool/backend.cpp`, `tool/debug_controller.cpp` | Target sessions, memory access, debugger reservation, write journaling, and hardware breakpoints. |
| `tool/autoasm.cpp`, `tool/patch_admission.cpp` | Auto-assembler parser/encoder (`#error`, `alloc`, `assert`, `aobscanmodule`) and certified patch admission proofs. |
| `tool/ui_*.cpp` | Dedicated renderer per Studio tab (18 surfaces). |
| `src/` | C11 `umf_runtime.dll`: relocating trampolines, call tracer (`umf_trace.c`), x64 encoder (`umf_asm.c`), Lua sandbox, overlay, and IPC server. |
| `tests/` | Headless suites and fixtures; `tests/run_heavy.ps1` is the multi-iteration release gate. |

---

## Appearance & RE Themes

Settings provides **nine dark reverse-engineering palettes** — **Obsidian** *(default)*, **Dracula**, **Catppuccin Mocha**, **One Dark Pro**, **Midnight Disasm**, **Phosphor Dark**, **Cobalt Navy**, **Nord**, and **Monokai Pro** — displayed as a 3×3 swatch grid with live syntax-token preview dots and descriptions.

- Brand violet **`#7D5CFF`** stays fixed across every theme; backgrounds, surfaces, text, semantic states, and Auto Asm / Lua syntax tokens adapt per theme.
- Selection persists in `hexforge.ini` and embeds as `#THEME=<slug>` inside exported trainers (loading a document authored in a different theme prompts before switching Studio's palette; unknown slugs default to Obsidian).
- **Inter** (UI) and **JetBrains Mono** (code, hex, disassembly) are bundled under the SIL Open Font License 1.1 and embedded directly into exported trainers.

---

## Build

### Prerequisites

- Windows 10/11 x64
- Visual Studio 2022 (Build Tools or IDE) with **Desktop development with C++**
- [CMake](https://cmake.org/) ≥ 3.25
- [vcpkg](https://github.com/microsoft/vcpkg) with `VCPKG_ROOT` set

Dependencies (Zydis, Zycore, Lua 5.4, Dear ImGui with DX11/Win32 backends) are pinned in `vcpkg.json`. Static dependencies (`x64-windows-static`) are used for `umf_runtime.dll` and `hexforge_trainer.exe`; dynamic (`x64-windows`) is used for `hexforge_tool.exe` and tests.

### Configure & Build

```powershell
$env:VCPKG_ROOT = "C:\path\to\vcpkg"

# Debug
cmake --preset x64-debug
cmake --build build --config Debug --parallel

# Release (RelWithDebInfo — what CI and release packages use)
cmake --preset x64-release
cmake --build build --config RelWithDebInfo --parallel
```

Artifacts land in `build\Debug\` or `build\RelWithDebInfo\`: `hexforge_tool.exe`, `umf_runtime.dll`, and `hexforge_trainer.exe`.

---

## Quick Start

1. Launch `hexforge_tool.exe` *(run elevated for targets that require administrator access)*.
2. **TARGETS** → search by name or PID → **Attach** *(read/write/disasm/snapshots require no DLL injection)*.
3. **Find & inspect:**
   - **Scanner** for typed values, AOBs, or strings; **Snapshots** to diff two process states without guessing types.
   - **Find Writes** to catch shared code touching an address → **Disasm** / **Struct** / **Cluster**.
4. **Patch or script:**
   - **Auto Asm** (`Check` → `Enable` → `Disable`) for certified code caves with exact byte undo.
   - **Inject runtime** → **Runtime** tab for the Lua 5.4 IDE, API browser, RE cookbook, and **Trace** tab for `< 0.1 µs` function call profiling.
5. **Export standalone trainer:**
   - **Trainer** → review **Health** (`Validate All` / `Record version`), hotkeys, and layout → **Export Trainer / Export As…** → produces one self-contained `.exe` requiring no Studio, no side DLLs, and no VC++ redistributable.

---

## Lua API (Injected Sandbox)

```lua
-- Memory read / write & pointer chains
local v   = umf.read_i32(addr)
umf.write_i32(addr, 30)
local ptr = umf.read_ptr_chain(base, 0x10, 0x28, 0x20)

-- Pattern scan & reversible patching
local a = umf.aob("89 41 20 48 8B 7C 24 40", "target.exe")
local _, orig = umf.nop(a, 3)
umf.restore(a, orig)   -- or umf.restore(a) via the undo ring

-- Async, cancellable, scoped scan (type 0..5 = i8,i16,i32,i64,f32,f64)
local h = umf.scan(2, 30, "writable")   -- or "target.exe" or {base=0x..., size=N}
umf.scan_next(h, 3, 30)                 -- 3 = decreased
local hit = umf.scan_addr(h, 0)
umf.scan_free(h)

-- Per-frame callbacks (up to 32) and relocating trampoline hooks (up to 128)
local fid = umf.on_frame(function()
  if umf.read_i32(hit) < 30 then umf.write_i32(hit, 30) end
end)
umf.off_frame(fid)

-- Observation-only default hook (safe at mid-function sites)
local hid = umf.hook(target, function(rcx, rdx, r8, r9)
  umf.log(string.format("rcx=0x%X rdx=%d", rcx, rdx))
end)

-- Opt-in register/float mutation: ctx is the 5th argument
local mid = umf.hook(target, function(rcx, rdx, r8, r9, ctx)
  ctx.xmm0 = ctx.xmm0 * 0.5   -- mutate captured register before original runs
  ctx.skip = false            -- skip original (entry or allow_any only)
end, { mutate = true, allow_any = true })

umf.unhook(mid)               -- true only after target bytes verify restored

-- Experimental, Expert-gated reversible clock scaling (0.25x..4.0x)
umf.speed(2.0)
umf.speed_off()
```

The runtime executes asynchronously on a worker thread (`64 MiB` heap budget, `100M` instruction guard, `os`/`io`/`debug`/`ffi` stripped), keeping the Studio responsive during long scans.

---

## Safety Model

- **Certified admission** — every patch site is decoded with Zydis; instruction boundaries, PE/unwind evidence, stopped expected-byte rechecks, and entry-form proofs must pass before a single byte is written.
- **Thread-stopped writes** — target code is modified only while threads are suspended under the debugger reservation.
- **Exact byte undo** — every patch snapshots original bytes and verifies readback on restore; failed undo is never ignored.
- **Retained cave lifetime** — published cave memory is never freed under a running target; it is released only on target exit.
- **Hardware-aware guards** — snapshot caps scale from host RAM (`GlobalMemoryStatusEx`) and refuse captures exceeding 80% of available memory; destructive UI actions require explicit confirmation.
- **Fail-closed** — if any invariant cannot be proven, the operation refuses cleanly with a specific reason and writes nothing.

---

## Testing

HexForge ships 10 headless test suites (no game required):

```powershell
# Targeted fast runs
.\build\RelWithDebInfo\umf_test.exe                     # 811 checks (hooks, Lua, IPC, tracer, encoder)
.\build\RelWithDebInfo\hexforge_data_test.exe           # 2556 checks (scanner, snapshots, health, cluster, trainer)
.\build\RelWithDebInfo\hexforge_patch_admission_test.exe # 450 checks (certified patch admission)
.\build\RelWithDebInfo\hexforge_controller_test.exe     # 402 checks (debugger controller)
.\build\RelWithDebInfo\hexforge_ui_stack_test.exe       # ImGui disabled-stack guard
.\build\RelWithDebInfo\hexforge_tool.exe --selftest     # 2753 checks (requires elevated shell)
```

Full multi-iteration release gate (runs all 10 suites 3× with timeout and crash-dump checks):

```powershell
# Run from an elevated PowerShell on an idle host
.\tests\run_heavy.ps1 -Config RelWithDebInfo -Iterations 3 -AllowKnownNativeDebuggerFlake
```

Latest verified `v2.2.0` heavy gate result: **3 iterations, 10 suites each, 23,862 checks, 0 failed**. See [docs/TEST_MAP.md](docs/TEST_MAP.md) for the complete feature-to-test matrix.

---

## Known Limitations

- **Static call graph scope.** `.pdata` call trees resolve direct `E8`/`E9` rel32 edges between `RUNTIME_FUNCTION` entries; indirect calls (`call rax`, `FF 15` IAT) and leaf functions without `.pdata` entries are not enumerated statically (ADR-041).
- **Local PDBs only.** HTTP symbol servers require `symsrv.dll` (not bundled); local `.pdb` files and CodeView `RSDS` paths are supported (ADR-040).
- **A3 debugger detach window.** Find Writes uses Windows hardware breakpoints. Under heavy thread churn during detach, Windows can deliver a queued `#DB` after detach and terminate the target (documented Windows debug-API limitation, LLVM PR #115712). Find Writes is opt-in with an explicit acknowledgement.
- **External `.CT` scripts.** External table files import fixed-address, module-relative, and multi-level pointer-chain entries (ADR-043); external auto-assembler scripts are reported and never auto-executed.
- **Cave body policy.** Default admission permits proven leaf bodies only; the explicit Expert mode admits decoded, stack-balanced multi-instruction bodies ending on the exact continuation (RIP-relative operands and unbalanced stacks remain refused).
- **Speedhack** perturbs the process clock; audio/physics can desync (Expert-gated, off by default).

---

## Contributing

Bug reports, fixes, docs, tests, and Lua cookbook recipes are welcome. Read **[CONTRIBUTING.md](CONTRIBUTING.md)** and check **[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)** / **[docs/DECISIONS.md](docs/DECISIONS.md)** before large changes.

- **Author:** [SpectralZero](https://github.com/SpectralZero)
- **Repository:** https://github.com/SpectralZero/HexForge
- **Accessibility:** [ACCESSIBILITY.md](ACCESSIBILITY.md) (report barriers with an `[a11y]` issue)
- **Security:** [SECURITY.md](SECURITY.md)

## License & Disclaimer

Released under the [MIT License](LICENSE). HexForge is intended for **educational research, reverse engineering, and single-player modding on software you own or are authorized to test**. You are responsible for how you use it. Do not use it to cheat in online/multiplayer games or to violate any agreement or law.
