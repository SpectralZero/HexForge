#pragma once

// External .CT import (Phase F, part 1; extended by ADR-043 & ADR-065).
//
// A .CT file is XML. HexForge imports:
//   - Fixed-address & module-relative value cheats
//   - Module-relative multi-level pointer chains (ADR-043, capped at kCtMaxPointerDepth)
//   - Tier 1 (ADR-065): Pure AOB-NOP <AssemblerScript> entries (strict fail-closed
//     gate: single aobscanmodule/aobscan with >=4 concrete bytes, no {$lua}, no
//     alloc, no branches, offset 0 only, pure nop / db 90 writes) -> Kind 1 AOB NOP
//     always added sanitized OFF.
//   - Tier 2A (ADR-065): Deduplicated read-only AOB blueprints extracted from
//     complex caves / {$lua} scripts (aobscanmodule / aobscan / aobscanregion)
//     for 1-click Scan, Disasm, or +Lua Hook (OFF) scaffolding.
//   - Tier 2B (ADR-065): Dynamic symbol struct fields (e.g. player_ptr + 0x0C)
//     grouped by symbol name for 1-click loading into the Struct Dissector.
//
// Pure: parses a string, no file or process access, so it is unit testable.

#include <cstdint>
#include <string>
#include <vector>

namespace hx {

inline constexpr size_t kCtMaxPointerDepth  = 16;
inline constexpr size_t kCtMaxScriptBytes   = 256u * 1024u;
inline constexpr size_t kCtMaxAobNops       = 512;
inline constexpr size_t kCtMaxBlueprints    = 512;
inline constexpr size_t kCtMaxSymbolFields  = 1024;

struct CtCheat {
    std::string description;
    int type = 2;            // our ScanType index: 0 I8,1 I16,2 I32,3 I64,4 F32,5 F64
    bool moduleRelative = false;
    bool isPointer = false;  // true when <Offsets> defines a multi-level pointer chain
    std::wstring module;     // when moduleRelative
    uintptr_t value = 0;     // absolute address, or RVA when moduleRelative
    std::vector<int64_t> offsets; // base-to-leaf dereference offsets (ADR-043)
};

// Tier 1 (ADR-065): Pure AOB-NOP script eligible for 1-click Kind 1 import (always OFF).
struct CtAobNopCheat {
    std::string description;
    std::string symbol;
    std::string module;      // empty if aobscan (process-wide)
    std::string aobPattern;  // normalized uppercase hex + "??" wildcards
    int nopLength = 0;       // 1..32 bytes
};

// Tier 2A (ADR-065): Deduplicated AOB hook site from complex scripts / {$lua}.
struct CtBlueprintAob {
    std::string symbol;
    std::string module;      // empty if aobscan / aobscanregion
    std::string aobPattern;  // normalized uppercase hex + "??" wildcards
    std::vector<std::string> usedBy;
    bool hasLua = false;
    bool hasAlloc = false;
};

// Tier 2B (ADR-065): Dynamic symbol offset field (e.g. player_ptr + 0xC = Stamina).
struct CtSymbolField {
    std::string symbol;      // e.g. "player_ptr"
    std::string description; // e.g. "Current Stamina"
    int type = 2;            // ScanType index 0..5
    int64_t offset = 0;      // struct field offset in bytes
    bool derefChain = false; // true when XML had <Offsets> or [sym]+off
};

struct CtImportResult {
    std::vector<CtCheat> cheats;
    std::vector<CtAobNopCheat> aobNops;       // Tier 1 (ADR-065)
    std::vector<CtBlueprintAob> blueprints;   // Tier 2A (ADR-065)
    std::vector<CtSymbolField> symbolFields;  // Tier 2B (ADR-065)
    size_t entries = 0;      // CheatEntry blocks seen
    size_t imported = 0;
    size_t importedPointer = 0;
    size_t importedAobNop = 0;
    size_t skippedPointer = 0;
    size_t skippedScript = 0;
    size_t skippedOther = 0;
    std::vector<std::string> notes;   // one line per skipped/odd entry
    std::string error;                // set only when the file is not a table at all
    bool ok() const { return error.empty(); }
};

// Map a table type string ("4 Bytes", "Float", ...) to our ScanType index.
// Returns -1 when unknown.
int ct_type_index(const std::string& variableType) noexcept;

// Normalize an AOB pattern string (?, ??, *, **, x, xx -> ??, uppercase hex,
// single-space separated). Returns false if invalid or < minFixed concrete bytes.
bool ct_normalize_aob(std::string_view raw, std::string& out, size_t minFixed = 4);

// Parse .CT XML. Never throws; unsupported entries are counted and noted.
CtImportResult parse_ct(const std::string& xml);

} // namespace hx
