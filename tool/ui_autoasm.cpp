// ui_autoasm.cpp — Auto Asm tab: syntax-highlighted x64 cave editor with live
// byte preview, hover docs, autocomplete, grouped reference/templates, and
// clear active-script / retained-cave results panes (Area 2).
#include "app_patch.hpp"
#include "app_state.hpp"
#include "app_utils.hpp"
#include "asm_docs.hpp"
#include "code_editor.hpp"
#include "fonts.hpp"
#include "ui_tabs.hpp"
#include "umf/umf_asm.h"

#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

std::string asm_line_byte_hint(const std::string& rawLine) {
    // Strip comments (// or ; or {...}) and trim.
    std::string s = rawLine;
    if (size_t p = s.find("//"); p != std::string::npos) s.resize(p);
    if (size_t p = s.find(';');  p != std::string::npos) s.resize(p);
    while (!s.empty() && std::isspace((unsigned char)s.front())) s.erase(s.begin());
    while (!s.empty() && std::isspace((unsigned char)s.back())) s.pop_back();
    if (s.empty() || s.back() == ':' || s.front() == '[' || s.front() == '{') return {};
    // Skip directives (alloc/label/define/assert/aobscan*).
    if (s.find('(') != std::string::npos) return {};
    uint8_t buf[32]{};
    char err[64]{};
    size_t n = umf_asm_encode(s.c_str(), 0x10000, buf, sizeof(buf), err, sizeof(err));
    if (n > 0) {
        char b[24];
        snprintf(b, sizeof(b), "%zu B", n);
        return b;
    }
    return {};
}

std::vector<std::string> asm_completions(const std::string& prefix, const std::string& fullText) {
    std::vector<std::string> out;
    std::string low = prefix;
    for (char& c : low) c = (char)std::tolower((unsigned char)c);

    // 1. Supported mnemonics & directives from asm_doc_table.
    size_t docCount = 0;
    const hx::AsmDocEntry* docs = hx::asm_doc_table(docCount);
    for (size_t i = 0; i < docCount; ++i) {
        std::string m = docs[i].mnemonic;
        if (m.size() >= low.size() && m.compare(0, low.size(), low) == 0 && m != low)
            out.push_back(m);
    }
    // 2. Common x64 registers.
    static const char* kRegs[] = {
        "rax","rbx","rcx","rdx","rsi","rdi","rbp","rsp","r8","r9","r10","r11","r12","r13","r14","r15",
        "eax","ebx","ecx","edx","esi","edi","ebp","esp","xmm0","xmm1","xmm2","xmm3","xmm4","xmm5"
    };
    for (const char* r : kRegs) {
        std::string rs(r);
        if (rs.size() >= low.size() && rs.compare(0, low.size(), low) == 0 && rs != low)
            out.push_back(rs);
    }
    // 3. Labels defined in this script (lines ending with ':').
    size_t pos = 0;
    while (pos < fullText.size()) {
        size_t nl = fullText.find('\n', pos);
        std::string line = fullText.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = (nl == std::string::npos) ? fullText.size() : nl + 1;
        while (!line.empty() && std::isspace((unsigned char)line.front())) line.erase(line.begin());
        while (!line.empty() && std::isspace((unsigned char)line.back())) line.pop_back();
        if (line.size() >= 2 && line.back() == ':') {
            std::string lbl = line.substr(0, line.size() - 1);
            std::string lblLow = lbl;
            for (char& c : lblLow) c = (char)std::tolower((unsigned char)c);
            if (lblLow.size() >= low.size() && lblLow.compare(0, low.size(), low) == 0 && lblLow != low) {
                if (std::find(out.begin(), out.end(), lbl) == out.end()) out.push_back(lbl);
            }
        }
    }
    return out;
}

const char* asm_error_suggestion(const std::string& err) {
    if (err.find("changes CPU flags") != std::string::npos)
        return "Suggestion: tick 'Expert' below, or wrap flag-modifying instructions in pushfq / popfq.";
    if (err.find("RIP-relative") != std::string::npos)
        return "Suggestion: load the absolute target address into a GP register (mov rax, 0x...) instead of [rip+...].";
    if (err.find("branch") != std::string::npos)
        return "Suggestion: choose a non-branch instruction site or tick 'Expert' for internal cave branches.";
    if (err.find("RSP") != std::string::npos || err.find("stack") != std::string::npos)
        return "Suggestion: balance every push with a matching pop before jumping to returnhere.";
    if (err.find("exact continuation") != std::string::npos)
        return "Suggestion: end the cave body with 'jmp returnhere'.";
    if (err.find("undefined label") != std::string::npos || err.find("never defined") != std::string::npos)
        return "Suggestion: add a matching 'labelName:' line inside the script.";
    return nullptr;
}

std::string bytes_hex(const std::vector<uint8_t>& b) {
    std::string out;
    for (size_t i = 0; i < b.size(); ++i) {
        char hb[4];
        snprintf(hb, sizeof(hb), "%02X", b[i]);
        if (i) out.push_back(' ');
        out += hb;
    }
    return out;
}

} // namespace

// ── Auto Assembler tab: code caves + script-driven code patches ─────────────
void draw_autoasm_tab(App& app) {
    const bool attached = app.target.attached();
    const ImVec4 accent = accent_color(app.accent);

    ui_section_header("Auto Assembler", "x64 code-cave editor with certified admission and exact byte undo");
    ImGui::TextDisabled("Allocate a near code cave, redirect target code into it, run x64 instructions, "
                        "then jump back. Disable restores exact original bytes; caves stay retained until target exit.");
    if (!attached)
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.35f, 1), "Attach to a process first (left panel).");

    std::string architectureError;
    const auto architecture = attached ? app.target.architecture(&architectureError) : hx::TargetArchitecture::Unknown;
    const bool is32 = architecture == hx::TargetArchitecture::X86;
    if (is32)
        ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.42f, 1),
                           "This target is a 32-bit (x86) process. The assembler emits x64 code, "
                           "so Check/Enable are disabled to avoid corrupting it.");
    if (attached && architecture == hx::TargetArchitecture::Unknown)
        ImGui::TextColored(ImVec4(1.0f, 0.42f, 0.42f, 1), "%s; Check/Enable are disabled.", architectureError.c_str());
    const bool canRun = architecture == hx::TargetArchitecture::X64;

    ImGui::Separator();

    // Script toolbar
    ImGui::SetNextItemWidth(200);
    ImGui::InputTextWithHint("##aaname", "script name", app.aaName, sizeof(app.aaName));
    ImGui::SameLine();
    if (ImGui::Button("Load...")) {
        std::string p = pick_file(false, L"Auto-assembler script\0*.asm;*.txt\0All files\0*.*\0", L"asm");
        if (!p.empty()) {
            std::string source, error;
            std::string_view name;
            if (!hx::read_file(u2w(p), hx::kMaxAsmSource, source, &error) ||
                !ui_buffer_text(app.aaName, sizeof(app.aaName), name)) {
                app.aaStatus = "script load failed: " + (error.empty() ? "unterminated editor name" : error);
                app.aaErr = true;
                app.aaErrLine = 0;
                app.addlog(app.aaStatus);
            } else if (import_aa_editor(app, source, name)) {
                hx::code_editor_push_undo(app.aaEditor, app.aaCode);
                app.aaStatus = "loaded " + p;
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Save As...")) {
        std::string p = pick_file(true, L"Auto-assembler script\0*.asm\0All files\0*.*\0", L"asm");
        if (!p.empty()) {
            std::string_view source;
            std::string error;
            if (!ui_buffer_text(app.aaCode, sizeof(app.aaCode), source) ||
                !hx::save_file(u2w(p), source, &error)) {
                app.aaStatus = "script save failed: " + (error.empty() ? "unterminated editor source" : error);
                app.aaErr = true;
                app.addlog(app.aaStatus);
            } else {
                app.aaStatus = "saved " + p;
                app.aaErr = false;
                app.addlog(app.aaStatus);
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        hx::code_editor_push_undo(app.aaEditor, app.aaCode);
        app.aaCode[0] = 0;
        app.aaNotes.clear();
        app.aaErrLine = 0;
        app.aaEditor.errorLine = 0;
    }
    ImGui::SameLine();
    if (ImGui::Button(app.aaShowRefPanel ? "Hide reference" : "Show reference"))
        app.aaShowRefPanel = !app.aaShowRefPanel;
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Toggle the right-side Supported Mnemonics & Templates panel.");

    // Split layout: left = syntax-highlighted editor, right = collapsible reference + templates.
    const float refPanelW = app.aaShowRefPanel ? 310.0f : 0.0f;
    const float editorHeight = 290.0f;
    const float totalW = ImGui::GetContentRegionAvail().x;
    const float leftW = app.aaShowRefPanel ? (std::max)(360.0f, totalW - refPanelW - 8.0f) : totalW;

    ImGui::BeginChild("##aa_left", ImVec2(leftW, editorHeight + 70.0f), false);
    app.aaEditor.errorLine = app.aaErr ? app.aaErrLine : 0;
    hx::CodeEditorCallbacks cb;
    cb.lineHint = asm_line_byte_hint;
    cb.hoverDoc = [](const std::string& tok) -> std::string {
        const char* d = hx::asm_doc_lookup(tok);
        return d ? std::string(d) : std::string();
    };
    cb.completions = asm_completions;
    hx::draw_code_editor("aa_ed", app.aaCode, sizeof(app.aaCode), hx::CodeLang::Asm,
                         app.aaEditor, editorHeight, cb);
    ImGui::EndChild();

    if (app.aaShowRefPanel) {
        ImGui::SameLine();
        ImGui::BeginChild("##aa_ref", ImVec2(0, editorHeight + 70.0f), true);
        if (ImGui::BeginTabBar("##aa_reftabs")) {
            if (ImGui::BeginTabItem("Templates")) {
                ImGui::TextDisabled("Click to insert at cursor:");
                size_t tc = 0;
                const hx::AsmTemplateEntry* tpls = hx::asm_template_table(tc);
                for (size_t i = 0; i < tc; ++i) {
                    if (ImGui::Button(tpls[i].name, ImVec2(-1, 0))) {
                        hx::code_editor_insert(app.aaCode, sizeof(app.aaCode), app.aaEditor, tpls[i].snippet);
                    }
                    if (ImGui::IsItemHovered())
                        ImGui::SetTooltip("%s\n\n%s", tpls[i].summary, tpls[i].snippet);
                }
                ImGui::EndTabItem();
            }
            if (ImGui::BeginTabItem("Mnemonics")) {
                static char refFilter[64] = "";
                ImGui::SetNextItemWidth(-1);
                ImGui::InputTextWithHint("##reffilt", "filter mnemonics...", refFilter, sizeof(refFilter));
                std::string fLow = refFilter;
                for (char& c : fLow) c = (char)std::tolower((unsigned char)c);
                size_t dc = 0;
                const hx::AsmDocEntry* docs = hx::asm_doc_table(dc);
                static const char* kGroups[] = {
                    "Data Move", "Arithmetic", "Bitwise/Shift", "Control Flow",
                    "Stack/Flags", "SSE Float/Double", "Directives"
                };
                for (const char* grp : kGroups) {
                    bool anyInGroup = false;
                    for (size_t i = 0; i < dc; ++i) {
                        if (strcmp(docs[i].group, grp) != 0) continue;
                        if (!fLow.empty()) {
                            std::string m = docs[i].mnemonic;
                            if (m.find(fLow) == std::string::npos) continue;
                        }
                        anyInGroup = true;
                        break;
                    }
                    if (!anyInGroup) continue;
                    ImGuiTreeNodeFlags flags = fLow.empty() ? 0 : ImGuiTreeNodeFlags_DefaultOpen;
                    if (ImGui::CollapsingHeader(grp, flags)) {
                        for (size_t i = 0; i < dc; ++i) {
                            if (strcmp(docs[i].group, grp) != 0) continue;
                            if (!fLow.empty() && std::string(docs[i].mnemonic).find(fLow) == std::string::npos) continue;
                            hx::push_code_font();
                            ImGui::TextColored(ImVec4(0.62f, 0.50f, 1.0f, 1.0f), "%-10s", docs[i].mnemonic);
                            ImGui::SameLine();
                            ImGui::TextDisabled("%s", docs[i].syntax);
                            hx::pop_code_font();
                            if (ImGui::IsItemHovered())
                                ImGui::SetTooltip("%s\n%s", docs[i].syntax, docs[i].summary);
                        }
                    }
                }
                ImGui::EndTabItem();
            }
            ImGui::EndTabBar();
        }
        ImGui::EndChild();
    }

    ImGui::Checkbox("Expert: admit a decoded, stack-balanced cave body", &app.aaExpert);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Allows flag writes, calls and internal branches when the body\n"
                          "still decodes fully, keeps RSP balanced and ends on the exact\n"
                          "continuation. RIP-relative operands and unbalanced bodies stay refused.\n"
                          "Admitted entry forms: mov eax, imm32 | jmp rel32 | 14-byte jmpabs (FF 25).");
    ImGui::SameLine();
    ImGui::TextDisabled("default: proven leaf body only");

    // Launch the script on a worker thread.
    auto run_script = [&](bool dry) {
        if (app.aaRunning.load()) return;
        if (app.aaThread.joinable()) app.aaThread.join();
        std::vector<hx::ActiveScript> busy = code_patch_owners(app);
        std::string source(app.aaCode);
        std::string name(app.aaName);
        const bool expert = app.aaExpert;
        app.aaActive.reserve(app.aaActive.size() + 1);
        app.aaErr = false;
        app.aaErrLine = 0;
        app.aaNotes.clear();
        app.aaStatus = dry ? "checking..." : "applying...";
        app.aaCancel = false;
        app.aaProgress = 0.0f;
        {
            std::lock_guard<std::mutex> lk(app.aaMtx);
            app.aaDone = false;
            app.aaJobDry = dry;
        }
        app.aaRunning = true;
        app.aaThread = std::thread([&app, dry, expert, busy = std::move(busy), source = std::move(source),
                                    name = std::move(name)]() mutable {
            hx::ActiveScript act;
            hx::AsmResult res;
            bool ok = false;
            try {
                ok = hx::asm_enable(app.target, source, name, act, res, dry, &busy,
                                    &app.aaCancel, &app.aaProgress, expert);
            } catch (const std::bad_alloc&) {
                res.error = "not enough memory to prepare this script";
            } catch (...) {
                res.error = "the assembler stopped unexpectedly";
            }
            std::lock_guard<std::mutex> lk(app.aaMtx);
            app.aaJobOk = ok;
            app.aaJobLine = res.line;
            app.aaJobError = res.error;
            app.aaJobNotes = std::move(res.notes);
            app.aaJobScript = std::move(act);
            app.aaDone = true;
            app.aaRunning = false;
        });
    };

    auto poll_script = [&]() {
        if (!app.aaDone) return;
        std::lock_guard<std::mutex> lk(app.aaMtx);
        if (!app.aaDone) return;
        app.aaDone = false;
        const bool dry = app.aaJobDry;
        const bool ok = app.aaJobOk;
        const bool owns = !app.aaJobScript.restore.empty() || !app.aaJobScript.allocs.empty();
        if (owns) app.aaActive.push_back(std::move(app.aaJobScript));
        app.aaNotes = std::move(app.aaJobNotes);
        app.aaErr = !ok;
        app.aaErrLine = app.aaJobLine;
        if (!ok) {
            app.aaStatus = "error: " + app.aaJobError;
            app.addlog("auto-asm failed: " + app.aaJobError);
            return;
        }
        if (dry) {
            app.aaStatus = "check passed - script assembles cleanly (nothing written)";
            app.addlog("auto-asm check passed");
        } else {
            app.aaStatus = "enabled: " + app.aaActive.back().name;
            app.addlog("auto-asm enabled: " + app.aaActive.back().name);
            app.toast("script enabled");
        }
    };
    poll_script();

    const bool scriptBusy = !canRun || app.aaRunning.load();
    if (scriptBusy) ImGui::BeginDisabled();
    const bool staticPe = app.target.is_static_pe();
    if (staticPe) ImGui::BeginDisabled();
    if (ui_primary_button("Enable (apply)")) run_script(false);
    if (staticPe) ImGui::EndDisabled();
    if (staticPe) ui_disabled_tooltip("Static PE - live patching not available");
    ImGui::SameLine();
    if (ImGui::Button("Check (no writes)")) run_script(true);
    if (scriptBusy) ImGui::EndDisabled();
    if (app.aaRunning.load()) {
        ImGui::SameLine();
        ImGui::ProgressBar(app.aaProgress.load(), ImVec2(160, 0));
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) app.aaCancel = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Add to Trainer")) {
        hx::Cheat c;
        std::string_view source, name;
        if (!ui_buffer_text(app.aaCode, sizeof(app.aaCode), source) || source.empty()) {
            app.addlog("script Trainer conversion failed: editor source is empty or unterminated");
            app.toast("Add to Trainer failed: script is empty");
        } else {
            if (!ui_buffer_text(app.aaName, sizeof(app.aaName), name) || name.empty())
                name = "script";
            if (name.size() >= sizeof(c.label)) name = name.substr(0, sizeof(c.label) - 1);
            c.kind = 2;
            c.script.assign(source);
            c.advanced = app.aaExpert; // preserve explicit Expert cave acknowledgement
            copy_ui_text(c.label, name);
            snprintf(c.value, sizeof(c.value), "script");
            c.mode = 0;
            c.freeze = false;
            app.cheats.push_back(std::move(c));
            app.gotoTrainer = true;
            app.hotkeysDirty = true;
            app.toast(app.aaExpert ? "Expert script added to Trainer (OFF)" : "script added to Trainer (OFF)");
            app.addlog("auto-asm script added to the trainer table: " + std::string(name) +
                       (app.aaExpert ? " [Expert]" : ""));
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Turns this script into a trainer cheat (hotkey + Export Trainer).\n"
                          "It re-applies itself every session, so it survives target restarts.");

    // Results & diagnostics pane
    if (!app.aaStatus.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, app.aaErr ? ImVec4(1.0f, 0.42f, 0.42f, 1) : ImVec4(0.35f, 0.9f, 0.55f, 1));
        ImGui::TextWrapped("%s", app.aaStatus.c_str());
        ImGui::PopStyleColor();
        if (app.aaErr && app.aaErrLine > 0) {
            ImGui::SameLine();
            if (ImGui::SmallButton(("Go to line " + std::to_string(app.aaErrLine)).c_str()))
                app.aaEditor.jumpToLine = app.aaErrLine;
        }
        if (app.aaErr) {
            if (const char* hint = asm_error_suggestion(app.aaStatus))
                ImGui::TextColored(ImVec4(1.0f, 0.78f, 0.35f, 1.0f), "%s", hint);
        }
    }

    if (!app.aaNotes.empty()) {
        ImGui::BeginChild("aanotes", ImVec2(0, 76), true);
        for (size_t ni = 0; ni < app.aaNotes.size(); ++ni) {
            const std::string& n = app.aaNotes[ni];
            ImGui::PushID((int)ni);
            ImGui::TextUnformatted(n.c_str());
            if (n.find("would patch") != std::string::npos || n.find("patch ") != std::string::npos) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Copy")) {
                    ImGui::SetClipboardText(n.c_str());
                    app.toast("patch note copied");
                }
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
    }

    // ── Active scripts ──
    ImGui::Separator();
    ImGui::TextColored(accent, "Active scripts (%zu)", app.aaActive.size());
    if (!app.aaActive.empty()) {
        ImGui::SameLine();
        if (!attached) ImGui::BeginDisabled();
        if (ImGui::SmallButton("Disable all")) {
            app.addlog("disabling " + std::to_string(app.aaActive.size()) +
                       " cave(s) - ensure no target thread is executing inside a hot cave path");
            for (size_t i = app.aaActive.size(); i-- > 0;) {
                std::string error;
                if (hx::asm_disable(app.target, app.aaActive[i], &error)) {
                    app.addlog("auto-asm disabled: " + app.aaActive[i].name);
                    app.aaActive.erase(app.aaActive.begin() + i);
                } else {
                    app.addlog("auto-asm disable failed: " + error);
                    app.aaStatus = error;
                    app.aaErr = true;
                }
            }
            app.toast(app.aaActive.empty() ? "all scripts disabled" : "cleanup incomplete - caves retained");
        }
        if (!attached) ImGui::EndDisabled();
    }

    int disableIdx = -1;
    for (size_t i = 0; i < app.aaActive.size(); ++i) {
        const auto& act = app.aaActive[i];
        ImGui::PushID((int)(3000 + i));
        if (!attached) ImGui::BeginDisabled();
        if (ImGui::SmallButton("Disable")) disableIdx = (int)i;
        if (!attached) ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::SmallButton("Edit")) {
            hx::code_editor_push_undo(app.aaEditor, app.aaCode);
            import_aa_editor(app, act.source, act.name);
            app.aaStatus = "loaded active script '" + act.name +
                           "' into editor - Disable the live script first before re-Enabling";
            app.aaErr = false;
            app.toast("Disable active script before re-Enabling");
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Copy this active script's source into the editor (Disable it first before re-Enabling).");
        if (!act.allocs.empty()) {
            ImGui::SameLine();
            char caveBtn[64];
            snprintf(caveBtn, sizeof(caveBtn), "cave @ 0x%llX (%zu B)",
                     (unsigned long long)act.allocs[0].addr, act.allocs[0].size);
            if (ImGui::SmallButton(caveBtn)) {
                snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)act.allocs[0].addr);
                app.pendingTab = "Hex";
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Reveal allocated cave in Hex tab.");
        }
        ImGui::SameLine();
        ImGui::Text("%s", act.name.c_str());
        if (!act.restore.empty()) {
            ImGui::SameLine();
            std::string origHex = bytes_hex(act.restore[0].second);
            ImGui::TextDisabled("site 0x%llX (orig: %s)", (unsigned long long)act.restore[0].first, origHex.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy orig")) {
                ImGui::SetClipboardText(origHex.c_str());
                app.toast("original bytes copied");
            }
        }
        ImGui::PopID();
    }
    if (app.aaActive.empty())
        ImGui::TextDisabled("No active byte-undo records. Published cave lifetime remains owned separately.");
    if (disableIdx >= 0 && (size_t)disableIdx < app.aaActive.size()) {
        std::string error;
        if (hx::asm_disable(app.target, app.aaActive[disableIdx], &error)) {
            app.addlog("auto-asm disabled: " + app.aaActive[disableIdx].name);
            app.aaActive.erase(app.aaActive.begin() + disableIdx);
            app.toast("script disabled");
        } else {
            app.aaStatus = error;
            app.aaErr = true;
            app.addlog("auto-asm disable failed: " + error);
            app.toast("restore failed - cave retained for retry");
        }
    }

    // ── Retained code caves ──
    const auto lifetimes = app.target.exec_allocations();
    std::vector<hx::ExecAllocationStatus> retained;
    for (const auto& c : lifetimes)
        if (c.life != hx::ExecAllocationLife::Unpublished) retained.push_back(c);
    if (!retained.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("Retained code caves (%zu) - released when target exits:", retained.size());
        for (size_t ri = 0; ri < retained.size(); ++ri) {
            const auto& c = retained[ri];
            ImGui::PushID((int)(4000 + ri));
            char label[96];
            snprintf(label, sizeof(label), "0x%llX (%zu B)", (unsigned long long)c.addr, c.span);
            if (ImGui::SmallButton(label)) {
                snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)c.addr);
                app.pendingTab = "Hex";
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Open retained cave in Hex tab.");
            ImGui::SameLine();
            ImGui::TextDisabled("state=%s  session=%llu",
                                c.life == hx::ExecAllocationLife::Published ? "published" : "retired",
                                (unsigned long long)c.sessionID);
            ImGui::PopID();
        }
    }
}
