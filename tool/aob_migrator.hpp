// aob_migrator.hpp — C3 Zydis-semantic AOB update migrator (ADR-055).
// Decodes original bytes with Zydis, wildcards volatile RIP/displacement/branch
// immediates, scans the updated module, and admits ONLY a unique (1-of-1) match.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace hx {

enum class MigrateStatus {
    UniqueMatch,
    NoMatch,
    Ambiguous,
    InvalidInput,
};

struct AobMigrationResult {
    MigrateStatus status = MigrateStatus::InvalidInput;
    std::string   semanticPattern;   // Zydis-wildcarded AOB text (e.g. "48 8B 05 ?? ?? ?? ?? 89 41 20")
    std::string   newExactBytes;     // Concrete bytes found at the unique match
    uint64_t      matchOffset = 0;   // Offset within scanned buffer / module
    size_t        matchCount  = 0;
    size_t        fixedBytes  = 0;
    std::string   reason;
};

// Build a semantic AOB pattern by decoding `origBytes` as x64 (or x86 when
// `is32Bit` is true) with Zydis and wildcarding volatile displacement/rel-imm
// bytes while preserving opcodes, prefixes, ModRM/SIB, and small immediates.
bool build_semantic_aob(const std::vector<uint8_t>& origBytes,
                        bool is32Bit,
                        std::vector<uint8_t>& patternOut,
                        std::vector<uint8_t>& maskOut,
                        std::string& patternTextOut,
                        std::string* error = nullptr);

// Scan `moduleBytes` for the Zydis-semantic AOB derived from `origBytes`.
// Fail-closed: returns UniqueMatch ONLY when matchCount == 1 and fixedBytes >= 4.
AobMigrationResult migrate_aob_in_buffer(const std::vector<uint8_t>& origBytes,
                                         const uint8_t* moduleBytes,
                                         size_t moduleSize,
                                         bool is32Bit = false);

} // namespace hx
