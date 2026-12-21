// ui_disasm.cpp — Disasm tab (moved verbatim out of app.cpp).
#include "app_patch.hpp"
#include "app_state.hpp"
#include "app_utils.hpp"
#include "fonts.hpp"
#include "ui_tabs.hpp"

#include "imgui.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <string_view>
#include <vector>
void draw_disasm_tab(App& app) {
    bool attached = app.target.attached();
    if (attached && app.xrefAutoLoad && !app.xrefLoaded) {
        app.xrefAutoLoad = false;
        xref_load(app);
    }
    ui_section_header("Disassembler", "Zydis x64/x86 linear view, PDB symbols, and .pdata call graph");
    ImGui::SetNextItemWidth(220);
    const bool addrEnter = ImGui::InputTextWithHint("##daddr", "address | module+offset", app.disasmAddr,
                                                    sizeof(app.disasmAddr),
                                                    ImGuiInputTextFlags_EnterReturnsTrue);
    bool addrActive = ImGui::IsItemActive();
    ImGui::SameLine();
    if (!attached) ImGui::BeginDisabled();
    // Resolve module+offset (and 0x/bare hex) the same way the Quick Hook does, so
    // "re3.exe+CD41E1" lands here instead of clearing to 0.
    auto go_disasm = [&](const char* text) {
        std::string perr;
        uintptr_t a = resolve_addr_input(app, text, &perr);
        if (!a) { if (!perr.empty()) app.addlog("disasm: " + perr + ": " + std::string(text)); return; }
        disassemble_at(app, a);
    };
    if (ui_primary_button("Disassemble") || addrEnter) {
        app.disasmForward.clear();
        go_disasm(app.disasmAddr);
    }
    if (!attached) ui_disabled_tooltip("Attach to a process or open a static PE first.");
    ImGui::SameLine();
    bool canBack = !app.disasmHistory.empty();
    if (!canBack) ImGui::BeginDisabled();
    if (ImGui::Button("< Back")) {
        char cur[24];
        snprintf(cur, sizeof(cur), "%llX", (unsigned long long)app.disasmLast);
        if (app.disasmLast) app.disasmForward.push_back(cur);
        std::string a = app.disasmHistory.back();
        app.disasmHistory.pop_back();
        disassemble_at(app, (uintptr_t)strtoull(a.c_str(), nullptr, 16));
    }
    if (!canBack) ImGui::EndDisabled();
    ImGui::SameLine();
    bool canFwd = !app.disasmForward.empty();
    if (!canFwd) ImGui::BeginDisabled();
    if (ImGui::Button("Fwd >")) {
        char cur[24];
        snprintf(cur, sizeof(cur), "%llX", (unsigned long long)app.disasmLast);
        if (app.disasmLast) app.disasmHistory.push_back(cur);
        std::string a = app.disasmForward.back();
        app.disasmForward.pop_back();
        disassemble_at(app, (uintptr_t)strtoull(a.c_str(), nullptr, 16));
    }
    if (!canFwd) ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::Checkbox("Compact", &app.disasmCompact);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Compact row spacing in the disassembly listing.");
    ImGui::SameLine();
    if (app.disasmLines.empty()) ImGui::BeginDisabled();
    if (ImGui::Button("Export .asm...")) {
        std::string p = pick_file(true, L"Disassembly (*.asm;*.txt)\0*.asm;*.txt\0All files\0*.*\0", L"asm", L"disasm.asm");
        if (!p.empty()) {
            std::string out;
            for (const auto& l : app.disasmLines) { out += l; out += "\n"; }
            std::string err;
            if (hx::save_file(widen(p), out, &err)) app.toast("disassembly exported");
            else app.addlog("disasm export failed: " + err);
        }
    }
    if (app.disasmLines.empty()) ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button("Export .map...")) {
        std::string p = pick_file(true, L"Symbol Map (*.map;*.txt)\0*.map;*.txt\0All files\0*.*\0", L"map", L"symbols.map");
        if (!p.empty()) {
            std::string out = "  Address         Publics by Value\n\n";
            for (const auto& m : app.modules) {
                for (const auto& e : app.xrefs.entries_for(m.name)) {
                    char line[640];
                    snprintf(line, sizeof(line), " 0001:%08X       %s  ; %s\n",
                             e.rva, e.text.c_str(), w2u(m.name).c_str());
                    out += line;
                }
            }
            std::string err;
            if (hx::save_file(widen(p), out, &err)) app.toast("symbol map exported");
            else app.addlog("map export failed: " + err);
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Export saved module+RVA labels/notes in standard .map format.");
    ImGui::SameLine();
    if (ImGui::Button("Functions (.pdata)")) {
        const hx::ModuleEntry* m = nullptr;
        uint32_t rvaTmp = 0;
        if (app.disasmLast) m = module_of(app, app.disasmLast, rvaTmp);
        if (!m && !app.modules.empty()) m = &app.modules[0];
        if (m) {
            if (app.disasmFuncsModBase != m->base || app.disasmFuncs.empty()) {
                std::string ferr;
                if (hx::enumerate_pdata_functions(app.target, m->base, m->size, app.disasmFuncs, &ferr)) {
                    app.disasmFuncsModBase = m->base;
                } else {
                    app.addlog("functions (.pdata): " + ferr);
                    app.toast(ferr);
                }
            }
            if (!app.disasmFuncs.empty()) app.disasmFuncsOpen = true;
        }
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Browse x64 .pdata RUNTIME_FUNCTION boundaries for the current module (ADR-041).");
    if (!attached) ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("click a jump/call target to follow; right-click to NOP / copy");

    // ── annotations for the current address (module + RVA, survives ASLR) ──
    if (attached) {
        const uintptr_t here = resolve_addr_input(app, app.disasmAddr, nullptr);
        uint32_t rva = 0;
        const hx::ModuleEntry* mod = here ? module_of(app, here, rva) : nullptr;
        ImGui::SetNextItemWidth(260);
        ImGui::InputTextWithHint("##xrtext", "label / note for this address", app.xrefText,
                                 sizeof(app.xrefText));
        ImGui::SameLine();
        if (!mod) ImGui::BeginDisabled();
        if (ImGui::Button("Set label")) {
            std::string error;
            const auto why = app.xrefs.set(mod->name, rva, hx::XrefKind::Label, app.xrefText, &error);
            if (why == hx::XrefRefusal::None) {
                app.xrefs.set_module(mod->name, module_stamp(app.target, *mod), nullptr);
                xref_save(app);
            } else {
                app.addlog(std::string("label refused: ") + error);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Set note")) {
            std::string error;
            const auto why = app.xrefs.set(mod->name, rva, hx::XrefKind::Comment, app.xrefText, &error);
            if (why == hx::XrefRefusal::None) {
                app.xrefs.set_module(mod->name, module_stamp(app.target, *mod), nullptr);
                xref_save(app);
            } else {
                app.addlog(std::string("note refused: ") + error);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Clear")) {
            if (app.xrefs.erase(mod->name, rva, hx::XrefKind::Label) |
                app.xrefs.erase(mod->name, rva, hx::XrefKind::Comment))
                xref_save(app);
        }
        if (!mod) ImGui::EndDisabled();
        if (ImGui::IsItemHovered() && !mod)
            ImGui::SetTooltip("The address is not inside a loaded module, so it cannot be\n"
                              "keyed by module+RVA and would not survive ASLR.");
        if (mod) {
            const hx::XrefEntry* label = app.xrefs.find(mod->name, rva, hx::XrefKind::Label);
            const hx::XrefEntry* note = app.xrefs.find(mod->name, rva, hx::XrefKind::Comment);
            ImGui::SameLine();
            ImGui::TextDisabled("%s+%X  %s%s%s", w2u(mod->name).c_str(), rva,
                                label ? label->text.c_str() : "",
                                label && note ? "  // " : "", note ? note->text.c_str() : "");
        }
        if (!app.xrefStale.empty()) {
            std::string names;
            for (size_t i = 0; i < app.xrefStale.size() && i < 4; ++i) {
                if (i) names += ", ";
                names += w2u(app.xrefStale[i]);
            }
            ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f),
                               "annotations for %s were made on a different build of that module",
                               names.c_str());
        }
    }

    // ── replace instruction(s) with user code (real trainer patch) ────────────
    if (attached) {
        if (ImGui::CollapsingHeader("Replace instruction with code", ImGuiTreeNodeFlags_DefaultOpen)) {
            ImGui::TextDisabled("Replace the instruction(s) at the address with your own code. The tool "
                                "jumps to a cave, runs your code, and jumps back.");
            ImGui::SetNextItemWidth(160);
            ImGui::InputTextWithHint("##repaddr", "address (hex)", app.replaceAddr, sizeof(app.replaceAddr));
            ImGui::SameLine();
            if (ImGui::SmallButton("use current address"))
                copy_ui_text(app.replaceAddr, std::string_view(app.disasmAddr));
            hx::push_code_font();
            ImGui::InputTextMultiline("##repcode", app.replaceCode, sizeof(app.replaceCode),
                                      ImVec2(-1, 60), ImGuiInputTextFlags_AllowTabInput);
            hx::pop_code_font();
            ImGui::Checkbox("Advanced (unsafe): skip flag/stack checks", &app.replaceAdvanced);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Safe mode refuses code that would leave the stack unbalanced, and\n"
                                  "refuses to replace an instruction that changes CPU flags (it wraps\n"
                                  "your code in pushfq/popfq otherwise). Advanced skips those checks.");
            if (ImGui::Button("Apply replacement")) {
                uint64_t at = 0;
                std::string err;
                if (!hx::parse_uint64(app.replaceAddr, 16, at) || !at || at > UINTPTR_MAX) {
                    app.addlog("replace refused: enter a valid hexadecimal address");
                } else if (app.replaceCode[0] == '\0') {
                    app.addlog("replace refused: the code box is empty");
                } else {
                    auto rep = hx::replace_instructions(app.target, (uintptr_t)at, app.replaceCode,
                                                        app.replaceAdvanced);
                    if (!rep.ok) {
                        app.addlog("replace refused: " + rep.error);
                        app.toast("replace refused - see Log");
                    } else {
                        char desc[96];
                        snprintf(desc, sizeof(desc), "replace %016llX%s",
                                 (unsigned long long)at, rep.wrappedFlags ? " (flags wrapped)" : "");
                        app.patches.push_back({(uintptr_t)at, rep.original, desc, rep.boundaries, rep.cave});
                        app.toast("replacement applied");
                        app.addlog(std::string("applied ") + desc);
                    }
                }
            }
            ImGui::SameLine();
            ImGui::TextDisabled("e.g.  mov dword ptr [rcx+0x20], 999");
        }
    }

    // Auto-disassemble when the address was set elsewhere (navigation), but not
    // while the user is typing in the box.
    if (attached && !addrActive) {
        uintptr_t cur = resolve_addr_input(app, app.disasmAddr, nullptr);
        if (cur && cur != app.disasmLast) disassemble_at(app, cur);
    }

    // Active patches with revert.
    if (!app.patches.empty()) {
        ImGui::Separator();
        ImGui::TextColored(ImVec4(1.0f, 0.82f, 0.33f, 1), "Patches (%zu)", app.patches.size());
        ImGui::SameLine();
        if (ImGui::SmallButton("Revert all")) {
            for (size_t i = app.patches.size(); i-- > 0;) revert_patch(app, i);
        }
        int revert = -1;
        for (size_t i = 0; i < app.patches.size(); ++i) {
            ImGui::PushID((int)(1000 + i));
            if (ImGui::SmallButton("revert")) revert = (int)i;
            ImGui::SameLine();
            ImGui::Text("%016llX  %s", (unsigned long long)app.patches[i].addr, app.patches[i].desc.c_str());
            ImGui::PopID();
        }
        if (revert >= 0) revert_patch(app, (size_t)revert);
    }

    ImGui::Separator();
    ImGui::BeginChild("dis", ImVec2(0, 0), true);
    uintptr_t follow = 0;
    hx::push_code_font();
    if (app.disasmCompact) ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 1.0f));
    for (size_t i = 0; i < app.disasmLines.size(); ++i) {
        ImGui::PushID((int)i);
        uintptr_t ia = app.disasmMeta[i].first;
        int ilen = app.disasmMeta[i].second;
        uintptr_t tgt = app.disasmTarget[i];
        if (ImGui::Selectable(app.disasmLines[i].c_str(), false,
                              ImGuiSelectableFlags_AllowDoubleClick | ImGuiSelectableFlags_AllowOverlap))
            if (tgt && ImGui::IsMouseDoubleClicked(0)) follow = tgt;
        // Context menu must immediately follow Selectable so inline label/note/target
        // text does not replace the last-submitted item ID and break right-click.
        if (attached && ImGui::BeginPopupContextItem("insn")) {
            const bool isStatic = app.target.is_static_pe();
            if (tgt && ImGui::MenuItem("Follow target")) follow = tgt;
            if (ImGui::MenuItem("NOP this instruction", nullptr, false, !isStatic)) {
                std::vector<uint8_t> nops(ilen, 0x90);
                char d[64];
                snprintf(d, sizeof(d), "NOP %016llX (%d)", (unsigned long long)ia, ilen);
                apply_patch(app, ia, nops, d);
            }
            if (isStatic && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                ImGui::SetTooltip("Static PE - live patching not available (use Stage PE NOP below)");
            if (isStatic && app.staticPe && ImGui::MenuItem("Stage PE NOP (non-destructive)")) {
                std::vector<uint8_t> nops((size_t)ilen, 0x90);
                std::string perr;
                char d[64];
                snprintf(d, sizeof(d), "NOP %016llX (%d)", (unsigned long long)ia, ilen);
                if (hx::stage_pe_patch(*app.staticPe, ia, nops, d, &perr)) {
                    disassemble_at(app, app.disasmLast);
                    app.toast("staged PE NOP (save from Hex tab)");
                } else {
                    app.addlog("stage PE NOP refused: " + perr);
                }
            }
            if (ImGui::MenuItem("Install detour (patch this code)", nullptr, false, !isStatic)) {
                install_auto_detour(app, ia);
            }
            if (ImGui::MenuItem("Replace with code...", nullptr, false, !isStatic)) {
                // Prefill the replace editor below with this instruction's address.
                snprintf(app.replaceAddr, sizeof(app.replaceAddr), "%llX", (unsigned long long)ia);
                app.addlog("edit the 'Replace instruction with code' box under the address bar");
            }
            if (ImGui::MenuItem("Create code cave here", nullptr, false, !isStatic)) {
                // The script publisher only admits one exact leaf body, so this is
                // offered as an editable template, not a one-click apply.
                int total = ilen;
                for (size_t k = i + 1; total < 5 && k < app.disasmMeta.size(); ++k)
                    total += app.disasmMeta[k].second;
                std::vector<uint8_t> ob((size_t)total);
                if (total > 0 && app.target.read(ia, ob.data(), ob.size())) {
                    std::string mexpr = addr_to_module(app, ia);
                    std::string site;
                    size_t plus = mexpr.find('+');
                    if (!mexpr.empty() && plus != std::string::npos)
                        site = "\"" + mexpr.substr(0, plus) + "\"+" + mexpr.substr(plus + 1);
                    int reloc = 0, unsafe = 0;
                    std::string body = relocate_block(ia, ob.data(), total, reloc, unsafe, &app.modules);
                    if (unsafe > 0) {
                        std::string where = mexpr.empty() ? std::to_string((unsigned long long)ia) : mexpr;
                        std::string msg = "instruction at " + where +
                                          " is a branch or RIP-relative - cannot auto-relocate; pick a different site";
                        app.addlog("code cave refused: " + msg);
                        app.toast(msg);
                    } else {
                        std::string tpl = hx::asm_cave_template(ia, total, body, site);
                        char name[64];
                        snprintf(name, sizeof(name), "cave %llX", (unsigned long long)ia);
                        const bool hadText = app.aaCode[0] != '\0';
                        if (import_aa_editor(app, tpl, name)) {
                            app.pendingTab = "Auto Asm";
                            app.addlog(std::string("cave script ") + (hadText ? "replaced the editor" : "opened") +
                                       " for " + std::string(app.aaName) + " (" + std::to_string(tpl.size()) +
                                       " bytes). Review it, then Check / Enable.");
                            app.toast(hadText ? "cave script replaced the editor" : "cave script opened");
                        }
                    }
                } else {
                    app.addlog("code cave: could not read the instruction bytes");
                }
            }
            if (ImGui::MenuItem("Copy instruction")) {
                ImGui::SetClipboardText(app.disasmLines[i].c_str());
                app.toast("instruction copied");
            }
            if (ImGui::MenuItem("Copy as AOB")) {
                uint8_t b[16] = {};
                if (ilen > 0 && ilen <= 16 && app.target.read(ia, b, ilen)) {
                    std::string aob;
                    for (int k = 0; k < ilen; ++k) { char hb[4]; snprintf(hb, sizeof(hb), "%02X ", b[k]); aob += hb; }
                    while (!aob.empty() && aob.back() == ' ') aob.pop_back();
                    ImGui::SetClipboardText(aob.c_str());
                    snprintf(app.aobText, sizeof(app.aobText), "%s", aob.c_str());
                    app.toast("instruction AOB copied + set in Scanner");
                }
            }
            if (ImGui::MenuItem("Copy address")) {
                char ab[20];
                snprintf(ab, sizeof(ab), "%llX", (unsigned long long)ia);
                ImGui::SetClipboardText(ab);
            }
            if (ImGui::MenuItem("Show callers (static xrefs)")) {
                app.disasmCallers.clear();
                app.disasmCallersFor = ia;
                uint32_t targetRva = 0;
                if (const hx::ModuleEntry* cm = module_of(app, ia, targetRva)) {
                    // Bounded static scan of the containing module for 5-byte rel32 CALL (E8) / JMP (E9).
                    const size_t maxScan = (std::min)(cm->size, (size_t)(64u << 20));
                    std::vector<uint8_t> chunk(256u * 1024u);
                    for (size_t off = 0; off + 5 <= maxScan && app.disasmCallers.size() < 256; off += chunk.size() - 4) {
                        const size_t n = (std::min)(chunk.size(), maxScan - off);
                        if (!app.target.read(cm->base + off, chunk.data(), n)) continue;
                        for (size_t k = 0; k + 5 <= n && app.disasmCallers.size() < 256; ++k) {
                            if (chunk[k] != 0xE8 && chunk[k] != 0xE9) continue;
                            int32_t rel = 0;
                            memcpy(&rel, chunk.data() + k + 1, 4);
                            uintptr_t site = cm->base + off + k;
                            if (site + 5 + (intptr_t)rel == ia)
                                app.disasmCallers.push_back(site);
                        }
                    }
                }
                app.disasmCallersOpen = true;
            }
            if (ImGui::MenuItem("Show in Hex")) { snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)ia); app.pendingTab = "Hex"; }
            if (ImGui::MenuItem("Go to function start (.pdata)")) {
                uint32_t rvaTmp = 0;
                if (const hx::ModuleEntry* m = module_of(app, ia, rvaTmp)) {
                    if (app.disasmFuncsModBase != m->base || app.disasmFuncs.empty()) {
                        std::string ferr;
                        if (hx::enumerate_pdata_functions(app.target, m->base, m->size, app.disasmFuncs, &ferr))
                            app.disasmFuncsModBase = m->base;
                    }
                    if (const auto* fn = hx::find_containing_function(app.disasmFuncs, ia))
                        follow = fn->begin;
                    else
                        app.toast("address is not inside a .pdata function");
                }
            }
            if (ImGui::MenuItem("Show callees & call tree (2-hop)")) {
                uint32_t rvaTmp = 0;
                if (const hx::ModuleEntry* m = module_of(app, ia, rvaTmp)) {
                    if (app.disasmFuncsModBase != m->base || app.disasmFuncs.empty()) {
                        std::string ferr;
                        if (hx::enumerate_pdata_functions(app.target, m->base, m->size, app.disasmFuncs, &ferr))
                            app.disasmFuncsModBase = m->base;
                    }
                    const auto* fn = hx::find_containing_function(app.disasmFuncs, ia);
                    const uintptr_t rootAddr = fn ? fn->begin : ia;
                    app.disasmCallTree = hx::build_call_tree(app.target, app.disasmFuncs, rootAddr, 2);
                    app.disasmTreeCallers = hx::find_callers(app.target, app.disasmFuncs, rootAddr);
                    app.disasmCallTreeOpen = true;
                }
            }
            if (ImGui::MenuItem("Watch who writes here")) {
                snprintf(app.watchAddr, sizeof(app.watchAddr), "%llX", (unsigned long long)ia);
                app.pendingTab = "Find Writes";
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Generate Lua observation hook")) {
                std::string aob;
                size_t matches = 0;
                const bool uniqueAob = hx::build_unique_hook_aob(app.target, ia, aob, &matches);
                const std::string modOff = addr_to_module(app, ia);
                std::string script = hx::generate_lua_hook_script(modOff, ia, modOff,
                                                                  uniqueAob ? aob : std::string(),
                                                                  false, 0, !uniqueAob);
                snprintf(app.luaCode, sizeof(app.luaCode), "%s", script.c_str());
                app.pendingTab = "Runtime";
                app.addlog("generated Lua observation hook for " + modOff +
                           (uniqueAob ? " (unique AOB)" : " (exact module+RVA fallback; AOB ambiguous)"));
                app.toast("Lua observation hook generated in Runtime tab");
            }
            if (ImGui::MenuItem("Generate Lua {mutate=true} hook")) {
                std::string aob;
                size_t matches = 0;
                const bool uniqueAob = hx::build_unique_hook_aob(app.target, ia, aob, &matches);
                const std::string modOff = addr_to_module(app, ia);
                std::string script = hx::generate_lua_hook_script(modOff, ia, modOff,
                                                                  uniqueAob ? aob : std::string(),
                                                                  true, 0, !uniqueAob);
                snprintf(app.luaCode, sizeof(app.luaCode), "%s", script.c_str());
                app.pendingTab = "Runtime";
                app.addlog("generated Lua mutate hook for " + modOff +
                           (uniqueAob ? " (unique AOB)" : " (exact module+RVA fallback; AOB ambiguous)"));
                app.toast("Lua mutate hook generated in Runtime tab");
            }
            ImGui::EndPopup();
        }
        // Inline PDB symbol (ADR-040) when loaded for this module.
        if (app.symbols.has_loaded()) {
            const std::string sym = app.symbols.format(ia);
            if (!sym.empty()) {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.32f, 0.88f, 0.96f, 1.0f), "[%s]", sym.c_str());
            }
        }
        // Inline annotation for this instruction, if one is recorded for its
        // module+RVA. Cheap: a single map lookup per visible row.
        uint32_t rowRva = 0;
        if (const hx::ModuleEntry* rowMod = module_of(app, ia, rowRva)) {
            if (const hx::XrefEntry* label = app.xrefs.find(rowMod->name, rowRva, hx::XrefKind::Label)) {
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.45f, 0.9f, 0.55f, 1), "%s", label->text.c_str());
            }
            if (const hx::XrefEntry* note = app.xrefs.find(rowMod->name, rowRva, hx::XrefKind::Comment)) {
                ImGui::SameLine();
                ImGui::TextDisabled("// %s", note->text.c_str());
            }
        }
        if (tgt) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(0.3f, 0.66f, 1.0f, 1), "-> %llX", (unsigned long long)tgt);
        }
        ImGui::PopID();
    }
    if (app.disasmCompact) ImGui::PopStyleVar();
    hx::pop_code_font();
    if (app.disasmLines.empty()) ImGui::TextDisabled("Enter an address and Disassemble (attached target).");
    ImGui::EndChild();

    if (app.disasmCallersOpen) {
        ImGui::OpenPopup("Static Callers (rel32)");
        app.disasmCallersOpen = false;
    }
    if (ImGui::BeginPopupModal("Static Callers (rel32)", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("Static rel32 CALL/JMP callers of 0x%llX (%zu found):",
                    (unsigned long long)app.disasmCallersFor, app.disasmCallers.size());
        ImGui::BeginChild("##callerslist", ImVec2(420, 220), true);
        for (size_t ci = 0; ci < app.disasmCallers.size(); ++ci) {
            char lb[96];
            snprintf(lb, sizeof(lb), "%016llX  (%s)", (unsigned long long)app.disasmCallers[ci],
                     addr_to_module(app, app.disasmCallers[ci]).c_str());
            if (ImGui::Selectable(lb)) {
                follow = app.disasmCallers[ci];
                ImGui::CloseCurrentPopup();
            }
        }
        if (app.disasmCallers.empty()) ImGui::TextDisabled("(no direct rel32 callers found in containing module)");
        ImGui::EndChild();
        if (ImGui::Button("Close", ImVec2(90, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ── .pdata Functions Browser Modal (ADR-041) ──
    if (app.disasmFuncsOpen) {
        ImGui::OpenPopup("Module Functions (.pdata)");
        app.disasmFuncsOpen = false;
    }
    if (ImGui::BeginPopupModal("Module Functions (.pdata)", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::Text("x64 .pdata functions: %zu", app.disasmFuncs.size());
        ImGui::SetNextItemWidth(320);
        ImGui::InputTextWithHint("##fnf", "filter hex address or symbol...", app.disasmFuncsFilter,
                                 sizeof(app.disasmFuncsFilter));
        std::string fLow = lower(app.disasmFuncsFilter);
        ImGui::BeginChild("##fnlist", ImVec2(560, 320), true);
        int shown = 0;
        for (size_t fi = 0; fi < app.disasmFuncs.size() && shown < 2000; ++fi) {
            const auto& fn = app.disasmFuncs[fi];
            const std::string sym = app.symbols.has_loaded() ? app.symbols.format(fn.begin) : std::string();
            char row[256];
            snprintf(row, sizeof(row), "%016llX  [%5u B]  %s",
                     (unsigned long long)fn.begin, (unsigned)(fn.end - fn.begin),
                     sym.empty() ? addr_to_module(app, fn.begin).c_str() : sym.c_str());
            if (!fLow.empty() && lower(row).find(fLow) == std::string::npos) continue;
            ++shown;
            if (ImGui::Selectable(row)) {
                follow = fn.begin;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndChild();
        if (ImGui::Button("Close", ImVec2(100, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    // ── 2-Hop Static Call Tree Modal (ADR-041) ──
    if (app.disasmCallTreeOpen) {
        ImGui::OpenPopup("Static Call Tree (2-hop)");
        app.disasmCallTreeOpen = false;
    }
    if (ImGui::BeginPopupModal("Static Call Tree (2-hop)", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        auto fmt_fn = [&](uintptr_t addr) -> std::string {
            std::string sym = app.symbols.has_loaded() ? app.symbols.format(addr) : std::string();
            char b[160];
            snprintf(b, sizeof(b), "%016llX  %s", (unsigned long long)addr,
                     sym.empty() ? addr_to_module(app, addr).c_str() : sym.c_str());
            return b;
        };
        ImGui::Text("Root: %s", fmt_fn(app.disasmCallTree.funcBegin).c_str());
        ImGui::TextDisabled("Direct rel32 CALL/tail-JMP only (indirect calls are not resolved statically).");
        ImGui::Separator();
        ImGui::Text("Callers (%zu):", app.disasmTreeCallers.size());
        ImGui::BeginChild("##cgcallers", ImVec2(540, 120), true);
        for (size_t ci = 0; ci < app.disasmTreeCallers.size(); ++ci) {
            std::string lbl = fmt_fn(app.disasmTreeCallers[ci].callerBegin) +
                              (app.disasmTreeCallers[ci].isTailCall ? "  [tail-jmp]" : "");
            ImGui::PushID((int)ci);
            if (ImGui::Selectable(lbl.c_str())) {
                follow = app.disasmTreeCallers[ci].callSite;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
        }
        if (app.disasmTreeCallers.empty()) ImGui::TextDisabled("(no direct rel32 callers found)");
        ImGui::EndChild();

        ImGui::Text("Callees (2-hop tree):");
        ImGui::BeginChild("##cgcallees", ImVec2(540, 200), true);
        int nodeId = 0;
        std::function<void(const hx::CallTreeNode&)> drawNode = [&](const hx::CallTreeNode& n) {
            ImGui::PushID(++nodeId);
            std::string lbl = fmt_fn(n.funcBegin) + (n.recursive ? "  [recursive]" : "");
            if (n.children.empty()) {
                ImGui::Bullet();
                ImGui::SameLine();
                if (ImGui::Selectable(lbl.c_str())) {
                    follow = n.funcBegin;
                    ImGui::CloseCurrentPopup();
                }
            } else {
                ImGuiTreeNodeFlags fl = ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_OpenOnArrow;
                bool open = ImGui::TreeNodeEx(lbl.c_str(), fl);
                if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) {
                    follow = n.funcBegin;
                    ImGui::CloseCurrentPopup();
                }
                if (open) {
                    for (const auto& ch : n.children) drawNode(ch);
                    ImGui::TreePop();
                }
            }
            ImGui::PopID();
        };
        if (app.disasmCallTree.children.empty())
            ImGui::TextDisabled("(no direct rel32 callees found)");
        else
            for (const auto& ch : app.disasmCallTree.children) drawNode(ch);
        ImGui::EndChild();
        if (ImGui::Button("Close", ImVec2(100, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    if (follow) {
        char cur[20];
        snprintf(cur, sizeof(cur), "%llX", (unsigned long long)app.disasmLast);
        app.disasmHistory.push_back(cur);
        disassemble_at(app, follow);
    }
}
