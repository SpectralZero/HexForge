// fonts.hpp — shared UI/code font loader for the Studio and exported trainer.
#pragma once

#include "imgui.h"

namespace hx {

struct UiFonts {
    ImFont* ui = nullptr;      // Inter 14 px (nullptr = ImGui built-in default)
    ImFont* code = nullptr;    // JetBrains Mono 13 px (nullptr = UI default)
};

// Resolve assets/fonts next to the running executable and add both fonts to the
// current ImGui atlas. Missing files are not fatal: the UI keeps the built-in
// font and code surfaces fall back to it.
void load_ui_fonts();

// The process-wide font handles, valid after load_ui_fonts().
const UiFonts& ui_fonts();

// Safe push/pop pair: both are no-ops when no code font was loaded, so callers
// never have to track whether the pair actually balanced.
inline void push_code_font() {
    if (ui_fonts().code) ImGui::PushFont(ui_fonts().code);
}
inline void pop_code_font() {
    if (ui_fonts().code) ImGui::PopFont();
}

} // namespace hx
