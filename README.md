# HexForge

**A native, extensible Windows memory toolkit and trainer framework — scanner, Zydis-powered auto-assembler, trampoline hook engine, hardware "find what writes", struct dissector, DX11 in-game overlay, and an async Lua engine.**

![platform](https://img.shields.io/badge/platform-Windows%20x64-0078D6?style=flat-square)
![language](https://img.shields.io/badge/language-C%20%2F%20C%2B%2B-00599C?style=flat-square)
![build](https://img.shields.io/badge/build-CMake%20%2B%20vcpkg-064F8C?style=flat-square)
![runtime](https://img.shields.io/badge/runtime-DirectX%2011-107C10?style=flat-square)
![status](https://img.shields.io/badge/status-actively%20developed-7D5CFF?style=flat-square)
![license](https://img.shields.io/badge/license-MIT-yellow?style=flat-square)

> Built by **[SpectralZero](https://github.com/SpectralZero)**. HexForge keeps evolving —
> if you find a bug, open an issue; if you have a fix, send a pull request.

---

## Why HexForge

Most "trainer" tools stop at reading and writing memory. HexForge is a full reverse-engineering
workbench: it finds a value, traces the code that writes it, assembles a safe code cave, installs
a relocated trampoline hook, and lets you script the whole thing in a sandboxed Lua runtime that
lives **inside** the target process — then freezes it from an in-game overlay.

Everything is fail-closed: a patch is only written after its boundaries are decoded and certified,
writes happen while the target is thread-stopped, and every byte can be undone exactly.

## Highlights

| Area | What you get |
|---|---|
| **Scanner** | Typed value scans (i8–i64, float, double) with AVX2 fast paths, unknown-value scans, AOB and text scoping. |
| **Find Writes** | Hardware breakpoints catch the exact instruction that reads/writes an address, with full register context, a four-word stack snapshot, and `[reg+offset]` inspection in Hex/Struct (opt-in; see [Known limitations](#known-limitations)). |
| **Disassembly** | Zydis decode, jump/call following (`< Back` / `Fwd >`), module+RVA navigation, persistent annotations, `.asm`/`.map` export, and static rel32 caller discovery. |
| **Auto Asm** | Syntax-highlighted x64 auto-assembler (`alloc`, labels, `registerSymbol`) with live byte preview, autocomplete, hover ISA docs, reference/template panel, `Check`/`Enable`/`Disable`, and exact undo. An explicit Expert path admits decoded multi-instruction bodies. |
| **Hook engine** | Relocating trampoline builder (RIP-relative rebasing, absolute branch lifting) with a register- and flag-preserving detour stub, safe at mid-function sites (up to 128 simultaneous Lua hooks). |
| **Lua engine** | Shared syntax-highlighted Lua IDE, `umf.*` API browser, RE cookbook, snippet library, persisted REPL history, and injected async sandbox (`read/write`, `aob`, `nop`/`restore`, pointer chains, typed cancellable `scan`, `hook`, `on_frame`, and experimental speedhack). |
| **Trainer** | Value, AOB-NOP, pointer-chain, raw-detour, and Kind 5 Lua cheats with multi-select, display sort, search/`[Category]` grouping, `Ctrl+Z` undo, hotkey map, `#VERSION` health validation, Export Preparation modal, and one-file standalone `.exe` export with static dependencies and an embedded runtime. |
| **Snapshots** | Read-only full-process or scoped memory snapshots (hardware-aware RAM cap) with chunked semantic diff (`Auto`/`Hex`/`Int`/`Float`), `.txt`/`.json` diff export, struct-layout labelling, and bounded `HXSNAP01` persistence. |
| **Cheat Health** | Optional `#VERSION` metadata (module build stamp, image hash, masked AOB, live bytes) with read-only Healthy/Changed/Broken validation and near-match AOB suggestions in both Studio and exported trainers. |
| **Clustering** | Read-only weighted field matching from a seed object (`Cluster [rcx]` in Find Writes or Struct tab), capped at 200 matches, with per-field weights, offset picker, and explicit bulk actions. |
| **Call Tracer** | Observation-only detour hook tracer with a configurable lock-free ring (`4096..65536`), per-register/return histograms, bucketed correlation (`r^2`), entry-to-entry timing stats, and JSON export. |
| **Structs** | Struct-dissector view with RTTI naming and C++ codegen (`offsetof`/`sizeof` assertions). |
| **Overlay** | DirectX 11 in-game overlay that mirrors the trainer list and hotkeys. |
| **Appearance** | Nine curated dark RE-tool themes (Dracula default, plus Catppuccin Mocha, One Dark Pro, Obsidian, Midnight Disasm, Phosphor Dark, Cobalt Navy, Nord, Monokai Pro) with a fixed brand violet `#7D5CFF`, per-theme code-editor syntax tokens, live switching, and `hexforge.ini` persistence; Inter for UI and JetBrains Mono for code, hex and script surfaces. Exported trainers embed the selected theme. |

## Appearance

Settings offers nine dark reverse-engineering palettes — Dracula (default),
Catppuccin Mocha, One Dark Pro, Obsidian, Midnight Disasm, Phosphor Dark,
Cobalt Navy, Nord and Monokai Pro. The brand violet `#7D5CFF` stays fixed
in every theme; backgrounds, surfaces, text, semantic colours and code-editor
syntax tokens adapt per theme.
The choice persists in `hexforge.ini` and is written into every exported trainer
as a `#THEME=<slug>` block, so the standalone `.exe` opens with the same palette.
An older trainer with no `#THEME` block falls back to Dracula.

The shared `tool/theme.cpp` and `tool/fonts.cpp` are compiled into both
`hexforge_tool.exe` and `hexforge_trainer.exe`. Exported trainers embed Inter,
JetBrains Mono, both SIL OFL licence texts, and a static `umf_runtime.dll` as
RCDATA resources so they run as one standalone `.exe` with only Windows system
DLL imports; Studio resolves `assets/fonts/` next to the executable and falls
back to the built-in ImGui font when absent. Both the Studio's Settings tab and
the runner's About section include expandable OFL licence text.

## Screenshots

![HexForge Screenshot 1](docs/images/1.png)

![HexForge Screenshot 2](docs/images/2.png)

![HexForge Screenshot 3](docs/images/3.png)

![HexForge Screenshot 4](docs/images/4.png)

![HexForge Screenshot 5](docs/images/5.png)

![HexForge Screenshot 6](docs/images/6.png)

![HexForge Screenshot 7](docs/images/7.png)

![HexForge DX11 In-Game Overlay](docs/images/overlay.png)

## Architecture

HexForge is two programs over one core:

```mermaid
flowchart LR
  subgraph Tool["hexforge_tool.exe (Studio)"]
    UI[Dear ImGui + DX11]
    SCAN[Scanner / Pointer / Struct]
    AUTO[Auto Asm + Admission]
    DBG[Debugger / Find Writes]
  end
  subgraph Target["Target process"]
    RT[umf_runtime.dll]
    LUA[Lua sandbox]
    HK[Hook + trampoline engine]
    OVL[DX11 overlay + Present hook]
    IPC[(\\\\.\\pipe\\umf-studio-PID)]
  end
  UI <-->|JSON-RPC| IPC
  IPC <--> RT
  RT --> LUA
  RT --> HK
  RT --> OVL
  AUTO -->|thread-stopped writes| Target
  DBG -->|hardware breakpoints| Target
```

- **`hexforge_tool.exe`** — the Studio (multi-file, dynamically linked): scanning, snapshots, clustering, disassembly, patching, call tracing, trainer authoring, export.
- **`umf_runtime.dll`** — injected runtime (statically linked CRT/Zydis/Lua/ImGui): Lua sandbox, hook/trampoline engine, function call tracer, overlay, IPC server.
- **`hexforge_trainer.exe`** — standalone one-file trainer template (statically linked, embeds `umf_runtime.dll`, fonts, OFL texts, `#THEME`, `#VERSION`, layout, and cheats).

### Project Structure

The Studio is split by responsibility so a new feature lands in one place:

| Path | Responsibility |
|---|---|
| `tool/app.cpp` | Orchestrator: window/UI frame, tab dispatch, hotkeys, close/undo ordering, and the headless self-test harness. |
| `tool/app_state.hpp` | `App` state shared by every Studio translation unit. |
| `tool/app_ipc.cpp` | JSON-RPC connection to the injected runtime: async Lua submit/poll, overlay sync, hook-inspector polling, and the trainer tick. |
| `tool/app_worker.cpp` | Background scan, pointer-scan, and Auto Asm workers: launch, cancellation, and completion. |
| `tool/app_patch.cpp` | Patch engine: verified apply/revert, detour installation, address resolution, and instruction-block relocation. |
| `tool/app_utils.cpp` | Shared text/formatting, file dialogs, typed memory access, and scan-type helpers. |
| `tool/ui_*.cpp` | One file per ImGui surface: scanner/hex/targets, snapshots, cheat health, cluster, trace, disasm, Auto Asm, runtime, trainer, struct, settings, watch, log, modules, memory map, help, and wizard. |
| `tool/backend.cpp` | Target sessions: process/module snapshots, memory access, debugger reservation, and write journaling. |
| `tool/autoasm.cpp` | Auto-assembler parser/encoder and verified-publisher admission glue. |
| `tool/debug_controller.cpp` | Debug event loop, thread stop/resume, and hardware breakpoints. |
| `src/` | The injected `umf_runtime.dll`: Lua sandbox, hooks, overlay, and IPC server. |
| `tests/` | Headless suites run by CI and the `--selftest` harness. |

To add a tab: put the renderer in a new `tool/ui_<name>.cpp`, declare it in `tool/ui_tabs.hpp`, add it to the dispatcher in `app.cpp`, and list it in `CMakeLists.txt`.

## Build

### Prerequisites

- Windows 10/11 x64
- Visual Studio 2022 (Build Tools or full IDE) with the **Desktop development with C++** workload
- [CMake](https://cmake.org/) ≥ 3.25
- [vcpkg](https://github.com/microsoft/vcpkg) with `VCPKG_ROOT` set

Dependencies (Zydis, Lua 5.4, Dear ImGui with DX11/Win32 backends) are pinned in
`vcpkg.json` and fetched by the manifest on first configure.

### Configure & build (Debug)

```powershell
$env:VCPKG_ROOT = "C:\path\to\vcpkg"
cmake --preset x64-debug
cmake --build build --config Debug
```

### Build (Release)

```powershell
cmake --preset x64-release
cmake --build build --config RelWithDebInfo
```

Primary artifacts land in `build\Debug\` (or `build\RelWithDebInfo\`):

- `hexforge_tool.exe` — the Studio
- `umf_runtime.dll` — the injectable runtime
- `hexforge_trainer.exe` — trainer template used by **Export Trainer**

### Language standards

- C source files use the **C17** standard.
- C++ source files use the **C++20** standard.

> Tip: build the Studio and the trainer template before exporting, so the exporter can embed
> your document into a current `hexforge_trainer.exe`.

## Quick start

1. Launch `hexforge_tool.exe` (run elevated for targets that require it).
2. **TARGETS** → pick a process → **Attach**.
3. **Scanner** → choose a type (start with `int32`) → enter the in-game value → **First Scan**.
   Change the value in-game → **Next Scan** → repeat until a few remain.
4. Right-click a result → **Add to Trainer** → set a **Value** → tick **Freeze**
   (or **Toggle** + assign a hotkey) for infinite ammo/health.
5. For code-level cheats: **Find Writes** on the address → **Disasm** the writer →
   right-click → **NOP** or **Create code cave here** → **Auto Asm** → **Enable**.
6. **Export Trainer (.exe)** to share a single standalone `.exe` carrying every cheat kind (value, AOB-NOP, pointer, raw detour, and Kind 5 Lua), an embedded static `umf_runtime.dll`, bundled fonts and OFL licences, `#THEME`, `#VERSION`, and layout — no Studio, no side files, and no VC++ runtime redistributable needed on the host.

To use Lua hooks, the overlay and the async engine, click **Inject runtime** first; the
**Runtime** tab then exposes the sandbox, a REPL, and a live log.

## Lua API (injected sandbox)

```lua
-- memory
umf.read_i32(addr)  umf.write_i32(addr, 30)  umf.read_bytes / umf.write_bytes
umf.read_ptr(addr)  umf.write_ptr(addr, v)   umf.read_ptr_chain(base, off1, off2, ...)

-- pattern / patching (nop returns the original bytes; restore puts them back)
local a = umf.aob("89 41 20 48 8B 7C 24 40", "re3.exe")
nop_addr, nop_orig = a, select(2, umf.nop(a, 3))
umf.restore(nop_addr, nop_orig)   -- or umf.restore(nop_addr) via the undo ring

-- typed, cancellable, scoped scan (type 0..5 = i8,i16,i32,i64,f32,f64)
h = umf.scan(2, 30, "writable")   -- or "re3.exe" or {base=0x..., size=N}
umf.scan_next(h, 3, 30)           -- 3 = decreased
umf.scan_addr(h, 0)               -- the address to write

-- per-frame tick (no code detour needed) and hooks
id = umf.on_frame(function() if umf.read_i32(addr) < 30 then umf.write_i32(addr, 30) end end)
umf.off_frame(id)

-- hook a function or any instruction; detour is the safe default
umf.hook(target, function(rcx, rdx, r8, r9) ... end)                     -- observe + run original
umf.hook(target, function() return 0 end, { mode = 'return', allow_any = true })  -- force-return (advanced)

-- opt-in mutation: ctx is the FIFTH argument after the four register args
id = umf.hook(target, function(rcx, rdx, r8, r9, ctx)
  ctx.xmm0 = ctx.xmm0 * 0.5   -- write a captured register/float before the original runs
  ctx.skip = false            -- true only at an entry, or with allow_any, skips the original
end, { mutate = true, allow_any = true })
umf.unhook(id)                -- true after the bytes verify restored, false if already inactive; ids are reused

-- experimental, Expert-gated reversible clock scaling
umf.speed(2.0)   umf.speed_off()
```

The runtime is asynchronous: a long `umf.scan` runs on a worker, so the Studio never freezes or
times out. Per-frame callbacks are ticked by the same Present hook that draws the overlay.

## Safety model

- **Certified admission** — a patch site is decoded with Zydis; boundary checks, a stopped
  expected-byte recheck, and (for caves) a restricted entry form must all pass before any write.
- **Thread-stopped writes** — code is only written while the target's threads are suspended, then
  atomically restored on undo.
- **Exact byte undo** — every patch snapshots the original bytes; `Disable` restores them exactly.
- **Retained caves** — a published cave's memory is never freed under a running target; it is
  released only when that exact target exits. This is deliberate and enforced by tests.
- **Fail-closed** — if anything cannot be proven, the operation is refused and nothing is written.

## Testing

The repository ships an extensive headless test suite (no game required):

```powershell
# Studio selftest (assembler, trainer, debugwatch, close/undo fixtures)
.\build\Debug\hexforge_tool.exe --selftest

# full data/backend suite (scanner, trainer, admission, packager, CT, hooks model, etc.)
.\build\Debug\hexforge_data_test.exe

# runtime suite (Lua, hooks, scan, IPC, net)
.\build\Debug\umf_test.exe
```

Additional gates: `hexforge_patch_admission_test`, `hexforge_controller_test`,
`hexforge_ui_stack_test`, `hexforge_debugger_native_test`, plus the code-write and 32-bit probes.
See `CONTRIBUTING.md` for the full matrix.

Heavy release gate — runs every suite repeatedly with timeouts and crash-dump detection:

```powershell
.\tests\run_heavy.ps1 -Config RelWithDebInfo -Build -Iterations 3
```

## Known limitations

- **A3 debugger detach window.** Find Writes uses Windows hardware breakpoints. During debugger
  detach under heavy thread churn, Windows can deliver a breakpoint exception after detach and
  terminate the target (an upstream OS/API limitation, not a HexForge write). HexForge fails
  closed; Find Writes is opt-in with a measured warning.
- **Partial `.CT` import.** External table files import fixed-address and module-relative value
  cheats; pointer chains and AA scripts are reported, never auto-executed.
- **Cave body policy.** The default publisher admits only a proven leaf body. The explicit
  Expert acknowledgement admits a body that decodes fully, keeps RSP balanced and ends on the
  exact continuation; RIP-relative operands, unbalanced stacks and returns remain refused.
- **Speedhack** perturbs the process clock; audio/physics can desync. Expert-gated, off by default.

## Contributing

Contributions are welcome — bug reports, fixes, docs, tests, and new Lua snippets. Please read
**[CONTRIBUTING.md](CONTRIBUTING.md)** and open an issue before large changes so we can agree on
the approach. The project is under active development; small, tested pull requests are easiest to
land.

- **Author:** [SpectralZero](https://github.com/SpectralZero)
- **Repository:** https://github.com/SpectralZero/HexForge
- **Accessibility:** see [ACCESSIBILITY.md](ACCESSIBILITY.md) (and report barriers with an `[a11y]` issue).
- **Community:** a Discord server is being prepared and will be linked here.

## License & disclaimer

Released under the [MIT License](LICENSE). HexForge is intended for **educational research,
reverse engineering, and single-player modding on software you own or are authorized to test**.
You are responsible for how you use it. Do not use it to cheat in online/multiplayer games or to
violate any agreement or law.
