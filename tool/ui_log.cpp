// ui_log.cpp — Log tab renderer (moved verbatim out of app.cpp).
#include "app_state.hpp"
#include "app_utils.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

#include <string>

void draw_log_tab(App& app) {
    static bool autoscroll = true;
    if (ImGui::Button("Clear")) app.log.clear();
    ImGui::SameLine();
    if (ImGui::Button("Copy all")) {
        std::string all;
        for (const auto& l : app.log) { all += l; all += '\n'; }
        ImGui::SetClipboardText(all.c_str());
    }
    ImGui::SameLine();
    if (ImGui::Button("Save to file")) {
        std::wstring path = exe_dir() + L"hexforge-log.txt";
        std::string text, error;
        for (const auto& line : app.log) { text += line; text += '\n'; }
        if (hx::save_file(path, text, &error)) app.addlog("log saved to hexforge-log.txt");
        else app.addlog("log save failed: " + error);
    }
    ImGui::SameLine();
    ImGui::Checkbox("autoscroll", &autoscroll);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##logf", "filter text", app.logFilter, sizeof(app.logFilter));
    ImGui::TextDisabled("Full timestamped log is also written to hexforge.log next to the exe. Red = error, yellow = warning.");

    ImGui::BeginChild("logc", ImVec2(0, 0), true);
    std::string f = lower(app.logFilter);
    const ImVec4 white(0.85f, 0.86f, 0.9f, 1.0f);
    const ImVec4 red(1.0f, 0.4f, 0.4f, 1.0f);
    const ImVec4 yellow(1.0f, 0.82f, 0.33f, 1.0f);
    for (const auto& l : app.log) {
        std::string low = lower(l);
        if (!f.empty() && low.find(f) == std::string::npos) continue;
        ImVec4 col = white;
        if (low.find("fail") != std::string::npos || low.find("error") != std::string::npos ||
            low.find("crash") != std::string::npos)
            col = red;
        else if (low.find("warn") != std::string::npos)
            col = yellow;
        ImGui::TextColored(col, "%s", l.c_str());
    }
    if (autoscroll) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
}
