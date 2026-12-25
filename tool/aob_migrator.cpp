// aob_migrator.cpp — C3 Zydis-semantic AOB update migrator (ADR-055).
#include "aob_migrator.hpp"

#include <Zydis/Zydis.h>
#include <cstdio>

namespace hx {

static std::string format_masked_aob(const std::vector<uint8_t>& pat,
                                     const std::vector<uint8_t>& mask) {
    std::string out;
    out.reserve(pat.size() * 3);
    for (size_t i = 0; i < pat.size(); ++i) {
        if (i) out.push_back(' ');
        if (i < mask.size() && mask[i] == 0) {
            out += "??";
        } else {
            char b[4];
            std::snprintf(b, sizeof(b), "%02X", pat[i]);
            out += b;
        }
    }
    return out;
}

bool build_semantic_aob(const std::vector<uint8_t>& origBytes,
                        bool is32Bit,
                        std::vector<uint8_t>& patternOut,
                        std::vector<uint8_t>& maskOut,
                        std::string& patternTextOut,
                        std::string* error) {
    if (error) error->clear();
    if (origBytes.size() < 4 || origBytes.size() > 64) {
        if (error) *error = "original byte window must be 4..64 bytes";
        return false;
    }

    ZydisDecoder dec;
    ZydisDecoderInit(&dec,
                     is32Bit ? ZYDIS_MACHINE_MODE_LEGACY_32 : ZYDIS_MACHINE_MODE_LONG_64,
                     is32Bit ? ZYDIS_STACK_WIDTH_32 : ZYDIS_STACK_WIDTH_64);

    patternOut = origBytes;
    maskOut.assign(origBytes.size(), 1);

    size_t off = 0;
    while (off < origBytes.size()) {
        ZydisDecodedInstruction insn;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec,
                                                 origBytes.data() + off,
                                                 origBytes.size() - off,
                                                 &insn, ops))) {
            // Trailing partial instruction bytes: wildcard them so boundary drift doesn't break matching.
            for (size_t k = off; k < origBytes.size(); ++k) maskOut[k] = 0;
            break;
        }
        // Wildcard 32-bit RIP-relative displacements and large 4-byte memory displacements
        // (struct offsets <= 0x7F in disp8 are preserved to keep pattern specificity high).
        if (insn.raw.disp.size >= 32 && insn.raw.disp.offset > 0) {
            const size_t dOff = off + insn.raw.disp.offset;
            const size_t dLen = insn.raw.disp.size / 8;
            for (size_t k = 0; k < dLen && dOff + k < maskOut.size(); ++k)
                maskOut[dOff + k] = 0;
        }
        // Wildcard relative branch/call immediates (E8/E9/0F 8x rel32) and 64-bit absolute immediates.
        for (int i = 0; i < 2; ++i) {
            if (insn.raw.imm[i].size >= 32 && insn.raw.imm[i].offset > 0 &&
                (insn.raw.imm[i].is_relative || insn.raw.imm[i].size == 64)) {
                const size_t iOff = off + insn.raw.imm[i].offset;
                const size_t iLen = insn.raw.imm[i].size / 8;
                for (size_t k = 0; k < iLen && iOff + k < maskOut.size(); ++k)
                    maskOut[iOff + k] = 0;
            }
        }
        off += insn.length;
    }

    size_t fixed = 0;
    for (uint8_t m : maskOut) if (m) ++fixed;
    if (fixed < 4) {
        if (error) *error = "semantic pattern has fewer than 4 fixed opcode bytes (too weak to migrate safely)";
        return false;
    }
    patternTextOut = format_masked_aob(patternOut, maskOut);
    return true;
}

AobMigrationResult migrate_aob_in_buffer(const std::vector<uint8_t>& origBytes,
                                         const uint8_t* moduleBytes,
                                         size_t moduleSize,
                                         bool is32Bit) {
    AobMigrationResult res;
    if (!moduleBytes || moduleSize < origBytes.size()) {
        res.status = MigrateStatus::InvalidInput;
        res.reason = "target module buffer is smaller than the original byte window";
        return res;
    }

    std::vector<uint8_t> pat, mask;
    std::string err;
    if (!build_semantic_aob(origBytes, is32Bit, pat, mask, res.semanticPattern, &err)) {
        res.status = MigrateStatus::InvalidInput;
        res.reason = err;
        return res;
    }
    for (uint8_t m : mask) if (m) ++res.fixedBytes;

    const size_t n = pat.size();
    const size_t limit = moduleSize - n;
    for (size_t pos = 0; pos <= limit; ++pos) {
        bool ok = true;
        for (size_t j = 0; j < n; ++j) {
            if (mask[j] && moduleBytes[pos + j] != pat[j]) { ok = false; break; }
        }
        if (ok) {
            if (res.matchCount == 0) res.matchOffset = pos;
            ++res.matchCount;
            if (res.matchCount > 1) break; // fail-closed as soon as ambiguity is proven
        }
    }

    if (res.matchCount == 0) {
        res.status = MigrateStatus::NoMatch;
        res.reason = "no match found in updated module for semantic pattern: " + res.semanticPattern;
        return res;
    }
    if (res.matchCount > 1) {
        res.status = MigrateStatus::Ambiguous;
        res.reason = "semantic pattern matched multiple sites (refused; unique match required)";
        return res;
    }

    res.status = MigrateStatus::UniqueMatch;
    std::vector<uint8_t> concrete(moduleBytes + res.matchOffset, moduleBytes + res.matchOffset + n);
    std::vector<uint8_t> allFixed(n, 1);
    res.newExactBytes = format_masked_aob(concrete, allFixed);
    res.reason = "unique match found";
    return res;
}

} // namespace hx
