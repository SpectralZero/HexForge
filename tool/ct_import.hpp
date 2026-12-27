#pragma once

// External .CT import (Phase F, part 1; extended by ADR-043, ADR-065, ADR-066).
//
// 4-Tier Pro-Ultra .CT Engine (strictly fail-closed, bounded, zero auto-exec):
//   - Tier 1A: Static values, module+RVA ("mod.exe"+RVA / mod.dll+RVA), and
//              multi-level pointer chains (ADR-043, depth <= 16).
//   - Tier 1B: Pure AOB-NOP scripts (aobscanmodule/aobscan + nop / db 90).
//   - Tier 1C (ADR-066): Pure non-NOP byte-patch scripts (db EB, db 31 C0 C3,
//              optional sym+offset:) ONLY when [DISABLE] or assert() proves
//              exact equal-length original bytes. Always added OFF.
//   - Tier 2 (ADR-066): Recursive XML parent-stack offset resolution (ONLY when
//              child <Address> literally starts with '+' or '-') + dynamic symbol
//              struct fields (pPlayer+0x8, player_ptr, [player_ptr]+C, etc.).
//   - Tier 3 (ADR-066): Bounded linear AOB mining across <AssemblerScript>,
//              {$lua} blocks, AND top-level <LuaScript> (256 KiB / 2 MiB caps,
//              zero regex, deduplicated normalized patterns) for live batch
//              validation, Zydis +NOP, Zydis +Capture Ptr, and +Lua hooks.
//
// Pure: parses a string, no file or process access, so it is unit testable.

#include <cstdint>
#include <string>
#include <vector>

namespace hx {

inline constexpr size_t kCtMaxPointerDepth   = 16;
inline constexpr size_t kCtMaxXmlNesting     = 32;
inline constexpr size_t kCtMaxScriptBytes    = 256u * 1024u;
inline constexpr size_t kCtMaxTotalLuaBytes  = 2u * 1024u * 1024u;
inline constexpr size_t kCtMaxAobNops        = 512;
inline constexpr size_t kCtMaxBytePatches    = 512;
inline constexpr size_t kCtMaxBlueprints     = 512;
inline constexpr size_t kCtMaxSymbolFields   = 1024;

struct CtCheat {
    std::string description;
    int type = 2;            // our ScanType index: 0 I8,1 I16,2 I32,3 I64,4 F32,5 F64
    bool moduleRelative = false;
    bool isPointer = false;  // true when <Offsets> defines a multi-level pointer chain
    std::wstring module;     // when moduleRelative
    uintptr_t value = 0;     // absolute address, or RVA when moduleRelative
    std::vector<int64_t> offsets; // base-to-leaf dereference offsets (ADR-043)
};

// Tier 1B (ADR-065): Pure AOB-NOP script eligible for 1-click Kind 1 import (always OFF).
struct CtAobNopCheat {
    std::string description;
    std::string symbol;
    std::string module;      // empty if aobscan (process-wide)
    std::string aobPattern;  // normalized uppercase hex + "??" wildcards
    int nopLength = 0;       // 1..32 bytes
};

// Tier 1C (ADR-066): Pure non-NOP byte-patch script with proven equal-length original bytes.
struct CtBytePatchCheat {
    std::string description;
    std::string symbol;
    std::string module;      // empty if aobscan
    std::string aobPattern;  // normalized uppercase hex + "??" wildcards
    int siteOffset = 0;      // offset from AOB match (0..64)
    std::vector<uint8_t> patchBytes; // 1..32 bytes written on ENABLE
    std::vector<uint8_t> origBytes;  // exact equal-length original bytes from DISABLE/assert
};

// Tier 3 (ADR-065/066): Deduplicated AOB hook site from scripts / {$lua} / <LuaScript>.
struct CtBlueprintAob {
    std::string symbol;
    std::string module;      // empty if aobscan / aobscanregion
    std::string aobPattern;  // normalized uppercase hex + "??" wildcards
    std::vector<std::string> usedBy;
    bool hasLua = false;
    bool hasAlloc = false;

    // Transient live validation results (populated by "Check All on Target", never serialized).
    int liveStatus = 0;      // 0 = unchecked, 1 = UNIQUE, 2 = AMBIGUOUS, 3 = MISSING
    uintptr_t liveAddr = 0;
    size_t liveMatchCount = 0;
    std::string liveModOff;
};

// Tier 2B (ADR-065/066): Dynamic symbol offset field (e.g. player_ptr + 0xC = Stamina).
struct CtSymbolField {
    std::string symbol;      // e.g. "player_ptr", "pPlayer"
    std::string description; // e.g. "Current Stamina"
    int type = 2;            // ScanType index 0..5
    int64_t offset = 0;      // struct field offset in bytes
    bool derefChain = false; // true when XML had <Offsets> or [sym]+off
};

struct CtImportResult {
    std::vector<CtCheat> cheats;
    std::vector<CtAobNopCheat> aobNops;          // Tier 1B (ADR-065)
    std::vector<CtBytePatchCheat> bytePatches;   // Tier 1C (ADR-066)
    std::vector<CtBlueprintAob> blueprints;      // Tier 3 (ADR-065/066)
    std::vector<CtSymbolField> symbolFields;     // Tier 2B (ADR-065/066)
    size_t entries = 0;      // CheatEntry blocks seen
    size_t imported = 0;
    size_t importedPointer = 0;
    size_t importedAobNop = 0;
    size_t importedBytePatch = 0;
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
