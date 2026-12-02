# PROVENANCE

Per-vendor detail: upstream URL, exact commit, what was taken, and what was
changed. "Nothing modified" means the tree is byte-identical to upstream at that
commit except for the removed `.git` directory.

Update this file in the same commit that starts using a new version or a new
piece of the code.

---

## safetyhook

- URL: https://github.com/cursey/safetyhook
- Commit: `f44cc070a8340f2f26649553c49533475417304d` (2026-06-19, "Add strict warning configuration (#132)")
- Licence: Boost Software License 1.0
- Tree: unmodified.
- Taken so far: **nothing**. Reference only, for the engine hook path.
- Why: the engine's thread freezer reports success when it suspended nothing,
  the hook batch relocates an IP only on an exact match and ignores
  `SetThreadContext`, and `umf_trampoline_gc` freezes threads before taking the
  pool lock. SafetyHook's documented reasoning about resume addresses is the
  reference for fixing those, but its implementation is a VEH trap, not a
  suspend-all loop — do not expect a routine to copy.

## minhook

- URL: https://github.com/TsudaKageyu/minhook
- Commit: `1e2fe86` (2026-11-30)
- Licence: BSD 2-Clause; `LICENSE.txt` also carries the HDE (Vyacheslav Patkov)
  notice, which must be retained if any of its disassembly tables are copied.
- Tree: unmodified.
- Taken so far: **nothing**. Reference only.
- Why: thread enumeration and suspend error handling in
  `src/hook.c` / `src/trampoline.c`.

## slimdetours

- URL: https://github.com/KNSoft/KNSoft.SlimDetours
- Commit: `0255fac` (2026-09-16)
- Licence: MIT
- Tree: unmodified.
- Taken so far: **nothing**. Reference only.
- Why: relocation coverage compared against `umf_trampoline_builder.c`, which
  was flagged HIGH for ISA-specific relocation without a decode matrix.

## asmjit

- URL: https://github.com/asmjit/asmjit
- Commit: `c5e044a` (2026-11-25)
- Licence: Zlib
- Tree: unmodified.
- Taken so far: **nothing**. Header smoke test only (see `HF_VENDOR_SPIKE`).
- Why: the hand-written encoder in `src/mem/umf_asm.c` is deliberately partial;
  asmjit's emitter tables are the reference for extending it.

## imgui_club

- URL: https://github.com/ocornut/imgui_club
- Commit: `b083116` (2026-08-23)
- Licence: MIT
- Tree: unmodified.
- Taken so far: **nothing**. `imgui_memory_editor/imgui_memory_editor.h` is the
  drop-in replacement for the hand-written hex tab in `tool/app.cpp`.

---

## Removed after verification

### XEDParse — `e4c02f4` (2016-06-13)

Fetched, licence read, and **deleted from the tree**. Licence is
**LGPL-3.0**, not MIT. It is not pasteable, and static inclusion would attach
LGPL obligations to any distributed trainer. Recorded here so the correction is
not lost.
