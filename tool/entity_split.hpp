// entity_split.hpp — One-Click "Split Player vs Enemy" faction/team offset
// finder (ADR-062). Strictly read-only; ranks offsets that cleanly separate
// one Player object from 1..16 Enemy objects and drafts a team-checked Lua hook.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace hx {

constexpr size_t kEntitySplitMaxEnemies = 16;
constexpr size_t kEntitySplitMaxBytes   = 0x2000;

struct SplitCandidate {
    size_t   offset      = 0;
    int      width       = 4;       // 4 (int32) or 8 (uint64/vtable)
    uint64_t playerVal   = 0;
    uint64_t enemyVal    = 0;       // representative enemy value
    bool     allEnemiesSame = false;
    int      score       = 0;       // 0..105 (higher = cleaner discriminator)
    std::string note;
};

// Analyze `playerBuf` against 1..16 `enemyBufs` and return top ranked offsets.
std::vector<SplitCandidate> find_entity_split_candidates(
    const std::vector<uint8_t>& playerBuf,
    const std::vector<std::vector<uint8_t>>& enemyBufs,
    size_t maxResults = 32);

// Generate a ready-to-run Lua hook checking `rcx + cand.offset == cand.playerVal`.
// recipe: 0 = God Mode (Player damage=0), 1 = Damage Multiplier (Enemy * umf.param),
//         2 = One-Hit Kill (Enemy damage=9999999).
std::string generate_team_hook_lua(const std::string& targetAddrExpr,
                                   const SplitCandidate& cand,
                                   int recipe);

} // namespace hx
