// ui_wizard.cpp — Trainer Wizard tab (moved verbatim out of app.cpp).
#include "app_state.hpp"
#include "app_utils.hpp"
#include "app_worker.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

#include <cstdio>
#include <string>

void draw_wizard_tab(App& app) {
    bool attached = app.target.attached();
    bool scanning = app.scanning.load();
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "Trainer Wizard");
    ImGui::TextDisabled("A guided way to find a value and turn it into a cheat - no need to understand the Scanner tab.");
    ImGui::Separator();
    if (!attached) {
        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1), "Attach to a target first using the left panel (pick it, click Attach).");
        return;
    }

    const char* types[] = { "int8", "int16", "int32", "int64", "float", "double" };

    // Step 1 — choose what to modify.
    ImGui::Text("Step 1  -  What do you want to change?");
    struct Kind { const char* btn; const char* label; int type; };
    static const Kind kinds[] = {
        { "Health", "Health", 4 }, { "Money", "Money", 2 }, { "Ammo", "Ammo", 2 },
        { "Speed", "Speed", 4 },   { "Other", "Value", 2 },
    };
    for (int i = 0; i < 5; ++i) {
        if (i) ImGui::SameLine();
        if (ImGui::Button(kinds[i].btn, ImVec2(84, 0))) {
            snprintf(app.wizName, sizeof(app.wizName), "%s", kinds[i].label);
            app.wizType = kinds[i].type;
            app.wizStep = 1;
            app.target.clear_scan();
            app.scanStatus = "cleared";
            app.hasScanned = false;
            app.wizValue[0] = 0;
        }
    }
    ImGui::SetNextItemWidth(160);
    ImGui::InputText("name", app.wizName, sizeof(app.wizName));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    ImGui::Combo("type", &app.wizType, types, 6);
    ImGui::TextDisabled("Tip: Health/Speed are usually float; Ammo/Money usually int32.");

    // Step 2 — find the starting value.
    if (app.wizStep >= 1) {
        ImGui::Separator();
        ImGui::Text("Step 2  -  Find the starting value");
        ImGui::TextWrapped("Look at your %s in the target. Type that number below and click 'Find it'. "
                           "If it has no visible number, click \"I don't know\".", app.wizName);
        ImGui::SetNextItemWidth(160);
        ImGui::InputText("current value", app.wizValue, sizeof(app.wizValue));
        if (scanning) ImGui::BeginDisabled();
        if (ImGui::Button("Find it", ImVec2(110, 0))) {
            if (start_first_scan(app, false, app.wizType, app.wizValue)) {
                app.wizStep = 2;
                app.addlog(std::string("wizard: find ") + app.wizName + " = " + app.wizValue);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("I don't know", ImVec2(120, 0))) {
            if (start_first_scan(app, true, app.wizType)) {
                app.wizStep = 2;
                app.addlog(std::string("wizard: find ") + app.wizName + " (unknown start)");
            }
        }
        if (scanning) ImGui::EndDisabled();
    }

    // Step 3 — narrow down.
    if (app.wizStep >= 2) {
        ImGui::Separator();
        ImGui::Text("Step 3  -  Narrow it down");
        ImGui::TextWrapped("Change your %s in the target (take damage, spend money, fire a shot), then tell me what happened. "
                           "Repeat until only a few addresses remain.", app.wizName);
        if (scanning) ImGui::BeginDisabled();
        if (ImGui::Button("It went DOWN")) start_next_scan(app, 4);
        ImGui::SameLine();
        if (ImGui::Button("It went UP")) start_next_scan(app, 3);
        ImGui::SameLine();
        if (ImGui::Button("It CHANGED")) start_next_scan(app, 1);
        ImGui::SameLine();
        if (ImGui::Button("Still the SAME")) start_next_scan(app, 2);
        ImGui::SetNextItemWidth(140);
        ImGui::InputText("exact now", app.wizValue, sizeof(app.wizValue));
        ImGui::SameLine();
        if (ImGui::Button("It's this now")) {
            start_next_scan(app, 0, app.wizValue);
        }
        if (scanning) ImGui::EndDisabled();
    }

    // Progress / status.
    ImGui::Separator();
    if (scanning) {
        ImGui::Text("Scanning...");
        ImGui::ProgressBar(app.scanProgress.load(), ImVec2(-1, 0));
        if (ImGui::Button("Cancel")) app.scanCancel = true;
        return;
    }
    size_t count = app.target.result_count();
    ImGui::Text("Matches: %s", app.scanStatus.c_str());

    // Step 4 — pick the address and make the cheat.
    if (app.wizStep >= 2) {
        if (count == 0) {
            ImGui::TextDisabled("No matches. Start over above (pick a type, maybe float vs int32).");
        } else if (count > 40) {
            ImGui::TextDisabled("%zu matches - change the value in the target again and press a button above to narrow.", count);
        } else {
            ImGui::Separator();
            ImGui::Text("Step 4  -  Pick the right address and make the cheat");
            ImGui::BeginChild("wizres", ImVec2(0, 0), true);
            if (ImGui::BeginTable("wr", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
                ImGui::TableSetupColumn("Address");
                ImGui::TableSetupColumn("Value");
                ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 110);
                ImGui::TableHeadersRow();
                auto res = app.target.results_snapshot(60);
                for (size_t i = 0; i < res.size(); ++i) {
                    ImGui::TableNextRow();
                    ImGui::PushID((int)i);
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("%016llX", (unsigned long long)res[i]);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextUnformatted(fmtValueAt(app.target, res[i], scanTypeOf(app.wizType)).c_str());
                    ImGui::TableSetColumnIndex(2);
                    if (ImGui::SmallButton("Make cheat")) {
                        add_cheat_from(app, res[i], app.wizType);
                        snprintf(app.cheats.back().label, sizeof(app.cheats.back().label), "%s", app.wizName);
                        app.gotoTrainer = true;
                        app.exportStatus = std::string("added '") + app.wizName + "' - set Freeze or a hotkey in the Trainer tab";
                        app.addlog(std::string("wizard: added cheat '") + app.wizName + "'");
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            ImGui::EndChild();
        }
    }
}
