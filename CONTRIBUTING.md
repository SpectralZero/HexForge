# Contributing to HexForge

First of all, thank you. HexForge is under active development and every issue, test, snippet and
pull request helps. This document explains how to contribute so changes land smoothly.

## Code of conduct

Be respectful and constructive. This project is for research, reverse engineering and single-player
modding on software you own or are authorized to test. Do not use it to cheat online/multiplayer
games or to harass anyone.

## Before you start

- **Open an issue first** for anything larger than a small fix (new features, refactors, tricky
  behavior). It avoids duplicated effort and lets us agree on the design.
- Check existing issues and pull requests so you don't repeat work.
- Keep changes focused: one logical change per pull request is much easier to review.

## Development setup

See the **Build** section of the [README](README.md) for prerequisites and build details. You need CMake 3.25 or newer, Visual Studio 2022 with the Desktop development with C++ workload, and vcpkg.

```powershell
$env:VCPKG_ROOT = "C:\path\to\vcpkg"
cmake --preset x64-debug
cmake --build build --config Debug
```

### Release build with debug information

```powershell
cmake --preset x64-release
cmake --build build --config RelWithDebInfo
```

## Project layout

| Path | Contents |
|---|---|
| `include/umf/` | Public runtime API (`umf.h`). |
| `src/` | The injected runtime: core, hooks, memory, scanning, IPC, sandbox, overlay, mods. |
| `tool/` | The Studio and the exported-trainer runner (C++ + Dear ImGui). |
| `tests/` | Headless test suites and fixtures. |
| `samples/` | Minimal embedder examples. |

## Coding guidelines

- Match the surrounding style. The project uses the C17 standard for C code and C++20 for C++ code. Avoid new dependencies
  unless they are added to `vcpkg.json` and justified in the issue.
- **If you add, move or rename a file, run `.\tools\update_map.ps1` and commit the regenerated
  `docs/SYMBOLS.md` and `docs/ARCHITECTURE.md`.** CI runs the same check with `-Check`; a stale
  map fails the build.
- **Safety is non-negotiable.** Patching, hooking and scanning are fail-closed. A change must not
  weaken a refusal path (for example: never write before admission, never free a retained cave
  under a live target, never ignore a failed undo).
- No secrets, keys or credentials in the repository, logs, or tests.
- Keep `umf.log` and other runtime artifacts out of commits (`.gitignore` handles this).

## Tests

Run the default local test suites before opening a pull request. These include the core runtime suite and the native debugger suite:

```powershell
.\build\Debug\hexforge_data_test.exe           # data/backend/model suite
.\build\Debug\umf_test.exe                      # runtime suite
.\build\Debug\hexforge_patch_admission_test.exe
.\build\Debug\hexforge_controller_test.exe
.\build\Debug\hexforge_ui_stack_test.exe
.\build\Debug\hexforge_debugger_native_test.exe # spawns a controlled fixture
.\build\Debug\hexforge_code_write_probe.exe
.\build\Debug\hexforge_32bit_probe.exe
```

Guidelines:

- Add or extend a test for every behavior change. Bug fixes should include a test that would have
  failed before the fix.
- Prefer targeted, deterministic tests over timing-dependent ones. If a test needs a live target,
  use the provided fixtures rather than a real game.
- If a check is environment-dependent (e.g. spawning a 32-bit process), document it in the test.

### CI checks

The CI workflow runs on Windows x64 using the `RelWithDebInfo` configuration.

**Required CI checks:**
- Build
- Data / backend suite (core)
- Patch admission suite
- Controller suite
- UI stack suite
- Injection ownership suite
- Code-write probe
- 32-bit detection probe
- Scan benchmark / equivalence

**Advisory CI checks:**
- Native debugger suite
- Runtime suite

Advisory checks use `continue-on-error`, so failures are reported but do not fail the overall CI workflow. Required checks must pass for the workflow to succeed.

## Pull request checklist

- [ ] Focused change with a clear description of the problem and the fix.
- [ ] New/updated tests, and the full suite passes locally.
- [ ] No build artifacts, logs, or `arch/` notes committed.
- [ ] Public API changes are reflected in `include/umf/umf.h` and the README.
- [ ] Commit messages are descriptive (what changed and why).

## Reporting bugs

Open an issue and include:

- What you expected vs. what happened.
- Steps to reproduce, and whether a specific target/game is involved.
- The Studio log (`hexforge.log`) or runtime log (`umf.log`) around the event.
- Build type (Debug/Release) and whether you were elevated.

A crash minidump (`hexforge-crash.dmp`, written next to the tool) is extremely helpful.

## Feature requests

Describe the use case and, if possible, how it fits the existing architecture. New Lua helpers,
scanner improvements, UI polish and documentation are all welcome.

## Community

- Author: [SpectralZero](https://github.com/SpectralZero)
- Repository: https://github.com/SpectralZero/HexForge
- A Discord community server is being prepared and will be linked here.

Thank you for helping make HexForge better.
