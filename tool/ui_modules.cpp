// ui_modules.cpp — Modules tab renderer (moved verbatim out of app.cpp).
#include "app_state.hpp"
#include "app_utils.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

#include <cstdio>
#include <string>

void draw_modules_tab(App& app) {
    if (ImGui::Button("Refresh")) app.modules = app.target.modules();
    ImGui::SameLine();
    ImGui::TextDisabled("%zu modules - click one to list its exported functions", app.modules.size());

    ImGui::BeginChild("mods", ImVec2(0, 220), true);
    if (ImGui::BeginTable("mod", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Module");
        ImGui::TableSetupColumn("Base");
        ImGui::TableSetupColumn("Size");
        ImGui::TableHeadersRow();
        for (const auto& m : app.modules) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            ImGui::PushID((int)m.base);
            if (ImGui::Selectable(w2u(m.name).c_str(), app.modSel == m.base, ImGuiSelectableFlags_SpanAllColumns)) {
                app.modSel = m.base;
                app.modSelName = w2u(m.name);
                app.modExports = app.target.module_exports(m.base);
                app.addlog("module " + app.modSelName + ": " + std::to_string(app.modExports.size()) + " exports");
            }
            ImGui::PopID();
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%016llX", (unsigned long long)m.base);
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%llu KB", (unsigned long long)(m.size / 1024));
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();

    if (!app.modSel) { ImGui::TextDisabled("No module selected."); return; }
    ImGui::Text("Exports of %s (%zu)", app.modSelName.c_str(), app.modExports.size());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(200);
    ImGui::InputTextWithHint("##expf", "filter functions", app.modFilter, sizeof(app.modFilter));
    if (app.modExports.empty())
        ImGui::TextDisabled("No name exports (or headers unreadable).");
    ImGui::BeginChild("exports", ImVec2(0, 0), true);
    if (ImGui::BeginTable("exp", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Function");
        ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 130);
        ImGui::TableHeadersRow();
        std::string f = lower(app.modFilter);
        int shown = 0;
        for (size_t i = 0; i < app.modExports.size() && shown < 2000; ++i) {
            const auto& e = app.modExports[i];
            if (!f.empty() && lower(e.name).find(f) == std::string::npos) continue;
            ++shown;
            ImGui::TableNextRow();
            ImGui::PushID((int)i);
            ImGui::TableSetColumnIndex(0);
            ImGui::TextUnformatted(e.name.c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%016llX", (unsigned long long)e.addr);
            ImGui::TableSetColumnIndex(2);
            if (ImGui::SmallButton("Disasm")) { snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)e.addr); app.pendingTab = "Disasm"; }
            ImGui::SameLine();
            if (ImGui::SmallButton("Hex")) { snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)e.addr); app.pendingTab = "Hex"; }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}
