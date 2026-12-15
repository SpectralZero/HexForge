// theme_id.hpp — theme identity and slug helpers with no ImGui dependency, so
// the trainer document format can carry a palette without linking the GUI.
#pragma once

#include <string_view>

namespace hx {

enum class ThemeId {
    Dracula = 0,
    CatppuccinMocha,
    OneDarkPro,
    TokyoNight,
    GruvboxDark,
};

inline const char* theme_slug(ThemeId id) {
    switch (id) {
        case ThemeId::CatppuccinMocha: return "catppuccin-mocha";
        case ThemeId::OneDarkPro:      return "one-dark-pro";
        case ThemeId::TokyoNight:      return "tokyo-night";
        case ThemeId::GruvboxDark:     return "gruvbox-dark";
        case ThemeId::Dracula:
        default:                       return "dracula";
    }
}

inline ThemeId theme_from_slug(std::string_view slug) {
    auto ieq = [](std::string_view a, std::string_view b) {
        if (a.size() != b.size()) return false;
        for (size_t i = 0; i < a.size(); ++i) {
            char x = a[i], y = b[i];
            if (x >= 'A' && x <= 'Z') x = (char)(x - 'A' + 'a');
            if (y >= 'A' && y <= 'Z') y = (char)(y - 'A' + 'a');
            if (x != y) return false;
        }
        return true;
    };
    if (ieq(slug, "catppuccin-mocha")) return ThemeId::CatppuccinMocha;
    if (ieq(slug, "one-dark-pro")) return ThemeId::OneDarkPro;
    if (ieq(slug, "tokyo-night")) return ThemeId::TokyoNight;
    if (ieq(slug, "gruvbox-dark")) return ThemeId::GruvboxDark;
    if (ieq(slug, "dracula")) return ThemeId::Dracula;
    return ThemeId::Dracula;
}

} // namespace hx
