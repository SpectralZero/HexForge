// theme.hpp — shared professional theme table for the Studio and the exported
// trainer. Both executables compile theme.cpp so the palettes can never drift.
#pragma once

#include "theme_id.hpp"
#include "imgui.h"

#include <string_view>

namespace hx {

// A curated RE-tool palette. The brand accent (#7D5CFF) is fixed and is NOT
// part of the theme. Syntax token colors drive the shared code editor (Auto Asm
// and Lua) so every theme maintains high contrast and distinct tokens.
struct Theme {
    const char* name;
    const char* slug;
    const char* description;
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
    // Code editor syntax tokens (distinct on dark backgrounds):
    ImVec4 synComment;
    ImVec4 synKeyword;    // asm mnemonics / Lua keywords
    ImVec4 synReg;        // x64 registers / umf.* APIs
    ImVec4 synNumber;     // immediates / hex literals
    ImVec4 synLabel;      // labels / strings
    ImVec4 synDirective;  // Auto Asm directives / builtins
};

// Fixed HexForge brand violet (#7D5CFF) used by every theme.
ImVec4 brand_accent();

int theme_count();
const Theme& theme_at(int index);
const Theme& theme_of(ThemeId id);
const Theme& active_theme();

// Apply only colours. Rounding/padding are intentionally left untouched so the
// window shape stays consistent across themes.
void apply_theme(ThemeId id);

} // namespace hx
