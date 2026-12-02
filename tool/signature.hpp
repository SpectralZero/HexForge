#pragma once

// Wildcard-aware code signatures (the "FLiNG-grade" AOB).
//
// A literal byte dump of an instruction sequence stops matching the moment the
// game is rebuilt, because the bytes it contains include branch displacements and
// RIP-relative offsets, which change when anything moves. A useful signature
// keeps the opcode/ModRM bytes and wildcards exactly those fields, so it survives
// a rebuild and still identifies the same code.
//
// This module is pure: it decodes a caller-supplied byte window with Zydis and
// produces pattern+mask. It never touches a process. Counting matches against
// live memory is Target::pattern_match_count (backend), which takes the same
// pattern+mask shape parse_aob already produces.

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace hx {

struct CodeSignature {
    std::vector<uint8_t> bytes;   // fixed bytes where mask is true; 0 elsewhere
    std::vector<bool> mask;       // true = must match, false = wildcard
    size_t instructionBytes = 0;  // bytes of the anchored (first) instruction
    size_t coveredBytes = 0;      // bytes of the window this pattern covers
    bool unique = false;          // set by the caller after a match count

    bool empty() const noexcept { return bytes.empty(); }
};

enum class SignatureError {
    None,
    EmptyWindow,
    InvalidFirstLength,
    DecodeFailed,
    TooShort,
};

const char* signature_error_name(SignatureError error) noexcept;

struct SignatureBuild {
    SignatureError error = SignatureError::None;
    size_t instructionsDecoded = 0;
    std::string detail;
    bool ok() const noexcept { return error == SignatureError::None; }
};

// Build a signature covering `instructions` consecutive instructions starting at
// code[0]. The first instruction is the anchor (for Find Writes, the instruction
// that touched the address). Relative branch displacements, RIP-relative
// displacements and pointer-like 64-bit immediates are wildcarded; every other
// byte is fixed.
//
// `firstInstructionLength` must be the decoded length of the anchor. Returns a
// failure (with a reason) rather than a pattern that could not decode.
SignatureBuild build_code_signature(const uint8_t* code, size_t codeLen,
                                   size_t firstInstructionLength, size_t instructions,
                                   CodeSignature& out) noexcept;

// Count matches of the pattern in a caller-supplied buffer, stopping at `cap`.
// Used to prove uniqueness over the region the signature came from, and in tests.
size_t count_signature_matches(const uint8_t* buffer, size_t len,
                               const CodeSignature& signature, size_t cap) noexcept;

// "48 8B ?? ?? E8 ?? ?? ?? ??" — the same text form parse_aob accepts.
std::string format_signature(const CodeSignature& signature);
std::string format_signature_text(const std::vector<uint8_t>& bytes, const std::vector<bool>& mask);

// Number of fixed (non-wildcard) bytes; a signature that is mostly wildcards is
// not a signature.
size_t signature_fixed_bytes(const CodeSignature& signature) noexcept;

} // namespace hx
