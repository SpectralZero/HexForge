#pragma once

// Instruction effect analysis for safe "replace this instruction" patches.
//
// When HexForge replaces the code at a site with user code, two things can go
// wrong that have nothing to do with the user's intent:
//
//   flags  - the instruction(s) being replaced did not change the CPU flags, but
//            the user's code does, so code running afterwards sees flags it was
//            never supposed to see.
//   stack  - the user's code leaves RSP different from when it started, so the
//            game's own `ret` later jumps into garbage.
//
// This module answers both questions from machine code, using Zydis. It is
// deliberately conservative: an instruction it does not recognise is treated as
// flag-writing (safe to wrap) rather than flag-neutral (unsafe to assume).
//
// Pure and process-free, so it can be unit tested.

#include <cstddef>
#include <cstdint>
#include <string>

namespace hx {

struct CodeEffects {
    bool writesFlags = true;      // conservative default
    bool touchesStack = false;    // push/pop/sub rsp/... present
    bool stackBalanced = true;    // pushes == pops and no call/ret/leave
    bool hasControlTransfer = false;  // call/ret/leave/int present
    bool writesRsp = false;       // an instruction writes RSP/ESP directly
    bool decoded = true;
    std::string detail;           // first reason, for a refusal message
};

// Classify a whole instruction sequence (the user's cave body, or the
// instructions being replaced).
CodeEffects analyze_code(const uint8_t* code, size_t length);

// True when the instruction is known NOT to modify the CPU flags. Anything not
// on this explicit list is reported as flag-writing.
bool mnemonic_is_flag_neutral(uint16_t zydis_mnemonic) noexcept;

} // namespace hx
