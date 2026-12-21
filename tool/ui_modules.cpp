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
                hx::enumerate_module_imports(app.target, m.base, m.size, app.modImports);
                app.addlog("module " + app.modSelName + ": " + std::to_string(app.modExports.size()) +
                           " exports, " + std::to_string(app.modImports.size()) + " imports");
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
    // Find selected module entry for PDB loading (ADR-040) and String XREFs (ADR-047).
    const hx::ModuleEntry* selMod = nullptr;
    for (const auto& m : app.modules) if (m.base == app.modSel) { selMod = &m; break; }

    if (selMod) {
        const bool symBusy = app.symLoading.load();
        ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "%s", app.modSelName.c_str());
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
        ImGui::SameLine();
        if (ImGui::SmallButton("Import symbols (.map/.json)...")) {
            std::string chosen = pick_file(false, L"Symbol Files (*.map;*.json)\0*.map;*.json\0All\0*.*\0", L"map");
            if (!chosen.empty()) {
                if (app.symThread.joinable()) app.symThread.join();
                app.symLoading = true;
                uintptr_t base = selMod->base;
                uint32_t sz = (uint32_t)selMod->size;
                std::wstring symW = widen(chosen);
                std::wstring modW = selMod->name;
                std::string mname = app.modSelName;
                app.symThread = std::thread([&app, symW, base, sz, modW, mname]() {
                    size_t count = 0;
                    std::string err;
                    bool ok = app.symbols.load_external_symbols(symW, base, sz, &count, &err);
                    std::lock_guard<std::mutex> lk(app.symMtx);
                    app.symStatus = ok ? ("imported " + std::to_string(count) + " external symbols for " + mname)
                                       : ("symbol import failed for " + mname + ": " + err);
                    if (ok) {
                        app.symPendingXrefBase = base;
                        app.symPendingXrefMod = modW;
                    }
                    app.symLoading = false;
                });
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Import MSVC .map, Ghidra/IDA JSON, or Il2CppDumper script.json symbols into SymbolStore and XrefIndex (ADR-050).");
        if (symBusy) ImGui::EndDisabled();
        {
            std::lock_guard<std::mutex> lk(app.symMtx);
            if (!app.symLoading.load() && app.symPendingXrefBase != 0 && !app.symPendingXrefMod.empty()) {
                const uintptr_t xbase = app.symPendingXrefBase;
                const std::wstring xmod = app.symPendingXrefMod;
                app.symPendingXrefBase = 0;
                app.symPendingXrefMod.clear();
                auto extSyms = app.symbols.external_symbols_for(xbase);
                size_t mirrored = 0;
                for (const auto& s : extSyms) {
                    if (mirrored >= 4096) break;
                    if (!app.xrefs.find(xmod, s.rva, hx::XrefKind::Label)) {
                        if (app.xrefs.set(xmod, s.rva, hx::XrefKind::Label, s.name) == hx::XrefRefusal::None)
                            ++mirrored;
                    }
                }
            }
            if (!app.symStatus.empty()) {
                ImGui::SameLine();
                ImGui::TextDisabled("%s", app.symStatus.c_str());
            }
        }
    }

    if (ImGui::BeginTabBar("##mod_subtabs")) {
        char expTitle[64];
        snprintf(expTitle, sizeof(expTitle), "Exports (%zu)###mod_exports", app.modExports.size());
        if (ImGui::BeginTabItem(expTitle)) {
            ImGui::SetNextItemWidth(200);
            ImGui::InputTextWithHint("##expf", "filter exports", app.modFilter, sizeof(app.modFilter));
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
            ImGui::EndTabItem();
        }

        // ── PE Import Table (IAT) + FF 15 Callers (ADR-048 / ADR-049) ───────
        char impTitle[64];
        snprintf(impTitle, sizeof(impTitle), "Imports (%zu)###mod_imports", app.modImports.size());
        if (ImGui::BeginTabItem(impTitle)) {
            ImGui::SetNextItemWidth(220);
            ImGui::InputTextWithHint("##impf", "filter DLL or function...", app.modImportFilter, sizeof(app.modImportFilter));
            ImGui::SameLine();
            ImGui::TextDisabled("IMAGE_DIRECTORY_ENTRY_IMPORT - right-click or click Callers to resolve FF 15 IAT callers");

            std::vector<hx::StringXref> impCallersSnap;
            uintptr_t impSlotSnap = 0;
            std::string impNameSnap;
            {
                std::lock_guard<std::mutex> lk(app.modStringMtx);
                impCallersSnap = app.modImportCallers;
                impSlotSnap = app.modImportCallerSlot;
                impNameSnap = app.modImportCallerName;
            }
            const float callerPaneH = impSlotSnap ? 165.0f : 0.0f;
            ImGui::BeginChild("mod_imports_list", ImVec2(0, callerPaneH ? -(callerPaneH + 8.0f) : 0.0f), true);
            if (app.modImports.empty()) {
                ui_empty_state("No imports found",
                               "This module has an empty import directory (or its PE headers are unreadable).");
            } else if (ImGui::BeginTable("mimp", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                                        ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable)) {
                ImGui::TableSetupColumn("DLL", ImGuiTableColumnFlags_WidthFixed, 170);
                ImGui::TableSetupColumn("Function", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("IAT Slot", ImGuiTableColumnFlags_WidthFixed, 145);
                ImGui::TableSetupColumn("Resolved", ImGuiTableColumnFlags_WidthFixed, 145);
                ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 185);
                ImGui::TableHeadersRow();
                std::string imf = lower(app.modImportFilter);
                int shown = 0;
                for (size_t i = 0; i < app.modImports.size() && shown < 2000; ++i) {
                    const auto& imp = app.modImports[i];
                    if (!imf.empty() && lower(imp.dll).find(imf) == std::string::npos &&
                        lower(imp.function).find(imf) == std::string::npos)
                        continue;
                    ++shown;
                    auto trigger_import_callers = [&]() {
                        if (app.modStringBusy.load() || !selMod) return;
                        if (app.modStringThread.joinable()) app.modStringThread.join();
                        app.modStringCancel = false;
                        app.modStringBusy = true;
                        uintptr_t base = selMod->base;
                        size_t sz = selMod->size;
                        uintptr_t slot = imp.iatSlotAddr;
                        std::string fullName = imp.dll + "!" + imp.function;
                        std::vector<hx::FunctionEntry> cachedFuncs =
                            (app.disasmFuncsModBase == base) ? app.disasmFuncs : std::vector<hx::FunctionEntry>{};
                        app.modStringThread = std::thread([&app, base, sz, slot, fullName, cachedFuncs = std::move(cachedFuncs)]() {
                            auto refs = hx::find_indirect_callers(app.target, base, sz, slot,
                                                                  cachedFuncs.empty() ? nullptr : &cachedFuncs,
                                                                  128, &app.modStringCancel);
                            std::lock_guard<std::mutex> lk(app.modStringMtx);
                            app.modImportCallerSlot = slot;
                            app.modImportCallerName = fullName;
                            app.modImportCallers = std::move(refs);
                            app.modStringBusy = false;
                        });
                    };
                    ImGui::TableNextRow();
                    ImGui::PushID((int)i);
                    ImGui::TableSetColumnIndex(0);
                    ImGui::TextDisabled("%s", imp.dll.c_str());
                    ImGui::TableSetColumnIndex(1);
                    ImGui::Selectable(imp.function.c_str(), imp.iatSlotAddr == impSlotSnap,
                                      ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap);
                    if (ImGui::BeginPopupContextItem("##impctx")) {
                        if (ImGui::MenuItem("Show callers of this import")) trigger_import_callers();
                        ImGui::Separator();
                        if (ImGui::MenuItem("Copy DLL!Function")) {
                            ImGui::SetClipboardText((imp.dll + "!" + imp.function).c_str());
                            app.toast("import name copied");
                        }
                        if (ImGui::MenuItem("Copy IAT slot address")) {
                            char ab[32];
                            snprintf(ab, sizeof(ab), "%016llX", (unsigned long long)imp.iatSlotAddr);
                            ImGui::SetClipboardText(ab);
                            app.toast("IAT slot copied");
                        }
                        if (imp.resolvedAddr && ImGui::MenuItem("Disasm resolved target")) {
                            snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)imp.resolvedAddr);
                            app.pendingTab = "Disasm";
                        }
                        if (ImGui::MenuItem("Open IAT slot in Hex")) {
                            snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)imp.iatSlotAddr);
                            app.pendingTab = "Hex";
                        }
                        ImGui::EndPopup();
                    }
                    ImGui::TableSetColumnIndex(2);
                    ImGui::Text("%016llX", (unsigned long long)imp.iatSlotAddr);
                    ImGui::TableSetColumnIndex(3);
                    if (imp.resolvedAddr)
                        ImGui::Text("%016llX", (unsigned long long)imp.resolvedAddr);
                    else
                        ImGui::TextDisabled("(static)");
                    ImGui::TableSetColumnIndex(4);
                    if (ImGui::SmallButton("Callers")) trigger_import_callers();
                    ImGui::SameLine();
                    if (imp.resolvedAddr) {
                        if (ImGui::SmallButton("Disasm")) {
                            snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)imp.resolvedAddr);
                            app.pendingTab = "Disasm";
                        }
                        ImGui::SameLine();
                    }
                    if (ImGui::SmallButton("Hex")) {
                        snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)imp.iatSlotAddr);
                        app.pendingTab = "Hex";
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            ImGui::EndChild();

            if (impSlotSnap) {
                ImGui::BeginChild("mod_import_callers", ImVec2(0, 0), true);
                ImGui::TextColored(ImVec4(0.21f, 0.88f, 0.82f, 1.0f),
                                   "FF 15 / FF 25 Callers of %s (IAT 0x%llX): %zu",
                                   impNameSnap.c_str(), (unsigned long long)impSlotSnap, impCallersSnap.size());
                if (impCallersSnap.empty()) {
                    ImGui::TextDisabled("No direct FF 15 / FF 25 IAT callers found in this module.");
                } else if (ImGui::BeginTable("micalls", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                                               ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable)) {
                    ImGui::TableSetupColumn("Call Site", ImGuiTableColumnFlags_WidthFixed, 145);
                    ImGui::TableSetupColumn("Function / Symbol", ImGuiTableColumnFlags_WidthFixed, 220);
                    ImGui::TableSetupColumn("Instruction", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 72);
                    ImGui::TableHeadersRow();
                    for (size_t ci = 0; ci < impCallersSnap.size(); ++ci) {
                        const auto& r = impCallersSnap[ci];
                        ImGui::TableNextRow();
                        ImGui::PushID((int)ci);
                        ImGui::TableSetColumnIndex(0);
                        ImGui::Text("%016llX", (unsigned long long)r.site);
                        ImGui::TableSetColumnIndex(1);
                        std::string sym = app.symbols.format(r.site);
                        if (sym.empty() && r.funcBegin) sym = app.symbols.format(r.funcBegin);
                        if (sym.empty() && selMod && r.site >= selMod->base) {
                            char fb[96];
                            snprintf(fb, sizeof(fb), "%s+0x%llX", app.modSelName.c_str(),
                                     (unsigned long long)(r.site - selMod->base));
                            sym = fb;
                        }
                        ImGui::TextUnformatted(sym.c_str());
                        ImGui::TableSetColumnIndex(2);
                        ImGui::TextDisabled("%s", r.disasm.c_str());
                        ImGui::TableSetColumnIndex(3);
                        if (ImGui::SmallButton("Disasm")) {
                            snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)r.site);
                            app.pendingTab = "Disasm";
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                ImGui::EndChild();
            }
            ImGui::EndTabItem();
        }

        // ── Strings + String XREFs (ADR-047) ────────────────────────────────
        size_t strCount = 0;
        {
            std::lock_guard<std::mutex> lk(app.modStringMtx);
            if (app.modStringsBase == app.modSel) strCount = app.modStrings.size();
        }
        char strTitle[64];
        snprintf(strTitle, sizeof(strTitle), "Strings (%zu)###mod_strings", strCount);
        if (ImGui::BeginTabItem(strTitle)) {
            const bool strBusy = app.modStringBusy.load();
            ImGui::SetNextItemWidth(90);
            ImGui::InputInt("min len", &app.modStringMinLen);
            if (app.modStringMinLen < 3) app.modStringMinLen = 3;
            if (app.modStringMinLen > 64) app.modStringMinLen = 64;
            ImGui::SameLine();
            if (strBusy || !selMod) ImGui::BeginDisabled();
            if (ui_primary_button("Scan strings")) {
                if (app.modStringThread.joinable()) app.modStringThread.join();
                app.modStringCancel = false;
                app.modStringBusy = true;
                uintptr_t base = selMod->base;
                size_t sz = selMod->size;
                int minL = app.modStringMinLen;
                std::string mname = app.modSelName;
                app.modStringThread = std::thread([&app, base, sz, minL, mname]() {
                    std::vector<hx::ModuleStringEntry> found;
                    std::string err;
                    bool ok = hx::enumerate_module_strings(app.target, base, sz, found, (size_t)minL,
                                                           hx::kMaxModuleStrings, &err, &app.modStringCancel);
                    std::lock_guard<std::mutex> lk(app.modStringMtx);
                    app.modStringsBase = base;
                    app.modStrings = std::move(found);
                    app.modStringRefs.clear();
                    app.modStringRefAddr = 0;
                    app.modStringRefText.clear();
                    app.modStringStatus = ok
                        ? ("scanned " + std::to_string(app.modStrings.size()) + " strings in " + mname)
                        : ("string scan failed: " + err);
                    app.modStringBusy = false;
                });
            }
            if (strBusy || !selMod) ImGui::EndDisabled();
            if (strBusy) {
                ImGui::SameLine();
                if (ui_danger_button("Cancel")) app.modStringCancel = true;
            }
            ImGui::SameLine();
            ImGui::SetNextItemWidth(220);
            ImGui::InputTextWithHint("##strf", "filter strings...", app.modStringFilter, sizeof(app.modStringFilter));
            {
                std::lock_guard<std::mutex> lk(app.modStringMtx);
                if (!app.modStringStatus.empty()) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("%s", app.modStringStatus.c_str());
                }
            }

            std::vector<hx::ModuleStringEntry> stringsSnap;
            std::vector<hx::StringXref> refsSnap;
            uintptr_t refAddrSnap = 0;
            std::string refTextSnap;
            {
                std::lock_guard<std::mutex> lk(app.modStringMtx);
                if (app.modStringsBase == app.modSel) {
                    stringsSnap = app.modStrings;
                    refsSnap = app.modStringRefs;
                    refAddrSnap = app.modStringRefAddr;
                    refTextSnap = app.modStringRefText;
                }
            }

            const float refPaneH = refAddrSnap ? 165.0f : 0.0f;
            ImGui::BeginChild("mod_strings_list", ImVec2(0, refPaneH ? -(refPaneH + 8.0f) : 0.0f), true);
            if (stringsSnap.empty()) {
                ui_empty_state("No strings scanned yet",
                               "Click 'Scan strings' to enumerate UTF-8 and UTF-16LE strings in readable data sections. "
                               "Right-click any string -> Show references to find the code referencing it.");
            } else if (ImGui::BeginTable("mstrs", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                                         ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable)) {
                ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 145);
                ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed, 68);
                ImGui::TableSetupColumn("String", ImGuiTableColumnFlags_WidthStretch);
                ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 100);
                ImGui::TableHeadersRow();
                std::string sf = lower(app.modStringFilter);
                int shown = 0;
                for (size_t i = 0; i < stringsSnap.size() && shown < 2000; ++i) {
                    const auto& s = stringsSnap[i];
                    if (!sf.empty() && lower(s.text).find(sf) == std::string::npos) continue;
                    ++shown;
                    ImGui::TableNextRow();
                    ImGui::PushID((int)i);
                    ImGui::TableSetColumnIndex(0);
                    ImGui::Text("%016llX", (unsigned long long)s.addr);
                    ImGui::TableSetColumnIndex(1);
                    ImGui::TextDisabled("%s", s.isUtf16 ? "UTF-16" : "ASCII");
                    ImGui::TableSetColumnIndex(2);
                    const bool isRefSel = (s.addr == refAddrSnap);
                    if (ImGui::Selectable(s.text.c_str(), isRefSel,
                                          ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap)) {
                        // Selecting a row highlights it; right-click or Refs button triggers XREF scan.
                    }
                    auto trigger_string_xref = [&]() {
                        if (app.modStringBusy.load() || !selMod) return;
                        if (app.modStringThread.joinable()) app.modStringThread.join();
                        app.modStringCancel = false;
                        app.modStringBusy = true;
                        uintptr_t base = selMod->base;
                        size_t sz = selMod->size;
                        uintptr_t saddr = s.addr;
                        std::string stext = s.text;
                        std::vector<hx::FunctionEntry> cachedFuncs =
                            (app.disasmFuncsModBase == base) ? app.disasmFuncs : std::vector<hx::FunctionEntry>{};
                        app.modStringThread = std::thread([&app, base, sz, saddr, stext, cachedFuncs = std::move(cachedFuncs)]() {
                            auto refs = hx::find_string_xrefs(app.target, base, sz, saddr,
                                                              cachedFuncs.empty() ? nullptr : &cachedFuncs,
                                                              128, &app.modStringCancel);
                            std::lock_guard<std::mutex> lk(app.modStringMtx);
                            app.modStringRefAddr = saddr;
                            app.modStringRefText = stext;
                            app.modStringRefs = std::move(refs);
                            app.modStringStatus = "found " + std::to_string(app.modStringRefs.size()) +
                                                  " code reference(s) to string";
                            app.modStringBusy = false;
                        });
                    };
                    if (ImGui::BeginPopupContextItem("##strctx")) {
                        if (ImGui::MenuItem("Show references")) trigger_string_xref();
                        if (ImGui::MenuItem("Open in Hex")) {
                            snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)s.addr);
                            app.pendingTab = "Hex";
                        }
                        if (ImGui::MenuItem("Copy string")) {
                            ImGui::SetClipboardText(s.text.c_str());
                            app.toast("string copied");
                        }
                        if (ImGui::MenuItem("Copy address")) {
                            char ab[32];
                            snprintf(ab, sizeof(ab), "%016llX", (unsigned long long)s.addr);
                            ImGui::SetClipboardText(ab);
                            app.toast("address copied");
                        }
                        ImGui::EndPopup();
                    }
                    ImGui::TableSetColumnIndex(3);
                    if (ImGui::SmallButton("Refs")) trigger_string_xref();
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Hex")) {
                        snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)s.addr);
                        app.pendingTab = "Hex";
                    }
                    ImGui::PopID();
                }
                ImGui::EndTable();
            }
            ImGui::EndChild();

            if (refAddrSnap) {
                ImGui::BeginChild("mod_string_refs", ImVec2(0, 0), true);
                ImGui::TextColored(ImVec4(0.21f, 0.88f, 0.82f, 1.0f),
                                   "References to \"%s\" (0x%llX): %zu",
                                   refTextSnap.c_str(), (unsigned long long)refAddrSnap, refsSnap.size());
                if (refsSnap.empty()) {
                    ImGui::TextDisabled("No direct RIP-relative code references found in this module.");
                } else if (ImGui::BeginTable("msrefs", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                                              ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable)) {
                    ImGui::TableSetupColumn("Code Site", ImGuiTableColumnFlags_WidthFixed, 145);
                    ImGui::TableSetupColumn("Function / Symbol", ImGuiTableColumnFlags_WidthFixed, 220);
                    ImGui::TableSetupColumn("Instruction", ImGuiTableColumnFlags_WidthStretch);
                    ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed, 72);
                    ImGui::TableHeadersRow();
                    for (size_t ri = 0; ri < refsSnap.size(); ++ri) {
                        const auto& r = refsSnap[ri];
                        ImGui::TableNextRow();
                        ImGui::PushID((int)ri);
                        ImGui::TableSetColumnIndex(0);
                        ImGui::Text("%016llX", (unsigned long long)r.site);
                        ImGui::TableSetColumnIndex(1);
                        std::string sym = app.symbols.format(r.site);
                        if (sym.empty() && r.funcBegin) sym = app.symbols.format(r.funcBegin);
                        if (sym.empty() && selMod && r.site >= selMod->base) {
                            char fb[96];
                            snprintf(fb, sizeof(fb), "%s+0x%llX", app.modSelName.c_str(),
                                     (unsigned long long)(r.site - selMod->base));
                            sym = fb;
                        }
                        ImGui::TextUnformatted(sym.c_str());
                        ImGui::TableSetColumnIndex(2);
                        ImGui::TextDisabled("%s", r.disasm.c_str());
                        ImGui::TableSetColumnIndex(3);
                        if (ImGui::SmallButton("Disasm")) {
                            snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)r.site);
                            app.pendingTab = "Disasm";
                        }
                        ImGui::PopID();
                    }
                    ImGui::EndTable();
                }
                ImGui::EndChild();
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
}
