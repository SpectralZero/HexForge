# VENDORED — licence manifest

Verified by reading each upstream `LICENSE` file on 2026-12-02, not from memory.

| Directory | Upstream | Pinned commit | Commit date | Licence | Tier | Intended use |
|---|---|---|---|---|---|---|
| `safetyhook/` | cursey/safetyhook | `f44cc07` | 2026-06-19 | **BSL-1.0** (Boost) | pasteable w/ notice | Study IP-rewrite and suspend-accounting reasoning for the engine hook path |
| `minhook/` | TsudaKageyu/minhook | `1e2fe86` | 2026-11-30 | **BSD-2-Clause** (+ HDE portions) | pasteable w/ notice | Reference for thread enumeration/suspend error handling and trampoline layout |
| `slimdetours/` | KNSoft/KNSoft.SlimDetours | `0255fac` | 2026-09-16 | **MIT** | pasteable w/ notice | Relocation engine reference; candidate replacement for `umf_trampoline_builder.c` |
| `asmjit/` | asmjit/asmjit | `c5e044a` | 2026-11-25 | **Zlib** | pasteable w/ notice | Encoder/emitter reference for retiring the hand-written `umf_asm.c` over time |
| `imgui_club/` | ocornut/imgui_club | `b083116` | 2026-08-23 | **MIT** | pasteable w/ notice | `imgui_memory_editor.h` to replace the hand-written hex tab |

## Corrections to earlier advice

- **SafetyHook is BSL-1.0**, not MIT/BSD as first suggested. Still permissive,
  but the notice must be retained.
- **`m417z/SlimDetours` does not exist** (404). The maintained repository is
  `KNSoft/KNSoft.SlimDetours`, MIT.
- **XEDParse is LGPL-3.0**, not MIT. It was fetched, verified, and **removed**:
  it is not pasteable, and shipping it inside a distributed trainer would attach
  LGPL relink obligations. If text-to-bytes assembly is ever wanted, it must be
  linked dynamically with that consequence stated, or replaced by our encoder.
- **SafetyHook has no thread-stop loop.** `src/os.windows.cpp` uses a VEH trap
  plus `VirtualProtect`, and its IP fix applies only when the resume address is
  exactly the patched address. Nothing here is a copyable suspend-all routine.

## Deferred (not in the repository)

Cloned on demand by `fetch.ps1`, never pasted:

| Upstream | Pinned commit | Licence | Why deferred |
|---|---|---|---|
| luau-lang/luau | `48dedaf` (2026-11-30) | MIT | Needed only for the Phase F sandbox; ~19 MB |
| ReClassNET/ReClass.NET | `a02fcb9` (2023-07-03) | MIT | Read as the code-generator reference for Phase E; it is a .NET app we never link |

## Study-only (never paste, not vendored)

| Upstream | Licence | Use |
|---|---|---|
| TitanEngine | LGPL-3.0 | Read the debug loop ordering and DR slot management; link as DLL only if ever adopted |
| Scylla | GPL-3.0 | Import-reconstruction algorithm reference (Phase D, not started) |
| libmem | AGPL-3.0 | Feature-completeness checklist for backend/pointer index |
| GDB `windows-nat.c` | GPL-3.0 | Observations only (facts about Windows), no code |
| LLDB `NativeThreadWindows` | Apache-2.0 WITH LLVM-exception | **Copyable with attribution**; source of the flush-before-detach and trap-masking behaviour already in `debug_controller.cpp` |
