#include "recipe.hpp"

#include <chrono>
#include <cstring>
#include <thread>

namespace hx {

const char* recipe_issue_name(RecipeIssueKind kind) noexcept {
    switch (kind) {
        case RecipeIssueKind::None: return "ok";
        case RecipeIssueKind::AobMissing: return "signature not found";
        case RecipeIssueKind::AobAmbiguous: return "signature matches more than one place";
        case RecipeIssueKind::PointerBroken: return "pointer path no longer resolves";
        case RecipeIssueKind::ValueUnreadable: return "address unreadable";
        case RecipeIssueKind::InvalidConfig: return "invalid cheat configuration";
    }
    return "unknown";
}

const char* stick_verdict_name(StickVerdict verdict) noexcept {
    switch (verdict) {
        case StickVerdict::NotTested: return "not tested";
        case StickVerdict::Sticks: return "sticks";
        case StickVerdict::Reverted: return "reverted by the game";
        case StickVerdict::Unreadable: return "address unreadable";
        case StickVerdict::BadValue: return "value is not a number";
        case StickVerdict::WriteFailed: return "write failed";
    }
    return "unknown";
}

const char* signature_confidence_name(SignatureConfidence confidence) noexcept {
    switch (confidence) {
        case SignatureConfidence::Unusable: return "unusable";
        case SignatureConfidence::Weak: return "weak";
        case SignatureConfidence::Unique: return "unique";
    }
    return "unknown";
}

SignatureConfidence signature_confidence(size_t matchCount, size_t fixedBytes,
                                         size_t minimumFixed) noexcept {
    if (matchCount == 0) return SignatureConfidence::Unusable;
    if (matchCount > 1) return SignatureConfidence::Weak;
    return fixedBytes >= minimumFixed ? SignatureConfidence::Unique : SignatureConfidence::Weak;
}

std::string RecipeDiagnosis::summary() const {
    std::string text = std::to_string(healthy) + "/" + std::to_string(total) + " cheats healthy";
    if (unchecked) text += ", " + std::to_string(unchecked) + " need a live apply to check";
    if (!issues.empty()) text += ", " + std::to_string(issues.size()) + " broken";
    return text;
}

namespace {

// A pointer chain is healthy when it resolves and its final address is readable.
bool pointer_readable(const Target& t, const PtrChain& chain) {
    const uintptr_t a = t.resolve_chain(chain);
    if (!a) return false;
    uint8_t probe = 0;
    return t.read(a, &probe, 1);
}

} // namespace

RecipeDiagnosis diagnose_recipe(const Target& target, const TrainerDoc& doc,
                                std::atomic<bool>* cancel) {
    RecipeDiagnosis report;
    report.total = doc.cheats.size();
    if (!target.attached()) {
        report.unchecked = doc.cheats.size();
        return report;
    }

    for (size_t i = 0; i < doc.cheats.size(); ++i) {
        if (cancel && cancel->load()) break;
        const Cheat& c = doc.cheats[i];
        RecipeIssue issue;
        issue.index = i;
        issue.label = c.label;
        switch (c.kind) {
            case 1: {   // AOB NOP
                std::vector<uint8_t> pattern;
                std::vector<bool> mask;
                if (!parse_aob(c.aob, pattern, mask)) {
                    issue.kind = RecipeIssueKind::InvalidConfig;
                    issue.detail = "the saved pattern is not valid hex with ?? wildcards";
                    break;
                }
                const size_t matches = target.pattern_match_count(pattern, mask, 3, true);
                issue.matchCount = matches;
                if (matches == 0) { issue.kind = RecipeIssueKind::AobMissing; issue.detail = c.aob; }
                else if (matches > 1) { issue.kind = RecipeIssueKind::AobAmbiguous; issue.detail = c.aob; }
                break;
            }
            case 3: {   // pointer-chain value
                if (!pointer_readable(target, c.pointer)) {
                    issue.kind = RecipeIssueKind::PointerBroken;
                    issue.detail = format_pointer_chain(c.pointer);
                }
                break;
            }
            case 0: {   // fixed-address value
                uint8_t probe = 0;
                if (!c.addr || !target.read(c.addr, &probe, 1)) {
                    issue.kind = RecipeIssueKind::ValueUnreadable;
                    issue.detail = "fixed address";
                }
                break;
            }
            case 2:
                ++report.unchecked;
                continue;
            case 5:   // Lua script cheat: needs a live eval to check
                ++report.unchecked;
                continue;
            default:
                issue.kind = RecipeIssueKind::InvalidConfig;
                issue.detail = "unknown cheat kind " + std::to_string(c.kind);
                break;
        }
        if (issue.kind == RecipeIssueKind::None) ++report.healthy;
        else report.issues.push_back(std::move(issue));
    }
    return report;
}

StickResult test_value_stick(Target& target, Cheat& cheat, int settleMs) {
    StickResult result;

    // Reuse the product's own writer so this cannot diverge from "Set".
    const uintptr_t address = resolve_value_address(target, cheat);
    if (!address) {
        result.verdict = StickVerdict::Unreadable;
        result.detail = cheat.rtError.empty() ? "the value address did not resolve" : cheat.rtError;
        result.advice = "Nothing was written. Fix the address or pointer path first.";
        return result;
    }
    const size_t size = type_size(scan_type_of(cheat.type));
    uint8_t original[8] = {};
    if (!target.read(address, original, size)) {
        result.verdict = StickVerdict::Unreadable;
        result.detail = "could not read the current value";
        result.advice = "Nothing was written.";
        return result;
    }

    if (!apply_value_cheat(target, cheat, /*freezing=*/false)) {
        // Distinguish "bad value text" from a write failure using the library's own
        // error text, so the advice matches what Set would have said.
        const bool bad = cheat.rtError.find("invalid value") != std::string::npos ||
                         cheat.rtError.find("parse") != std::string::npos;
        result.verdict = bad ? StickVerdict::BadValue : StickVerdict::WriteFailed;
        result.detail = cheat.rtError;
        result.advice = "Nothing was changed.";
        return result;
    }

    // If the requested value equals the current one, the settle test cannot tell
    // "it stuck" from "the game rewrote the same number". Say so instead of
    // guessing.
    uint8_t desired[8] = {};
    const bool desiredOk = parse_typed_value(scan_type_of(cheat.type), cheat.value, desired, nullptr);
    if (desiredOk && std::memcmp(desired, original, size) == 0) {
        result.verdict = StickVerdict::NotTested;
        result.detail = "the value you entered is already the current value";
        result.advice = "Enter a different number, then test again, so a change is visible.";
        return result;
    }

    if (settleMs > 0) std::this_thread::sleep_for(std::chrono::milliseconds(settleMs));

    uint8_t after[8] = {};
    if (!target.read(address, after, size)) {
        result.verdict = StickVerdict::Unreadable;
        result.detail = "the address became unreadable after writing";
        result.advice = "The value address may have been freed.";
        return result;
    }
    if (std::memcmp(after, original, size) == 0) {
        // Unchanged original means the write never took effect OR the game
        // recomputed it back to the same number. Either way a freeze is not
        // trustworthy here, and we have already restored nothing (we did not
        // change anything net).
        result.verdict = StickVerdict::Reverted;
        result.detail = "the game kept its own value";
        result.advice = "Freezing this address will not work. Use Find Writes and a code patch instead.";
        return result;
    }

    // Compare against the desired bytes to tell "sticks" from "game recomputed a
    // different number". apply_value_cheat parsed cheat.value; desiredOk was
    // derived the same way above.
    if (desiredOk) {
        if (std::memcmp(after, desired, size) == 0) {
            result.verdict = StickVerdict::Sticks;
            result.detail = "the value stayed at your number";
            result.advice = "Freezing this address is safe; the game does not overwrite it.";
            return result;
        }
    }
    // The value changed but not to what we wrote: the game recomputed it. Put the
    // original back so we do not leave a surprising number behind, then advise a
    // patch.
    target.write(address, original, size);
    result.verdict = StickVerdict::Reverted;
    result.detail = "the game replaced the value with its own";
    result.advice = "A freeze will not hold. Use Find Writes and a code patch instead.";
    return result;
}

} // namespace hx
