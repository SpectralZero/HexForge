// re_workflows.hpp — Read-only RE workbench compositions (ADR-044, ADR-045, ADR-046):
//   - C1 (ADR-044): Differential Function Call Tracer (Trace Diff: Baseline A vs Action B)
//   - C2 (ADR-045): Live Struct Diff & Side-by-Side Instance Compare helpers
//   - C4 (ADR-046): Live-Evidence Lua Hook Codegen Bridge
#pragma once

#include "backend.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace hx {

// ── C1: Differential Call Tracer (ADR-044) ─────────────────────────────────
struct TraceHistItem {
    uint64_t value = 0;
    uint64_t count = 0;
};

struct TraceDiffRow {
    std::string reg;      // "rcx", "rdx", "r8", "r9", "ret"
    uint64_t value = 0;
    uint64_t countA = 0;
    uint64_t countB = 0;
    double ratio = 0.0;   // countB / max(1, countA)
    bool exclusiveB = false; // present in B, absent in A
};

// Parse per-register histograms from two traceJson payloads and return values
// exclusive to B or spiked (> 1.5x) in B, sorted exclusive-first then by ratio.
std::vector<TraceDiffRow> diff_trace_json(const std::string& jsonA, const std::string& jsonB);

// ── C2: Struct Diff / Instance Compare (ADR-045) ───────────────────────────
// Compare two live field byte slices; returns true when any byte differs.
bool struct_bytes_differ(const uint8_t* a, const uint8_t* b, size_t n) noexcept;

// ── C4: Live-Evidence Lua Hook Codegen (ADR-046) ───────────────────────────
// Probe executable memory at `addr` (expanding 8..32 bytes in +4 byte steps)
// until pattern_match_count == 1. Returns true with a unique AOB string, or
// false if the site remains ambiguous (caller falls back to module+RVA).
bool build_unique_hook_aob(const Target& target, uintptr_t addr,
                           std::string& outAob, size_t* outMatchCount = nullptr);

// Emit a ready-to-edit Lua 5.4 hook script pre-filled with a verified unique
// AOB signature OR exact umf.module_base("mod") + 0xRVA fallback when ambiguous,
// optional RCX instance filter, and clean umf.unhook teardown.
std::string generate_lua_hook_script(const std::string& label,
                                     uintptr_t addr,
                                     const std::string& modOffset,
                                     const std::string& aobHex,
                                     bool mutateMode,
                                     uint64_t filterRcx = 0,
                                     bool aobAmbiguous = false);

} // namespace hx
