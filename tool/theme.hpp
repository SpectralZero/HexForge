// theme.hpp — shared professional theme table for the Studio and the exported
// trainer. Both executables compile theme.cpp so the palettes can never drift.
#pragma once

#include "theme_id.hpp"
#include "imgui.h"

#include <string_view>

namespace hx {

// A curated palette. The brand accent is fixed and is NOT part of the theme.
struct Theme {
    const char* name;
    const char* slug;
    ImVec4 bg;            // window background
    ImVec4 bgAlt;         // child/popup/menu background
    ImVec4 surface;       // frames, headers, inputs
    ImVec4 surfaceHover;
    ImVec4 surfaceActive;
    ImVec4 border;
    ImVec4 text;
    ImVec4 textMuted;
    ImVec4 success;
    ImVec4 warning;
    ImVec4 error;
    ImVec4 info;
    ImVec4 selection;
};

// Fixed HexForge brand violet (#7D5CFF) used by every theme.
ImVec4 brand_accent();

int theme_count();
const Theme& theme_at(int index);
const Theme& theme_of(ThemeId id);

// Apply only colours. Rounding/padding are intentionally left untouched so the
// window shape stays consistent across themes.
void apply_theme(ThemeId id);

} // namespace hx
