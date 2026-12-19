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
#include <string>
#include <string_view>
#include <vector>
void draw_disasm_tab(App& app) {
    bool attached = app.target.attached();
    if (attached && app.xrefAutoLoad && !app.xrefLoaded) {
        app.xrefAutoLoad = false;
        xref_load(app);
    }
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
    if (ImGui::Button("Disassemble") || addrEnter) go_disasm(app.disasmAddr);
    ImGui::SameLine();
    bool canBack = !app.disasmHistory.empty();
    if (!canBack) ImGui::BeginDisabled();
    if (ImGui::Button("< Back")) {
        std::string a = app.disasmHistory.back();
        app.disasmHistory.pop_back();
        disassemble_at(app, (uintptr_t)strtoull(a.c_str(), nullptr, 16));
    }
    if (!canBack) ImGui::EndDisabled();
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
            if (tgt && ImGui::MenuItem("Follow target")) follow = tgt;
            if (ImGui::MenuItem("NOP this instruction")) {
                std::vector<uint8_t> nops(ilen, 0x90);
                char d[64];
                snprintf(d, sizeof(d), "NOP %016llX (%d)", (unsigned long long)ia, ilen);
                apply_patch(app, ia, nops, d);
            }
            if (ImGui::MenuItem("Install detour (patch this code)")) {
                install_auto_detour(app, ia);
            }
            if (ImGui::MenuItem("Replace with code...")) {
                // Prefill the replace editor below with this instruction's address.
                snprintf(app.replaceAddr, sizeof(app.replaceAddr), "%llX", (unsigned long long)ia);
                app.addlog("edit the 'Replace instruction with code' box under the address bar");
            }
            if (ImGui::MenuItem("Create code cave here")) {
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
                    std::string tpl = hx::asm_cave_template(ia, total, body, site);
                    char name[64];
                    snprintf(name, sizeof(name), "cave %llX", (unsigned long long)ia);
                    const bool hadText = app.aaCode[0] != '\0';
                    if (import_aa_editor(app, tpl, name)) {
                        app.pendingTab = "Auto Asm";
                        if (unsafe > 0) {
                            app.addlog("cave script warning: " + std::to_string(unsafe) +
                                       " instruction(s) at " + mexpr +
                                       " cannot be auto-relocated (RIP-relative or internal branch) - review // TODO(relocation) comments or pick a different site");
                            app.toast("cave template needs manual relocation review (see // TODO)");
                        } else {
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
            if (ImGui::MenuItem("Show in Hex")) { snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)ia); app.pendingTab = "Hex"; }
            if (ImGui::MenuItem("Watch who writes here")) {
                snprintf(app.watchAddr, sizeof(app.watchAddr), "%llX", (unsigned long long)ia);
                app.pendingTab = "Find Writes";
            }
            ImGui::EndPopup();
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
    hx::pop_code_font();
    if (app.disasmLines.empty()) ImGui::TextDisabled("Enter an address and Disassemble (attached target).");
    ImGui::EndChild();

    if (follow) {
        char cur[20];
        snprintf(cur, sizeof(cur), "%llX", (unsigned long long)app.disasmLast);
        app.disasmHistory.push_back(cur);
        disassemble_at(app, follow);
    }
}
