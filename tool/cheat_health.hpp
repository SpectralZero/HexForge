// cheat_health.hpp — cheat health + version metadata ("Dependabot for cheats", ADR-032).
//
// Each cheat may carry one #VERSION record: the game build it was authored
// against (module TimeDateStamp, SizeOfImage, exe hash), the AOB bytes and the
// bytes that matched at that build. On attach+inject, validation compares the
// recorded build and bytes with the live target and reports healthy / changed /
// missing / unknown. Suggesting a replacement AOB is read-only and never
// applied without an explicit user click. Pure logic lives here so Studio and
// hexforge_data_test share it.
#pragma once

#include "backend.hpp"
#include "trainer.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace hx {

inline constexpr size_t kMaxHealthAobBytes = 64;

enum class CheatHealth {
    Unknown,   // no version record (old document) or not checked
    Healthy,   // live match equals the recorded bytes
    Changed,   // AOB still matches but bytes differ from recorded bytes
    Broken,    // AOB no longer matches / pattern missing
    Paused,    // cannot be checked in the current state (script/code cheat)
};

const char* cheat_health_name(CheatHealth health) noexcept;

struct CheatHealthReport {
    size_t index = 0;
    CheatHealth health = CheatHealth::Unknown;
    std::string detail;
    // Live evidence:
    bool hasLive = false;
    uintptr_t liveSite = 0;
    std::vector<uint8_t> oldAob;      // recorded pattern
    std::vector<uint8_t> oldBytes;    // recorded bytes at match
    std::vector<uint8_t> newBytes;    // bytes currently at the matched site
    size_t diffOffset = SIZE_MAX;     // first differing byte, SIZE_MAX when equal
    std::vector<uint8_t> suggestedAob; // replacement pattern, empty when none
    std::string suggestedAobText;
    bool buildChanged = false;        // moduleTimeDateStamp differs from live
    uint32_t liveTimeDateStamp = 0;
    uint32_t liveSizeOfImage = 0;
    uint32_t liveExeHash32 = 0;
};

// Recorded build metadata for the target module named by the cheat/trainer
// (empty module = main module). Read-only against the live target.
struct TargetBuildInfo {
    bool known = false;
    uint32_t timeDateStamp = 0;
    uint32_t sizeOfImage = 0;
    uint32_t exeHash32 = 0;
    std::string moduleName;
};

struct ModuleBuildStamp {
    std::string moduleName;        // matched module (empty = main module)
    uintptr_t base = 0;
    uint32_t timeDateStamp = 0;
    uint32_t sizeOfImage = 0;
    uint32_t exeHash32 = 0;
    bool known = false;
};

// Read build metadata for every loaded module (bounded; read-only).
std::vector<ModuleBuildStamp> read_all_module_builds(const Target& target);

TargetBuildInfo read_target_build_info(const Target& target, const std::string& module = {});

// FNV-1a 32-bit over the module image bytes (bounded prefix).
uint32_t hash_bytes32(const uint8_t* data, size_t size) noexcept;

// Fill a cheat's version record from the current target (AOB cheats: locate
// the site and store the matched bytes; value/pointer: metadata + hash only).
bool capture_cheat_version(const Target& target, const Cheat& cheat, CheatVersion& out,
                           std::string* error = nullptr,
                           const std::vector<ModuleBuildStamp>* builds = nullptr);

// Validate one cheat against the live target. Read-only; never edits `cheat`.
CheatHealthReport validate_cheat_health(const Target& target, const Cheat& cheat, size_t index,
                                         const std::vector<ModuleBuildStamp>* builds = nullptr);

// Validate every cheat. `buildChanged` is set when the module's TimeDateStamp
// differs from the recorded build on at least one healthy/changed cheat.
struct TrainerHealthSummary {
    std::vector<CheatHealthReport> reports;
    bool moduleBuildChanged = false;
    uint32_t recordedTimeDateStamp = 0;
    uint32_t liveTimeDateStamp = 0;
    std::string moduleName;
};

TrainerHealthSummary validate_trainer_health(const Target& target, const TrainerDoc& doc);

// Suggest a replacement AOB near the recorded site (bounded nearby search for
// the recorded byte sequence; returns empty when nothing nearby is close).
std::vector<uint8_t> suggest_replacement_aob(const Target& target,
                                             const std::vector<uint8_t>& oldBytes,
                                             uintptr_t oldSite, size_t window = 0x400);

// "48 8B ?? E8" — parse/format helpers shared with AOB strings.
std::string format_aob_bytes(const std::vector<uint8_t>& bytes);

} // namespace hx
