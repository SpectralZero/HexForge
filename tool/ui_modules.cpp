// ui_modules.cpp — Modules tab renderer (filterable, resizable, copyable modules and exports).
#include "app_state.hpp"
#include "app_utils.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

#include <cstdio>
#include <string>

void draw_modules_tab(App& app) {
    static char modSearch[128] = "";
    if (ImGui::Button("Refresh")) app.modules = app.target.modules();
    ImGui::SameLine();
    ImGui::SetNextItemWidth(200);
    ImGui::InputTextWithHint("##modf", "filter modules", modSearch, sizeof(modSearch));
    ImGui::SameLine();
    ImGui::TextDisabled("%zu modules - click one to list exports; right-click to copy", app.modules.size());

    std::string mf = lower(modSearch);
    ImGui::BeginChild("mods", ImVec2(0, 220), true);
    if (ImGui::BeginTable("mod", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                        ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("Module", ImGuiTableColumnFlags_WidthFixed, 220);
        ImGui::TableSetupColumn("Base", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 90);
        ImGui::TableSetupColumn("Path", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < app.modules.size(); ++i) {
            const auto& m = app.modules[i];
            std::string nameU = w2u(m.name);
            std::string pathU = w2u(m.path);
            if (!mf.empty() && lower(nameU).find(mf) == std::string::npos &&
                lower(pathU).find(mf) == std::string::npos)
                continue;
            ImGui::TableNextRow();
            ImGui::PushID((int)i);
            ImGui::TableSetColumnIndex(0);
            if (ImGui::Selectable(nameU.c_str(), app.modSel == m.base, ImGuiSelectableFlags_SpanAllColumns)) {
                app.modSel = m.base;
                app.modSelName = nameU;
                app.modExports = app.target.module_exports(m.base);
                app.addlog("module " + app.modSelName + ": " + std::to_string(app.modExports.size()) + " exports");
            }
            if (ImGui::BeginPopupContextItem("##modctx")) {
                if (ImGui::MenuItem("Copy base")) {
                    char ab[32];
                    snprintf(ab, sizeof(ab), "%016llX", (unsigned long long)m.base);
                    ImGui::SetClipboardText(ab);
                    app.toast("module base copied");
                }
                if (ImGui::MenuItem("Copy name")) {
                    ImGui::SetClipboardText(nameU.c_str());
                    app.toast("module name copied");
                }
                if (!pathU.empty() && ImGui::MenuItem("Copy full path")) {
                    ImGui::SetClipboardText(pathU.c_str());
                    app.toast("module path copied");
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Open base in Hex")) {
                    snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)m.base);
                    app.pendingTab = "Hex";
                }
                ImGui::EndPopup();
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%016llX", (unsigned long long)m.base);
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%llu KB", (unsigned long long)(m.size / 1024));
            ImGui::TableSetColumnIndex(3);
            ImGui::TextDisabled("%s", pathU.c_str());
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();

    if (!app.modSel) { ImGui::TextDisabled("No module selected."); return; }
    // Find selected module entry for PDB loading (ADR-040).
    const hx::ModuleEntry* selMod = nullptr;
    for (const auto& m : app.modules) if (m.base == app.modSel) { selMod = &m; break; }
    ImGui::Text("Exports of %s (%zu)", app.modSelName.c_str(), app.modExports.size());
    ImGui::SameLine();
    ImGui::SetNextItemWidth(180);
    ImGui::InputTextWithHint("##expf", "filter functions", app.modFilter, sizeof(app.modFilter));
    if (selMod) {
        const bool symBusy = app.symLoading.load();
        ImGui::SameLine();
        if (symBusy) ImGui::BeginDisabled();
        if (ImGui::SmallButton("Load PDB...")) {
            std::string chosen = pick_file(false, L"Program Database (*.pdb)\0*.pdb\0All\0*.*\0", L"pdb");
            if (!chosen.empty()) {
                if (app.symThread.joinable()) app.symThread.join();
                app.symLoading = true;
                uintptr_t base = selMod->base;
                uint32_t sz = (uint32_t)selMod->size;
                std::wstring pdbW = widen(chosen);
                std::wstring mpath = selMod->path;
                std::string mname = app.modSelName;
                app.symThread = std::thread([&app, pdbW, base, sz, mpath, mname]() {
                    std::string err;
                    bool ok = app.symbols.load_pdb(pdbW, base, sz, &err, mpath);
                    std::lock_guard<std::mutex> lk(app.symMtx);
                    app.symStatus = ok ? ("PDB loaded for " + mname + ": " + w2u(pdbW))
                                       : ("PDB load failed for " + mname + ": " + err);
                    app.symLoading = false;
                });
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Load a local .pdb file for %s (works in live and Static PE modes).", app.modSelName.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Auto-load PDB")) {
            if (app.symThread.joinable()) app.symThread.join();
            app.symLoading = true;
            uintptr_t base = selMod->base;
            uint32_t sz = (uint32_t)selMod->size;
            std::wstring mpath = selMod->path;
            std::string mname = app.modSelName;
            app.symThread = std::thread([&app, mpath, base, sz, mname]() {
                std::wstring resolved;
                std::string err;
                bool ok = app.symbols.load_module_auto(mpath, base, sz, &resolved, &err);
                std::lock_guard<std::mutex> lk(app.symMtx);
                app.symStatus = ok ? ("PDB auto-loaded for " + mname + ": " + w2u(resolved))
                                   : ("PDB auto-load failed for " + mname + ": " + err);
                app.symLoading = false;
            });
        }
        if (symBusy) ImGui::EndDisabled();
        {
            std::lock_guard<std::mutex> lk(app.symMtx);
            if (!app.symStatus.empty()) {
                ImGui::TextDisabled("%s", app.symStatus.c_str());
            }
        }
    }
    if (app.modExports.empty())
        ImGui::TextDisabled("No name exports (or headers unreadable).");
    ImGui::BeginChild("exports", ImVec2(0, 0), true);
    if (ImGui::BeginTable("exp", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                        ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable)) {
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
