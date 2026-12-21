#pragma once

// External .CT import (Phase F, part 1; extended by ADR-043).
//
// A .CT file is XML. HexForge imports fixed-address value cheats, module-relative
// value cheats, and module-relative multi-level pointer chains (with XML
// <Offsets> reversed from bottom-to-top into base-to-leaf dereference order,
// capped at kCtMaxPointerDepth). External auto-assembler scripts are reported as
// skipped, never auto-executed.
//
// Pure: parses a string, no file or process access, so it is unit testable.

#include <cstdint>
#include <string>
#include <vector>

namespace hx {

inline constexpr size_t kCtMaxPointerDepth = 16;

struct CtCheat {
    std::string description;
    int type = 2;            // our ScanType index: 0 I8,1 I16,2 I32,3 I64,4 F32,5 F64
    bool moduleRelative = false;
    bool isPointer = false;  // true when <Offsets> defines a multi-level pointer chain
    std::wstring module;     // when moduleRelative
    uintptr_t value = 0;     // absolute address, or RVA when moduleRelative
    std::vector<int64_t> offsets; // base-to-leaf dereference offsets (ADR-043)
};

struct CtImportResult {
    std::vector<CtCheat> cheats;
    size_t entries = 0;      // CheatEntry blocks seen
    size_t imported = 0;
    size_t importedPointer = 0;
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

// Parse .CT XML. Never throws; unsupported entries are counted and noted.
CtImportResult parse_ct(const std::string& xml);

} // namespace hx
