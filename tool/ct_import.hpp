#pragma once

// Cheat Engine .CT import (Phase F, part 1).
//
// A .CT file is XML. HexForge imports the entries it can represent faithfully
// (fixed-address and module-relative value cheats) and reports the rest as
// skipped with a reason, rather than silently dropping or mis-converting them.
// Scripts and pointer-chain entries are reported, not guessed at: rebuilding
// those safely needs the user's own verification.
//
// Pure: parses a string, no file or process access, so it is unit testable.

#include <cstdint>
#include <string>
#include <vector>

namespace hx {

struct CtCheat {
    std::string description;
    int type = 2;            // our ScanType index: 0 I8,1 I16,2 I32,3 I64,4 F32,5 F64
    bool moduleRelative = false;
    std::wstring module;     // when moduleRelative
    uintptr_t value = 0;     // absolute address, or RVA when moduleRelative
};

struct CtImportResult {
    std::vector<CtCheat> cheats;
    size_t entries = 0;      // CheatEntry blocks seen
    size_t imported = 0;
    size_t skippedPointer = 0;
    size_t skippedScript = 0;
    size_t skippedOther = 0;
    std::vector<std::string> notes;   // one line per skipped/odd entry
    std::string error;                // set only when the file is not a table at all
    bool ok() const { return error.empty(); }
};

// Map a CE VariableType string ("4 Bytes", "Float", ...) to our ScanType index.
// Returns -1 when unknown.
int ct_type_index(const std::string& variableType) noexcept;

// Parse .CT XML. Never throws; unsupported entries are counted and noted.
CtImportResult parse_ct(const std::string& xml);

} // namespace hx
