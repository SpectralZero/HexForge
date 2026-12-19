# HexForge Roadmap (v2.2.0 Candidates)

Items below are larger feature candidates intentionally deferred out of the
v2.1.0 audit and hardening pass. Each requires its own ADR, bounded test plan,
and safety review before implementation.

## v2.2.0 Candidates

- **Full external table (`.CT`) pointer-chain and script import** — extend the
  current fixed-address and module-relative value import to parse and present
  multi-level pointer chains and auto-assembler scripts with explicit review
  and admission before execution (never auto-executed).
- **Multi-function simultaneous call tracer** — allow tracing more than one
  target function at once with per-target rings and cross-function correlation
  while preserving observation-only semantics and `< 1 us` per-call overhead.
- **Call-graph / caller discovery and stepping debugger (ADR-023/028)** —
  revisit only if a concrete analysis workflow cannot be resolved from Find
  Writes hit context, snapshot diffs, and the call tracer.
- **Snapshot streaming to a memory-mapped file** — large captures (multi-GB
  whole-process snapshots) currently buffer in RAM before persisting to
  `%LOCALAPPDATA%\HexForge\snapshots\`. Streaming region chunks directly to a
  memory-mapped `HXSNAP01` file would eliminate the 2x RAM footprint during
  diffs.
- **Snapshot diff export (CSV / JSON)** — structured export of filtered diff
  blocks alongside the v2.1.0 clipboard copy action.
- **Per-cheat runtime overlay pin / hide in standalone trainers** — let authors
  choose which rows appear in the in-game DX11 overlay directly in the saved
  `#LAYOUT` metadata.
- **Static PE file mode (opening an EXE/DLL from disk without a running process)** —
  not supported; HexForge is currently live-process only (Attach to a running
  Windows process).

## Deliberate Safety Boundaries (Not Scheduled for Removal)

These constraints are architectural safety boundaries, not bugs:

- **Cave body admission policy** (ADR-002 / ADR-025): leaf-only default,
  explicit Expert acknowledgement for decoded multi-instruction bodies;
  structural checks (balanced RSP, exact continuation, no RIP-relative
  operands) are never bypassed.
- **A3 Windows debugger detach window** (ADR-004 / ADR-012; LLVM PR #115712):
  OS-level race delivering a queued `#DB` after detach; Find Writes remains
  opt-in with a measured warning.
- **Speedhack clock perturbation**: Expert-gated, off by default; audio/physics
  desync is inherent to scaling the process clock.
