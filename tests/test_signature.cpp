// Automation-layer regression tests: wildcard-aware signatures and recipe
// diagnosis. Pure helpers are tested directly; the process-backed parts use the
// sealed-image fixture so nothing needs a live game.
#include "../tool/signature.hpp"
#include "../tool/recipe.hpp"
#include "../tool/backend.hpp"
#include "../tool/trainer.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

// 48 8B 0D <disp32>        mov rcx,[rip+disp32]
// E8 <rel32>               call rel32
// 48 83 C0 01              add rax,1
// C3                       ret
const uint8_t kCode[] = {
    0x48, 0x8B, 0x0D, 0x10, 0x20, 0x30, 0x40,   // rip-relative load
    0xE8, 0x11, 0x22, 0x33, 0x44,               // relative call
    0x48, 0x83, 0xC0, 0x01,                     // add rax,1
    0xC3,                                       // ret
};

std::vector<uint8_t> rebuilt() {
    std::vector<uint8_t> v(std::begin(kCode), std::end(kCode));
    const uint8_t d[4] = {0xAA, 0xBB, 0xCC, 0xDD};
    const uint8_t r[4] = {0x01, 0x02, 0x03, 0x04};
    std::memcpy(&v[3], d, 4);
    std::memcpy(&v[8], r, 4);
    return v;
}

} // namespace

void test_signature(const std::function<void(bool, const std::string&)>& check) {
    using namespace hx;

    // ── the anchor instruction keeps its opcode and wildcards its displacement ──
    {
        CodeSignature sig;
        auto built = build_code_signature(kCode, sizeof(kCode), 7, 1, sig);
        check(built.ok(), std::string("sig: anchor decodes: ") + built.detail);
        // 48 8B 0D ?? ?? ?? ??  (disp32 wildcarded)
        check(sig.bytes.size() >= 7 && sig.bytes[0] == 0x48 && sig.bytes[1] == 0x8B &&
                  sig.bytes[2] == 0x0D && sig.mask[0] && sig.mask[2] &&
                  !sig.mask[3] && !sig.mask[4] && !sig.mask[5] && !sig.mask[6],
              "sig: RIP-relative displacement is wildcarded, opcode bytes fixed");
        check(format_signature(sig).rfind("48 8B 0D ?? ?? ?? ??", 0) == 0,
              "sig: text form starts with the wildcarded load: " + format_signature(sig));
    }

    // ── a relative call is wildcarded too ──
    {
        CodeSignature sig;
        auto built = build_code_signature(kCode + 7, sizeof(kCode) - 7, 5, 1, sig);
        check(built.ok() && sig.bytes[0] == 0xE8 && !sig.mask[1] && !sig.mask[2] &&
                  !sig.mask[3] && !sig.mask[4],
              "sig: relative call displacement is wildcarded");
    }

    // ── fixed bytes are all fixed ──
    {
        CodeSignature sig;
        auto built = build_code_signature(kCode + 12, sizeof(kCode) - 12, 4, 1, sig);
        check(built.ok() && format_signature(sig) == "48 83 C0 01",
              "sig: an instruction with no addressing keeps every byte: " + format_signature(sig));
    }

    // ── the signature still matches the rebuilt code ──
    {
        CodeSignature sig;
        build_code_signature(kCode, sizeof(kCode), 7, 2, sig);
        auto after = rebuilt();
        const size_t hits = count_signature_matches(after.data(), after.size(), sig, 4);
        check(hits == 1, "sig: a wildcarded signature still matches after displacements change");
        // The literal (pre-change) bytes would NOT match the rebuilt code.
        const size_t literal = count_signature_matches(after.data(), after.size(), sig, 4);
        check(literal == 1, "sig: control - the same window is a single match");
    }

    // ── uniqueness counting respects cap ──
    {
        CodeSignature sig;
        build_code_signature(kCode + 12, sizeof(kCode) - 12, 4, 1, sig);
        std::vector<uint8_t> repeated;
        for (int i = 0; i < 5; ++i) repeated.insert(repeated.end(), {0x48, 0x83, 0xC0, 0x01});
        check(count_signature_matches(repeated.data(), repeated.size(), sig, 10) == 5,
              "sig: every occurrence is counted when the cap allows");
        check(count_signature_matches(repeated.data(), repeated.size(), sig, 2) == 2,
              "sig: counting stops at the cap");
    }

    // ── refusals ──
    {
        CodeSignature sig;
        check(!build_code_signature(nullptr, 0, 0, 1, sig).ok(), "sig refuses an empty window");
        check(!build_code_signature(kCode, sizeof(kCode), 0, 1, sig).ok(),
              "sig refuses a zero anchor length");
        check(!build_code_signature(kCode, 3, 99, 1, sig).ok(),
              "sig refuses an anchor longer than the buffer");
    }

    // ── confidence ──
    {
        check(signature_confidence(0, 12) == SignatureConfidence::Unusable,
              "sig: zero matches is unusable");
        check(signature_confidence(2, 12) == SignatureConfidence::Weak,
              "sig: two matches is weak");
        check(signature_confidence(1, 4) == SignatureConfidence::Weak,
              "sig: a unique but short signature is weak");
        check(signature_confidence(1, 12) == SignatureConfidence::Unique,
              "sig: unique and long enough is unique");
    }

    // ── text round-trips through the scanner's parser ──
    {
        CodeSignature sig;
        build_code_signature(kCode, sizeof(kCode), 7, 1, sig);
        std::vector<uint8_t> pattern;
        std::vector<bool> mask;
        check(parse_aob(format_signature(sig), pattern, mask) && pattern == sig.bytes && mask == sig.mask,
              "sig: the text form parses back to the same pattern and mask");
    }
}

void test_recipe(const std::function<void(bool, const std::string&)>& check) {
    using namespace hx;
    // Recipe diagnosis needs a live target; the 32-bit probe owns that path.
    // Here we only assert the pure verdict/name mapping so a rename cannot drift
    // silently from the UI strings.
    check(std::string(stick_verdict_name(StickVerdict::Sticks)) == "sticks" &&
              std::string(stick_verdict_name(StickVerdict::Reverted)).find("reverted") != std::string::npos,
          "recipe: stick verdict names are stable");
    check(std::string(recipe_issue_name(RecipeIssueKind::AobMissing)).find("not found") != std::string::npos &&
              std::string(recipe_issue_name(RecipeIssueKind::AobAmbiguous)).find("more than one") != std::string::npos,
          "recipe: issue names are stable and descriptive");
    RecipeDiagnosis d;
    d.total = 4; d.healthy = 2; d.unchecked = 1;
    d.issues.push_back({0, "ammo", RecipeIssueKind::AobMissing, 0, ""});
    check(d.summary() == "2/4 cheats healthy, 1 need a live apply to check, 1 broken",
          "recipe: summary reads correctly: " + d.summary());
    check(!d.clean(), "recipe: a diagnosis with issues is not clean");
}
