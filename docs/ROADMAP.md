# HexForge Roadmap (v2.3.1+ Candidates)

Items below are larger feature candidates intentionally deferred out of v2.3.0.
Each requires its own ADR, bounded test plan, and safety review before
implementation.

## v2.3.1 Candidates

- **In-process `VEH + DR0` Find Writes (P5)** — an opt-in, non-anti-cheat
  Find Writes backend inside `umf_runtime.dll` (C11) using
  `AddVectoredExceptionHandler` + in-process `DR0` arming without
  `DebugActiveProcess` (eliminating the A3 Windows Debug-API detach window while
  avoiding `PAGE_GUARD`'s 4 KiB fault storms). Requires dedicated thread-churn
  stress testing.
- **Zydis-Semantic Update Migrator (C3)** — one-click migration preview for
  `Changed` / `Broken` cheats across target updates by decoding original bytes
  with Zydis, wildcarding only volatile displacements/immediates, and requiring
  unique match + explicit user review before updating `#VERSION`.
- **Lightweight Session Workspace (`.hxproj`, C5)** — bounded plain-text
  project manifest binding a target executable's PE `TimeDateStamp` to its xref
  notes, struct layouts, trainer document, watches, and open editor buffers
  (never auto-enabling live patches on load).

## Long-Term / Future Candidates

- **Remote symbol server (`symsrv.dll`) integration** — optional user-supplied
  or redistributable `symsrv.dll` support for HTTP symbol stores.
- **PE section resizing & import-table rebuilding** — beyond v2.3.0's
  non-destructive in-place byte patching (`ADR-042`).
- **Multi-function simultaneous call tracer** — trace multiple target functions
  at once with per-target rings and cross-function correlation.
- **Per-cheat runtime overlay pin / hide in standalone trainers** — choose
  which rows appear in the in-game DX11 overlay directly in `#LAYOUT`.

## Deliberate Safety Boundaries (Not Scheduled for Removal)

- **Cave body admission policy** (ADR-002 / ADR-025): leaf-only default,
  explicit Expert acknowledgement for decoded multi-instruction bodies;
  structural checks (balanced RSP, exact continuation, no RIP-relative
  operands) are never bypassed.
- **A3 Windows debugger detach window** (ADR-004 / ADR-012; LLVM PR #115712):
  OS-level race delivering a queued `#DB` after detach; Find Writes remains
  opt-in with a measured warning.
- **Speedhack clock perturbation**: Expert-gated, off by default; audio/physics
  desync is inherent to scaling the process clock.
