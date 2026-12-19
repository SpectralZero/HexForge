// ui_watch.cpp — Watch tab renderer (moved verbatim out of app.cpp).
#include "app_state.hpp"
#include "app_utils.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

#include <cstdio>
#include <cstdlib>

using hx::Cheat;

void draw_watch_tab(App& app) {
    bool attached = app.target.attached();
    const char* types[] = { "int8", "int16", "int32", "int64", "float", "double" };
    static char waddr[32] = "";
    static int wtype = 2;
    ImGui::SetNextItemWidth(200);
    ImGui::InputTextWithHint("##wa", "address (hex)", waddr, sizeof(waddr));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    ImGui::Combo("##wt", &wtype, types, 6);
    ImGui::SameLine();
    if (ImGui::Button("Add watch") && waddr[0]) {
        Cheat w;
        w.addr = (uintptr_t)strtoull(waddr, nullptr, 16);
        w.type = wtype;
        snprintf(w.label, sizeof(w.label), "watch %zu", app.watches.size() + 1);
        app.watches.push_back(w);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Pin addresses to see them live. Freeze locks them. Right-click a Scanner result -> Add to Watch.");
    ImGui::Separator();

    if (app.watches.empty()) { ImGui::TextDisabled("No watches yet."); return; }
    int removeIdx = -1;
    if (ImGui::BeginTable("watch", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                         ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
                                         ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 80);
        ImGui::TableSetupColumn("Now", ImGuiTableColumnFlags_WidthFixed, 90);
        ImGui::TableSetupColumn("Freeze/Value", ImGuiTableColumnFlags_WidthFixed, 130);
        ImGui::TableSetupColumn("");
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < app.watches.size(); ++i) {
            Cheat& w = app.watches[i];
            ImGui::TableNextRow();
            ImGui::PushID((int)(5000 + i));
            ImGui::TableSetColumnIndex(0);
            ImGui::SetNextItemWidth(-1);
            ImGui::InputText("##n", w.label, sizeof(w.label));
            ImGui::TableSetColumnIndex(1);
            char ab[24];
            snprintf(ab, sizeof(ab), "%016llX", (unsigned long long)w.addr);
            if (ImGui::Selectable(ab, false, ImGuiSelectableFlags_AllowOverlap)) {
                ImGui::SetClipboardText(ab);
                app.toast("address copied");
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to copy address (%s).", ab);
            ImGui::TableSetColumnIndex(2);
            ImGui::SetNextItemWidth(-1);
            ImGui::Combo("##t", &w.type, types, 6);
            ImGui::TableSetColumnIndex(3);
            const std::string nowVal = attached ? fmtValueAt(app.target, w.addr, scanTypeOf(w.type)) : "-";
            if (ImGui::Selectable(nowVal.c_str(), false, ImGuiSelectableFlags_AllowOverlap)) {
                ImGui::SetClipboardText(nowVal.c_str());
                app.toast("value copied");
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to copy live value (%s).", nowVal.c_str());
            ImGui::TableSetColumnIndex(4);
            ImGui::Checkbox("##f", &w.freeze);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1);
            ImGui::InputText("##v", w.value, sizeof(w.value));
            ImGui::TableSetColumnIndex(5);
            if (ImGui::SmallButton("Set"))
                writeTyped(app, w.addr, scanTypeOf(w.type), w.value);
            ImGui::SameLine();
            if (ImGui::SmallButton("Hex")) snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)w.addr);
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) removeIdx = (int)i;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (removeIdx >= 0 && (size_t)removeIdx < app.watches.size()) app.watches.erase(app.watches.begin() + removeIdx);
}
