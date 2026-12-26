# <picture><source media="(prefers-color-scheme: dark)" srcset="tool/hexforge.png" /><source media="(prefers-color-scheme: light)" srcset="tool/hexforge.png" /><img src="tool/hexforge.png" alt="HexForge" width="101" height="101" align="absmiddle" /></picture> &nbsp;HexForge

**A native, fail-closed Windows x64 reverse-engineering workbench and single-file standalone trainer studio.**

[![release](https://img.shields.io/badge/release-v2.7.0-7D5CFF?style=flat-square)](https://github.com/SpectralZero/HexForge/releases/tag/v2.7.0)
![platform](https://img.shields.io/badge/platform-Windows%20x64-0078D6?style=flat-square)
![language](https://img.shields.io/badge/language-C17%20%2F%20C%2B%2B20-00599C?style=flat-square)
![runtime](https://img.shields.io/badge/runtime-DirectX%2011%20%2F%2012-107C10?style=flat-square)
![license](https://img.shields.io/badge/license-MIT-yellow?style=flat-square)

**[Download Latest Release (v2.7.0)](https://github.com/SpectralZero/HexForge/releases/latest)** · **[Read the Wiki](https://github.com/SpectralZero/HexForge/wiki)** · **[Hard-Logic Playbook](https://github.com/SpectralZero/HexForge/wiki/Hard-Logic-Playbook)** · **[Release Notes](docs/releases/v2.7.0.md)** · **[ADR Log](docs/DECISIONS.md)**

---

## What HexForge Does

- **Fast Discovery:** AVX2 memory scanner, streaming memory-mapped snapshots & semantic diff (~40 MiB peak RAM on multi-GB captures), entity clustering, and live struct dissection with `Compare B` instance diffing and C++ header export.
- **Live + Static PE Analysis:** Open live processes or static PE32/PE32+ binaries from disk — Zydis disassembler, local PDB & `.map`/JSON symbol import, `.pdata` call graph, module Strings/IAT/`FF 15` XREFs, and non-destructive `Save Patched Copy As…`.
- **Crash-Safe Find Writes & Tracing:** Catch exact writers with external Hardware BP or opt-in in-process **VEH+DR0** (full GP/XMM + stack context, zero debug-detach crash window), plus an observation-only `< 0.1 µs/call` function tracer with differential **Trace Diff**.
- **Certified Code Caves & In-Process Lua 5.4:** Syntax-highlighted Auto Asm and Lua IDEs with live byte preview, up to 128 relocating trampoline hooks, opt-in register/float mutation, DX11 in-game overlay, and fail-closed **De-inject runtime** (Stage A deactivate / Stage B verified unload).
- **Single-File Standalone Trainer Export:** Export one self-contained `.exe` carrying static CRT/deps, embedded runtime, Inter + JetBrains Mono fonts, 9 dark RE themes (`Obsidian` default), `#VERSION` build health validation, and an in-game DX11 overlay — zero side DLLs and no Studio required.
- **Multi-Game `.hxproj` Workspaces:** Per-target session bundles referencing xrefs, structs, trainers, and traces by relative path with cross-target refusal and automatic cheat-OFF sanitization on load.

> Deep guides, Lua API reference, Auto Asm rules, and troubleshooting live in the **[HexForge Wiki](https://github.com/SpectralZero/HexForge/wiki)**.

---

## Screenshots

### Auto Asm IDE — Syntax Highlighting, Live Byte Preview & Templates
![Auto Asm IDE](docs/images/3.png)

### In-Process Lua IDE — `umf.*` Autocomplete & RE Cookbook
![Lua IDE and RE Cookbook](docs/images/2.png)

### Snapshots & Semantic Diff — `Auto` / `Hex` / `Int` / `Float` Views
![Snapshots and Semantic Diff](docs/images/4.png)

### Find Writes — Hardware Breakpoint / VEH+DR0 Hit Context & Stack
![Find Writes Hit Context](docs/images/6.png)

### Live Struct Dissector & C++ Header Export
![Struct Dissector](docs/images/7.png)

### Entity Clustering from a Seed Object
![Entity Clustering](docs/images/5.png)

### Obsidian RE Theme & Built-In Reference
![Obsidian Theme and Reference](docs/images/1.png)

### DirectX 11 In-Game Overlay
![HexForge DX11 In-Game Overlay](docs/images/overlay.png)

---

## Quick Start

1. Download the release zip and launch `hexforge_tool.exe` *(elevated when attaching to elevated targets)*.
2. **TARGETS** → select a process → **Attach** *(or click **Open PE file…** for static analysis)*.
3. **Scan / Diff / Watch** → find values in **Scanner** or **Snapshots**, then catch writers in **Find Writes** (`VEH+DR0` recommended when runtime is injected).
4. **Patch or Script** → author certified caves in **Auto Asm**, or click **Inject runtime** for Lua hooks, Call Tracer, and the DX11 overlay.
5. **Export** → build a single self-contained `.exe` trainer from the **Trainer** tab.

---

## Safety Model (Fail-Closed by Design)

Every write path is fail-closed — if any invariant cannot be proven, HexForge refuses with an exact reason and writes nothing:
- **Certified admission** (Zydis decode, instruction boundaries, PE/unwind evidence) before writing.
- **Thread-stopped writes** and **exact byte undo** with readback verification.
- **Retained cave lifetime** (published caves are never freed under a live target) and **permanent VEH interlock** (Stage B DLL unload is blocked once VEH+DR0 runs in a target).
- **Hardware-aware caps** scaled from host RAM (`GlobalMemoryStatusEx`) and disk space checks.

---

## Build

Requires Windows 10/11 x64, Visual Studio 2022 (C++ workload), CMake ≥ 3.25, and [vcpkg](https://github.com/microsoft/vcpkg) with `VCPKG_ROOT` set.

```powershell
$env:VCPKG_ROOT = "C:\path\to\vcpkg"
cmake --preset x64-release
cmake --build build --config RelWithDebInfo --parallel
```

Artifacts land in `build\RelWithDebInfo\`: `hexforge_tool.exe`, `umf_runtime.dll`, and `hexforge_trainer.exe`.

---

## Testing

HexForge ships **12 headless test suites** (no game required). In CI, all deterministic core suites—including `umf_test.exe` (`UMF_TEST_ONLY=core`: hooks, trampoline pool, Lua, IPC, encoder, tracer), `hexforge_data_test` (`core`), `hexforge_runtime_unload_test`, and `hexforge_veh_watch_native_test`—are **blocking**.

Full multi-iteration release gate (run from an elevated PowerShell on an idle host):

```powershell
.\tests\run_heavy.ps1 -Config RelWithDebInfo -Iterations 3 -AllowKnownNativeDebuggerFlake
```

Latest verified **v2.4.0 / v2.4.1** heavy gate: **3 iterations, 12 suites each, 24,279 checks, 0 failed**\*.

<sub>\* Run with `-AllowKnownNativeDebuggerFlake`, which tolerated **36 documented native-debugger timing flake lines** (3 suites × 4 marker lines × 3 iterations) from Windows debug-event scheduling. The filter matches only those exact marker lines and still fails on any other `[FAIL]`, crash dump, timeout, or non-zero exit. See [docs/TEST_MAP.md](docs/TEST_MAP.md) for the complete suite matrix.</sub>

---

## Documentation & Contributing

- **[HexForge Wiki](https://github.com/SpectralZero/HexForge/wiki)** — Quick Start, Hard-Logic Playbook, Analysis Suite, VEH+DR0, Auto Asm, Lua API, Trainer Export, Troubleshooting, Roadmap.
- **[docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)** · **[docs/DECISIONS.md](docs/DECISIONS.md)** · **[docs/TEST_MAP.md](docs/TEST_MAP.md)** · **[CONTRIBUTING.md](CONTRIBUTING.md)** · **[SECURITY.md](SECURITY.md)** · **[ACCESSIBILITY.md](ACCESSIBILITY.md)**

## License & Disclaimer

MIT License — see [LICENSE](LICENSE). Built by **[SpectralZero](https://github.com/SpectralZero)** for software you own or are authorized to analyze. Bundled **Inter** and **JetBrains Mono** fonts are licensed under the SIL Open Font License 1.1.
