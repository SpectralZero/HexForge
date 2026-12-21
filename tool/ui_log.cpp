// ui_log.cpp — Log tab renderer (filterable, copyable, Save As, and Open hexforge.log).
#include "app_state.hpp"
#include "app_utils.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

#include <windows.h>
#include <shellapi.h>

#include <string>

void draw_log_tab(App& app) {
    static bool autoscroll = true;
    ui_section_header("Action Log", "Mirrored to hexforge.log next to the executable");
    if (ui_danger_button("Clear")) app.log.clear();
    ImGui::SameLine();
    if (ImGui::Button("Copy all")) {
        std::string all;
        for (const auto& l : app.log) { all += l; all += '\n'; }
        ImGui::SetClipboardText(all.c_str());
        app.toast("log copied");
    }
    ImGui::SameLine();
    if (ImGui::Button("Save As...")) {
        std::string p = pick_file(true, L"Text Log (*.txt)\0*.txt\0Log File (*.log)\0*.log\0All\0*.*\0", L"txt");
        if (!p.empty()) {
            std::string text, error;
            for (const auto& line : app.log) { text += line; text += '\n'; }
            if (hx::save_file(widen(p), text, &error)) {
                app.addlog("log saved to " + p);
                app.toast("log saved");
            } else {
                app.addlog("log save failed: " + error);
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Open hexforge.log")) {
        std::wstring path = exe_dir() + L"hexforge.log";
        HINSTANCE r = ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if ((intptr_t)r <= 32) app.toast("hexforge.log not found yet");
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Opens %s in your default text viewer.", w2u(exe_dir() + L"hexforge.log").c_str());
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
