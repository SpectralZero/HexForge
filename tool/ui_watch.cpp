// ui_watch.cpp — Watch tab renderer (live update note + right-click row context menu).
#include "app_state.hpp"
#include "app_utils.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

#include <cfloat>
#include <cmath>
#include <cstdio>
#include <cstdlib>

using hx::Cheat;

void draw_watch_tab(App& app) {
    bool attached = app.target.attached();
    const char* types[] = { "int8", "int16", "int32", "int64", "float", "double" };
    static char waddr[32] = "";
    static int wtype = 2;
    ui_section_header("Live Watchlist", "Pin addresses for live monitoring and optional freezing");
    ImGui::SetNextItemWidth(200);
    ImGui::InputTextWithHint("##wa", "address (hex)", waddr, sizeof(waddr));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    ImGui::Combo("##wt", &wtype, types, 6);
    ImGui::SameLine();
    if (ui_primary_button("Add watch") && waddr[0]) {
        Cheat w;
        w.addr = (uintptr_t)strtoull(waddr, nullptr, 16);
        w.type = wtype;
        snprintf(w.label, sizeof(w.label), "watch %zu", app.watches.size() + 1);
        app.watches.push_back(w);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Update rate: live (60/s). Pin addresses to monitor or freeze; right-click row for actions.");
    ImGui::Separator();

    if (app.watches.empty()) { ImGui::TextDisabled("No watches yet."); return; }

    // ADR-063: zero-allocation 60-sample sparkline ring sampled at 10 Hz (6s window).
    constexpr size_t kSparkMaxRows = 64;
    constexpr int    kSparkLen     = 60;
    struct SparkSlot {
        uintptr_t addr = 0;
        int       type = -1;
        float     vals[kSparkLen] = {};
        int       head = 0;
        int       count = 0;
    };
    static SparkSlot s_sparks[kSparkMaxRows];
    static uint64_t  s_nextSampleMs = 0;
    const uint64_t nowMs = GetTickCount64();
    const bool doSample = (nowMs >= s_nextSampleMs);
    if (doSample) s_nextSampleMs = nowMs + 100; // 10 Hz

    int removeIdx = -1;
    if (ImGui::BeginTable("watch", 7, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                         ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
                                         ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthFixed, 140);
        ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 148);
        ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 76);
        ImGui::TableSetupColumn("Now", ImGuiTableColumnFlags_WidthFixed, 88);
        ImGui::TableSetupColumn("Graph (10 Hz)", ImGuiTableColumnFlags_WidthFixed, 122);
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
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to copy address (%s); right-click for row menu.", ab);
            const std::string nowVal = attached ? fmtValueAt(app.target, w.addr, scanTypeOf(w.type)) : "-";
            if (i < kSparkMaxRows) {
                SparkSlot& sp = s_sparks[i];
                if (sp.addr != w.addr || sp.type != w.type) {
                    sp.addr = w.addr; sp.type = w.type; sp.head = 0; sp.count = 0;
                    for (int k = 0; k < kSparkLen; ++k) sp.vals[k] = 0.0f;
                }
                if (doSample && attached && !nowVal.empty() && nowVal != "??" && nowVal != "-") {
                    char* endp = nullptr;
                    double parsed = std::strtod(nowVal.c_str(), &endp);
                    if (endp && endp != nowVal.c_str() && std::isfinite(parsed)) {
                        sp.vals[sp.head] = (float)parsed;
                        sp.head = (sp.head + 1) % kSparkLen;
                        if (sp.count < kSparkLen) ++sp.count;
                    }
                }
            }
            if (ImGui::BeginPopupContextItem("##wctx")) {
                if (ImGui::MenuItem("Copy address")) {
                    ImGui::SetClipboardText(ab);
                    app.toast("address copied");
                }
                if (ImGui::MenuItem("Copy value")) {
                    ImGui::SetClipboardText(nowVal.c_str());
                    app.toast("value copied");
                }
                if (ImGui::MenuItem("Open in Hex")) {
                    snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)w.addr);
                    app.pendingTab = "Hex";
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Remove")) removeIdx = (int)i;
                ImGui::EndPopup();
            }
            ImGui::TableSetColumnIndex(2);
            ImGui::SetNextItemWidth(-1);
            ImGui::Combo("##t", &w.type, types, 6);
            ImGui::TableSetColumnIndex(3);
            if (ImGui::Selectable(nowVal.c_str(), false, ImGuiSelectableFlags_AllowOverlap)) {
                ImGui::SetClipboardText(nowVal.c_str());
                app.toast("value copied");
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Click to copy live value (%s).", nowVal.c_str());
            ImGui::TableSetColumnIndex(4);
            if (i < kSparkMaxRows && s_sparks[i].count >= 2) {
                const SparkSlot& sp = s_sparks[i];
                const int off = (sp.count < kSparkLen) ? 0 : sp.head;
                ImGui::PlotLines("##sp", sp.vals, sp.count, off, nullptr, FLT_MAX, FLT_MAX, ImVec2(110, 22));
            } else {
                ImGui::TextDisabled("...");
            }
            ImGui::TableSetColumnIndex(5);
            ImGui::Checkbox("##f", &w.freeze);
            ImGui::SameLine();
            ImGui::SetNextItemWidth(-1);
            ImGui::InputText("##v", w.value, sizeof(w.value));
            ImGui::TableSetColumnIndex(6);
            if (ImGui::SmallButton("Set"))
                writeTyped(app, w.addr, scanTypeOf(w.type), w.value);
            ImGui::SameLine();
            if (ImGui::SmallButton("Hex")) {
                snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)w.addr);
                app.pendingTab = "Hex";
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) removeIdx = (int)i;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (removeIdx >= 0 && (size_t)removeIdx < app.watches.size()) app.watches.erase(app.watches.begin() + removeIdx);
}
