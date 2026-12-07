// brand.hpp — one place for the project identity shown in the GUIs and baked
// into exported trainers. Keep this the single source of truth so the author,
// repository and community links never drift between the Studio and the
// standalone trainer.
#pragma once

namespace hx {

inline constexpr const char* kBrandName  = "HexForge";
inline constexpr const char* kTagline    = "native memory & injection toolkit";
inline constexpr const char* kAuthor     = "SpectralZero";
inline constexpr const char* kRepoUrl    = "https://github.com/SpectralZero/Falcon_Hock";
inline constexpr const char* kRepoLabel  = "GitHub - SpectralZero/Falcon_Hock";
// Community server is being set up; leave empty so the trainer hides the link
// rather than showing a dead button. Fill this in when it exists.
inline constexpr const char* kDiscordUrl = "";
inline constexpr const char* kVersion    = "1.0";

} // namespace hx
