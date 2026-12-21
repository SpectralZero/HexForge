// theme.cpp — curated RE-tool dark palettes shared by the Studio and trainer.
#include "theme.hpp"

#include <cstring>

namespace hx {
namespace {

ThemeId g_activeTheme = ThemeId::Obsidian;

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
        "Obsidian", "obsidian",
        "Default near-black (#0A0E14) high-contrast RE canvas with steel-white hex and electric cyan accents.",
        rgb(10, 14, 20), rgb(7, 11, 18), rgb(18, 26, 38),
        rgb(27, 39, 56), rgb(36, 52, 74), rgb(29, 43, 61),
        rgb(225, 235, 248), rgb(110, 128, 152),
        rgb(52, 211, 153), rgb(251, 191, 36), rgb(248, 113, 113), rgb(56, 189, 248),
        rgb(29, 48, 74),
        rgb(102, 120, 144), rgb(167, 139, 250), rgb(34, 211, 238),
        rgb(251, 191, 36), rgb(52, 211, 153), rgb(96, 165, 250),
    },
    {
        "Dracula", "dracula",
        "Dark violet-slate with high-contrast neon syntax; pairs with brand violet.",
        rgb(40, 42, 54), rgb(33, 34, 44), rgb(68, 71, 90),
        rgb(78, 81, 104), rgb(88, 92, 120), rgb(68, 71, 90),
        rgb(248, 248, 242), rgb(98, 114, 164),
        rgb(80, 250, 123), rgb(241, 250, 140), rgb(255, 85, 85), rgb(139, 233, 253),
        rgb(68, 71, 90),
        rgb(98, 114, 164), rgb(255, 121, 198), rgb(139, 233, 253),
        rgb(255, 184, 108), rgb(80, 250, 123), rgb(189, 147, 249),
    },
    {
        "Catppuccin Mocha", "catppuccin-mocha",
        "Deep indigo-charcoal with balanced pastel syntax tokens for long analysis sessions.",
        rgb(30, 30, 46), rgb(24, 24, 37), rgb(49, 50, 68),
        rgb(69, 71, 90), rgb(88, 91, 112), rgb(69, 71, 90),
        rgb(205, 214, 244), rgb(147, 153, 178),
        rgb(166, 227, 161), rgb(249, 226, 175), rgb(243, 139, 168), rgb(137, 180, 250),
        rgb(88, 91, 112),
        rgb(127, 132, 156), rgb(203, 166, 247), rgb(148, 226, 213),
        rgb(250, 179, 135), rgb(166, 227, 161), rgb(137, 180, 250),
    },
    {
        "One Dark Pro", "one-dark-pro",
        "Neutral dark charcoal with crisp blue, teal, green, and amber disassembly tokens.",
        rgb(33, 37, 43), rgb(26, 29, 35), rgb(52, 58, 70),
        rgb(65, 72, 87), rgb(78, 86, 104), rgb(58, 64, 78),
        rgb(198, 205, 218), rgb(104, 112, 128),
        rgb(152, 195, 121), rgb(229, 192, 123), rgb(224, 108, 117), rgb(97, 175, 239),
        rgb(62, 68, 81),
        rgb(104, 112, 128), rgb(198, 120, 221), rgb(86, 182, 194),
        rgb(209, 154, 102), rgb(152, 195, 121), rgb(97, 175, 239),
    },
    {
        "Midnight Disasm", "midnight-disasm",
        "Deep blue-black linear-view palette with cyan registers, lime symbols, and warm amber literals.",
        rgb(18, 19, 26), rgb(13, 14, 20), rgb(30, 32, 44),
        rgb(40, 43, 58), rgb(52, 56, 76), rgb(42, 46, 62),
        rgb(228, 230, 238), rgb(117, 118, 132),
        rgb(166, 226, 46), rgb(230, 219, 116), rgb(255, 92, 92), rgb(102, 217, 239),
        rgb(48, 54, 78),
        rgb(117, 118, 132), rgb(174, 129, 255), rgb(102, 217, 239),
        rgb(253, 151, 31), rgb(166, 226, 46), rgb(230, 219, 116),
    },
    {
        "Phosphor Dark", "phosphor-dark",
        "Retro CRT near-black (#0B110D) with high-contrast phosphor green, amber, and cyan tokens.",
        rgb(11, 17, 13), rgb(8, 12, 9), rgb(20, 31, 24),
        rgb(28, 44, 34), rgb(38, 58, 45), rgb(30, 48, 36),
        rgb(208, 242, 216), rgb(94, 134, 108),
        rgb(74, 246, 128), rgb(246, 201, 78), rgb(255, 102, 102), rgb(92, 228, 218),
        rgb(28, 56, 38),
        rgb(92, 130, 106), rgb(74, 246, 128), rgb(92, 228, 218),
        rgb(255, 184, 77), rgb(186, 255, 138), rgb(158, 134, 255),
    },
    {
        "Cobalt Navy", "cobalt-navy",
        "Deep maritime navy (#0B1626) with crisp sky-cyan, mint, and gold highlights for dense hex.",
        rgb(11, 22, 38), rgb(8, 16, 29), rgb(20, 36, 60),
        rgb(29, 50, 82), rgb(39, 65, 104), rgb(32, 54, 86),
        rgb(220, 234, 252), rgb(112, 138, 172),
        rgb(64, 224, 168), rgb(255, 208, 92), rgb(255, 107, 122), rgb(78, 198, 255),
        rgb(32, 62, 102),
        rgb(108, 134, 168), rgb(164, 138, 255), rgb(78, 198, 255),
        rgb(255, 198, 92), rgb(64, 224, 168), rgb(138, 188, 255),
    },
    {
        "Nord", "nord",
        "Polar-night arctic blue-grey with frost-blue opcodes, ice-cyan registers, and aurora accents.",
        rgb(36, 41, 51), rgb(29, 34, 43), rgb(52, 59, 74),
        rgb(67, 76, 94), rgb(76, 86, 106), rgb(62, 70, 88),
        rgb(236, 239, 244), rgb(122, 136, 161),
        rgb(163, 190, 140), rgb(235, 203, 139), rgb(191, 97, 106), rgb(136, 192, 208),
        rgb(67, 76, 94),
        rgb(114, 128, 152), rgb(129, 161, 193), rgb(136, 192, 208),
        rgb(180, 142, 173), rgb(163, 190, 140), rgb(235, 203, 139),
    },
    {
        "Monokai Pro", "monokai-pro",
        "Deep warm charcoal (#1E1F1C) with vivid magenta, orange, yellow, green, and cyan syntax.",
        rgb(30, 31, 28), rgb(23, 24, 21), rgb(50, 48, 52),
        rgb(64, 62, 65), rgb(78, 75, 80), rgb(62, 60, 64),
        rgb(248, 248, 242), rgb(128, 124, 126),
        rgb(169, 220, 118), rgb(255, 216, 102), rgb(255, 97, 136), rgb(120, 220, 232),
        rgb(68, 65, 72),
        rgb(122, 120, 122), rgb(255, 97, 136), rgb(120, 220, 232),
        rgb(252, 152, 103), rgb(169, 220, 118), rgb(255, 216, 102),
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

const Theme& active_theme() { return theme_of(g_activeTheme); }

void apply_theme(ThemeId id) {
    g_activeTheme = id;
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
    // Calm surface buttons by default; brand violet is reserved for primary actions
    // (ui_primary_button) and active indicators so the canvas stays uncluttered.
    c[ImGuiCol_Button] = t.surface;
    c[ImGuiCol_ButtonHovered] = t.surfaceHover;
    c[ImGuiCol_ButtonActive] = t.surfaceActive;
    c[ImGuiCol_Header] = with_alpha(t.surface, 0.85f);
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
    c[ImGuiCol_TabSelected] = t.surfaceActive;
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
    c[ImGuiCol_TableRowBgAlt] = with_alpha(t.surface, 0.28f);
    c[ImGuiCol_TextSelectedBg] = with_alpha(t.selection, 0.9f);
    c[ImGuiCol_DragDropTarget] = accent;
    c[ImGuiCol_NavCursor] = accent;
    c[ImGuiCol_NavWindowingHighlight] = accent;
    c[ImGuiCol_NavWindowingDimBg] = with_alpha(t.bg, 0.6f);
    c[ImGuiCol_ModalWindowDimBg] = with_alpha(t.bg, 0.6f);
    c[ImGuiCol_InputTextCursor] = accent;
}

} // namespace hx
