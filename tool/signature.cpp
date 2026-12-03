#include "signature.hpp"

#include <Zydis/Zydis.h>

#include <cstdio>
#include <string>
#include <cstring>

namespace hx {

const char* signature_error_name(SignatureError error) noexcept {
    switch (error) {
        case SignatureError::None: return "none";
        case SignatureError::EmptyWindow: return "empty byte window";
        case SignatureError::InvalidFirstLength: return "invalid anchor instruction length";
        case SignatureError::DecodeFailed: return "instruction could not be decoded";
        case SignatureError::TooShort: return "window too short";
    }
    return "unknown";
}

namespace {

// A 64-bit immediate that looks like an address rather than a constant. Constant
// folding in a rebuilt binary rarely changes a small literal, but an absolute
// address always moves, so wildcarding it is the difference between a signature
// that survives a patch and one that silently stops matching.
bool pointer_like(uint64_t value) {
    return value >= 0x10000ull && value < (1ull << 48);
}

void wildcard_bytes(CodeSignature& sig, size_t begin, size_t count) {
    if (begin >= sig.mask.size()) return;
    const size_t end = (begin + count > sig.mask.size()) ? sig.mask.size() : begin + count;
    for (size_t i = begin; i < end; ++i) {
        sig.mask[i] = false;
        // Zero the byte as well, so the pattern matches exactly what parse_aob
        // produces from the "??" text form. Matchers ignore masked bytes, so this
        // cannot change a match.
        sig.bytes[i] = 0;
    }
}

// Wildcard the fields of one decoded instruction that encode addresses. `base`
// is the instruction's offset within the window.
void wildcard_addressing(ZydisDecoder& dec, const uint8_t* code, size_t codeLen,
                         size_t base, size_t length, CodeSignature& sig) {
    ZydisDecodedInstruction ins;
    ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
    if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, code + base, codeLen - base, &ins, ops)))
        return;

    // Raw displacement covers both `[reg+disp]` and RIP-relative forms.
    if (ins.raw.disp.size) {
        const size_t off = base + ins.raw.disp.offset;
        wildcard_bytes(sig, off, ins.raw.disp.size / 8);
    }
    // Relative immediates are branch displacements (call/jmp/jcc).
    for (int i = 0; i < 2; ++i) {
        if (!ins.raw.imm[i].size) continue;
        if (ins.raw.imm[i].is_relative) {
            const size_t off = base + ins.raw.imm[i].offset;
            wildcard_bytes(sig, off, ins.raw.imm[i].size / 8);
            continue;
        }
        // A pointer-sized absolute immediate.
        if (ins.raw.imm[i].size == 64 && pointer_like(ins.raw.imm[i].value.u)) {
            const size_t off = base + ins.raw.imm[i].offset;
            wildcard_bytes(sig, off, 8);
        }
    }
    (void)length;
}

} // namespace

SignatureBuild build_code_signature(const uint8_t* code, size_t codeLen,
                                    size_t firstInstructionLength, size_t instructions,
                                    CodeSignature& out) noexcept {
    SignatureBuild result;
    out = CodeSignature{};
    if (!code || codeLen == 0) { result.error = SignatureError::EmptyWindow; return result; }
    if (firstInstructionLength == 0 || firstInstructionLength > codeLen) {
        result.error = SignatureError::InvalidFirstLength;
        result.detail = std::to_string(firstInstructionLength) + " > " + std::to_string(codeLen);
        return result;
    }
    if (instructions == 0) instructions = 1;

    ZydisDecoder dec;
    ZydisDecoderInit(&dec, ZYDIS_MACHINE_MODE_LONG_64, ZYDIS_STACK_WIDTH_64);

    // Copy the window verbatim, then clear the bytes that encode addresses.
    // Clearing rather than skipping keeps the pattern the same length as the code,
    // which is what makes `??` positions align in a scan.
    out.bytes.assign(code, code + codeLen);
    out.mask.assign(codeLen, true);

    size_t off = 0;
    size_t decoded = 0;
    size_t anchor = 0;
    while (decoded < instructions && off < codeLen) {
        ZydisDecodedInstruction ins;
        ZydisDecodedOperand ops[ZYDIS_MAX_OPERAND_COUNT];
        if (!ZYAN_SUCCESS(ZydisDecoderDecodeFull(&dec, code + off, codeLen - off, &ins, ops))) {
            result.error = SignatureError::DecodeFailed;
            result.detail = "at offset " + std::to_string(off);
            out = CodeSignature{};
            return result;
        }
        if (decoded == 0) {
            if (ins.length != firstInstructionLength) {
                // The caller's anchor length disagrees with the decoder; trust the
                // decoder but say so, because it means the caller's buffer offset
                // was probably wrong.
                result.detail = "anchor length " + std::to_string(firstInstructionLength) +
                                " != decoded " + std::to_string(ins.length);
            }
            anchor = ins.length;
        }
        wildcard_addressing(dec, code, codeLen, off, ins.length, out);
        off += ins.length;
        ++decoded;
    }
    if (decoded == 0) { result.error = SignatureError::TooShort; return result; }

    out.instructionBytes = anchor;
    out.coveredBytes = off;
    out.bytes.resize(off);
    out.mask.resize(off);
    result.instructionsDecoded = decoded;
    return result;
}

size_t count_signature_matches(const uint8_t* buffer, size_t len,
                               const CodeSignature& signature, size_t cap) noexcept {
    if (!buffer || signature.bytes.empty() || signature.bytes.size() != signature.mask.size())
        return 0;
    const size_t n = signature.bytes.size();
    if (len < n) return 0;

    // Find a fixed byte to memchr on, exactly like the live scanner does.
    size_t firstFixed = n;
    for (size_t i = 0; i < n; ++i)
        if (signature.mask[i]) { firstFixed = i; break; }

    size_t hits = 0;
    if (firstFixed == n) {   // all wildcards: every position matches
        const size_t positions = len - n + 1;
        return positions < cap ? positions : cap;
    }

    const uint8_t needle = signature.bytes[firstFixed];
    size_t searchFrom = 0;
    while (searchFrom + n <= len) {
        // `firstFixed < n` and `searchFrom + n <= len` make this offset < len,
        // but clamp explicitly: a wrong subtraction here becomes a huge memchr
        // length and reads off the end of the buffer.
        const size_t probe = searchFrom + firstFixed;
        if (probe >= len) break;
        const uint8_t* found = static_cast<const uint8_t*>(
            std::memchr(buffer + probe, needle, len - probe));
        if (!found) break;
        const size_t at = static_cast<size_t>(found - buffer) - firstFixed;
        if (at + n > len) break;
        bool match = true;
        for (size_t k = 0; k < n; ++k) {
            if (signature.mask[k] && buffer[at + k] != signature.bytes[k]) { match = false; break; }
        }
        if (match) {
            if (++hits >= cap) return hits;
        }
        searchFrom = at + 1;
    }
    return hits;
}

std::string format_signature_text(const std::vector<uint8_t>& bytes, const std::vector<bool>& mask) {
    std::string out;
    const size_t n = bytes.size() < mask.size() ? bytes.size() : mask.size();
    for (size_t i = 0; i < n; ++i) {
        if (i) out.push_back(' ');
        if (mask[i]) {
            char b[4];
            std::snprintf(b, sizeof(b), "%02X", bytes[i]);
            out += b;
        } else {
            out += "??";
        }
    }
    return out;
}

std::string format_signature(const CodeSignature& signature) {
    return format_signature_text(signature.bytes, signature.mask);
}

size_t signature_fixed_bytes(const CodeSignature& signature) noexcept {
    size_t fixed = 0;
    for (bool m : signature.mask) if (m) ++fixed;
    return fixed;
}

} // namespace hx
