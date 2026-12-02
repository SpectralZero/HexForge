#pragma once

// Recipe diagnosis and "will this freeze stick?" advice.
//
// A saved trainer ("recipe") is a list of cheats whose anchors are AOB signatures
// or pointer paths. When a game is patched, some of those anchors stop resolving.
// Today the runner simply shows every cheat as unresolved with no explanation, so
// the author has to guess which signature broke. These helpers answer two
// questions the author actually has:
//
//   "which parts of my recipe broke, and why?"      -> diagnose_recipe
//   "will freezing this value work, or do I need a code patch?" -> test_value_stick
//
// Both are read-only except test_value_stick, which writes the *user's own chosen
// value* (the same write "Set" performs) and puts the original back if the game
// overwrites it. It never writes on its own initiative.

#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

#include "backend.hpp"
#include "trainer.hpp"

namespace hx {

enum class RecipeIssueKind {
    None,
    AobMissing,        // signature no longer matches anything
    AobAmbiguous,      // signature matches more than one place
    PointerBroken,     // pointer path resolves to an unreadable address
    ValueUnreadable,   // fixed address cannot be read
    InvalidConfig,     // malformed cheat (bad type, bad pattern)
};

const char* recipe_issue_name(RecipeIssueKind kind) noexcept;

struct RecipeIssue {
    size_t index = 0;             // cheat index in the doc
    std::string label;
    RecipeIssueKind kind = RecipeIssueKind::None;
    size_t matchCount = 0;        // for AOB issues
    std::string detail;
};

struct RecipeDiagnosis {
    size_t total = 0;
    size_t healthy = 0;
    size_t unchecked = 0;         // script cheats: cannot be checked read-only
    std::vector<RecipeIssue> issues;

    bool clean() const noexcept { return issues.empty(); }
    std::string summary() const;
};

// Check every value/AOB cheat in `doc` against the live target. Script cheats
// (kind 2) are counted as `unchecked` because proving a script still fits needs
// the stopped admission path, not a read. Cancellation is honoured between cheats.
RecipeDiagnosis diagnose_recipe(const Target& target, const TrainerDoc& doc,
                                std::atomic<bool>* cancel = nullptr);

enum class StickVerdict {
    NotTested,
    Sticks,      // the value stayed at the desired number after a short settle
    Reverted,    // the game wrote its own value back; a freeze will not hold
    Unreadable,  // could not read the original value
    BadValue,    // the cheat's value text is not a number
    WriteFailed,
};

const char* stick_verdict_name(StickVerdict verdict) noexcept;

struct StickResult {
    StickVerdict verdict = StickVerdict::NotTested;
    std::string detail;
    std::string advice;    // one line the UI can show verbatim
};

// Write the cheat's value once, wait `settleMs`, read it back.
//   - Sticks   : leave the value in place (the user asked to set it).
//   - Reverted : restore the original value, and advise a code patch.
// Any read/write failure is reported, never guessed around.
StickResult test_value_stick(Target& target, Cheat& cheat, int settleMs = 60);

// Confidence for a signature: unique AND enough fixed bytes to be unlikely to
// collide after a rebuild. `minimumFixed` defaults to 6 (an instruction's worth).
enum class SignatureConfidence { Unusable, Weak, Unique };
SignatureConfidence signature_confidence(size_t matchCount, size_t fixedBytes,
                                         size_t minimumFixed = 6) noexcept;
const char* signature_confidence_name(SignatureConfidence confidence) noexcept;

} // namespace hx
