// theme.cpp — curated professional palettes shared by the Studio and trainer.
#include "theme.hpp"

#include <cstring>

namespace hx {
namespace {

ImVec4 rgb(int r, int g, int b, float a = 1.0f) {
    return ImVec4((float)r / 255.0f, (float)g / 255.0f, (float)b / 255.0f, a);
}

ImVec4 with_alpha(ImVec4 c, float a) {
    c.w = a;
    return c;
}

ImVec4 lighten(ImVec4 c, float amount) {
    c.x = c.x + (1.0f - c.x) * amount;
    c.y = c.y + (1.0f - c.y) * amount;
    c.z = c.z + (1.0f - c.z) * amount;
    return c;
}

const Theme kThemes[] = {
    {
        "Dracula", "dracula",
        rgb(40, 42, 54), rgb(33, 34, 44), rgb(68, 71, 90),
        rgb(78, 81, 104), rgb(88, 92, 120), rgb(68, 71, 90),
        rgb(248, 248, 242), rgb(98, 114, 164),
        rgb(80, 250, 123), rgb(241, 250, 140), rgb(255, 85, 85), rgb(139, 233, 253),
        rgb(68, 71, 90),
    },
    {
        "Catppuccin Mocha", "catppuccin-mocha",
        rgb(30, 30, 46), rgb(24, 24, 37), rgb(49, 50, 68),
        rgb(69, 71, 90), rgb(88, 91, 112), rgb(69, 71, 90),
        rgb(205, 214, 244), rgb(166, 173, 200),
        rgb(166, 227, 161), rgb(249, 226, 175), rgb(243, 139, 168), rgb(137, 180, 250),
        rgb(88, 91, 112),
    },
    {
        "One Dark Pro", "one-dark-pro",
        rgb(40, 44, 52), rgb(33, 37, 43), rgb(62, 68, 81),
        rgb(75, 82, 99), rgb(84, 91, 107), rgb(62, 68, 81),
        rgb(171, 178, 191), rgb(92, 99, 112),
        rgb(152, 195, 121), rgb(229, 192, 123), rgb(224, 108, 117), rgb(97, 175, 239),
        rgb(62, 68, 81),
    },
    {
        "Tokyo Night", "tokyo-night",
        rgb(26, 27, 38), rgb(22, 22, 30), rgb(36, 40, 59),
        rgb(47, 53, 73), rgb(59, 66, 97), rgb(47, 53, 73),
        rgb(192, 202, 245), rgb(86, 95, 137),
        rgb(158, 206, 106), rgb(224, 175, 104), rgb(247, 118, 142), rgb(122, 162, 247),
        rgb(40, 52, 87),
    },
    {
        "Gruvbox Dark", "gruvbox-dark",
        rgb(40, 40, 40), rgb(29, 32, 33), rgb(60, 56, 54),
        rgb(80, 73, 69), rgb(102, 92, 84), rgb(60, 56, 54),
        rgb(235, 219, 178), rgb(146, 131, 116),
        rgb(184, 187, 38), rgb(250, 189, 47), rgb(251, 73, 52), rgb(131, 165, 152),
        rgb(80, 73, 69),
    },
};

} // namespace

ImVec4 brand_accent() { return rgb(125, 92, 255); }

int theme_count() { return (int)(sizeof(kThemes) / sizeof(kThemes[0])); }

const Theme& theme_at(int index) {
    if (index < 0 || index >= theme_count()) index = 0;
    return kThemes[index];
}

const Theme& theme_of(ThemeId id) { return theme_at((int)id); }

void apply_theme(ThemeId id) {
    const Theme& t = theme_of(id);
    ImGui::StyleColorsDark();
    ImGuiStyle& style = ImGui::GetStyle();
    ImVec4* c = style.Colors;
    const ImVec4 accent = brand_accent();

    c[ImGuiCol_Text] = t.text;
    c[ImGuiCol_TextDisabled] = t.textMuted;
    c[ImGuiCol_WindowBg] = t.bg;
    c[ImGuiCol_ChildBg] = t.bgAlt;
    c[ImGuiCol_PopupBg] = t.bgAlt;
    c[ImGuiCol_MenuBarBg] = t.bgAlt;
    c[ImGuiCol_Border] = t.border;
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = t.surface;
    c[ImGuiCol_FrameBgHovered] = t.surfaceHover;
    c[ImGuiCol_FrameBgActive] = t.surfaceActive;
    c[ImGuiCol_TitleBg] = t.bgAlt;
    c[ImGuiCol_TitleBgActive] = t.surface;
    c[ImGuiCol_TitleBgCollapsed] = t.bgAlt;
    c[ImGuiCol_ScrollbarBg] = t.bgAlt;
    c[ImGuiCol_ScrollbarGrab] = t.surfaceHover;
    c[ImGuiCol_ScrollbarGrabHovered] = t.surfaceActive;
    c[ImGuiCol_ScrollbarGrabActive] = accent;
    c[ImGuiCol_CheckMark] = accent;
    c[ImGuiCol_SliderGrab] = accent;
    c[ImGuiCol_SliderGrabActive] = lighten(accent, 0.2f);
    c[ImGuiCol_Button] = with_alpha(accent, 0.9f);
    c[ImGuiCol_ButtonHovered] = lighten(accent, 0.18f);
    c[ImGuiCol_ButtonActive] = accent;
    c[ImGuiCol_Header] = t.surface;
    c[ImGuiCol_HeaderHovered] = t.surfaceHover;
    c[ImGuiCol_HeaderActive] = t.surfaceActive;
    c[ImGuiCol_Separator] = t.border;
    c[ImGuiCol_SeparatorHovered] = accent;
    c[ImGuiCol_SeparatorActive] = accent;
    c[ImGuiCol_ResizeGrip] = with_alpha(accent, 0.35f);
    c[ImGuiCol_ResizeGripHovered] = with_alpha(accent, 0.7f);
    c[ImGuiCol_ResizeGripActive] = accent;
    c[ImGuiCol_Tab] = t.bgAlt;
    c[ImGuiCol_TabHovered] = t.surfaceHover;
    c[ImGuiCol_TabSelected] = with_alpha(accent, 0.85f);
    c[ImGuiCol_TabSelectedOverline] = accent;
    c[ImGuiCol_TabDimmed] = t.bgAlt;
    c[ImGuiCol_TabDimmedSelected] = t.surface;
    c[ImGuiCol_TabDimmedSelectedOverline] = with_alpha(accent, 0.55f);
    c[ImGuiCol_PlotLines] = t.info;
    c[ImGuiCol_PlotLinesHovered] = accent;
    c[ImGuiCol_PlotHistogram] = t.success;
    c[ImGuiCol_PlotHistogramHovered] = t.warning;
    c[ImGuiCol_TableHeaderBg] = t.surface;
    c[ImGuiCol_TableBorderStrong] = t.border;
    c[ImGuiCol_TableBorderLight] = with_alpha(t.border, 0.6f);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = with_alpha(t.surface, 0.22f);
    c[ImGuiCol_TextSelectedBg] = with_alpha(t.selection, 0.9f);
    c[ImGuiCol_DragDropTarget] = accent;
    c[ImGuiCol_NavCursor] = accent;
    c[ImGuiCol_NavWindowingHighlight] = accent;
    c[ImGuiCol_NavWindowingDimBg] = with_alpha(t.bg, 0.6f);
    c[ImGuiCol_ModalWindowDimBg] = with_alpha(t.bg, 0.6f);
    c[ImGuiCol_InputTextCursor] = accent;
}

} // namespace hx
