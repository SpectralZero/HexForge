// ui_autoasm.cpp — Auto Asm tab (moved verbatim out of app.cpp).
#include "app_patch.hpp"
#include "app_state.hpp"
#include "app_utils.hpp"
#include "fonts.hpp"
#include "ui_tabs.hpp"

#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <new>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
// ── Auto Assembler tab: code caves + script-driven code patches ─────────────
void draw_autoasm_tab(App& app) {
    const bool attached = app.target.attached();
    const ImVec4 accent = accent_color(app.accent);

    ImGui::TextWrapped(
        "Allocate a code cave, redirect target code into it, run your own instructions, then jump "
        "back. This is how real trainers make \"all weapons\" / \"unlimited\" cheats: they change "
        "the code, not one value. Disable restores the original bytes and frees the cave.");
    if (!attached)
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.35f, 1), "Attach to a process first (left panel).");

    // Neither a 32-bit target nor a failed architecture query permits x64 code.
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

    ImGui::SetNextItemWidth(200);
    ImGui::InputTextWithHint("##aaname", "script name", app.aaName, sizeof(app.aaName));
    ImGui::SameLine();
    if (ImGui::Button("Load")) {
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
                app.aaStatus = "loaded " + p;
            }
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Save")) {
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
    if (ImGui::Button("Clear")) { app.aaCode[0] = 0; app.aaNotes.clear(); }

    hx::push_code_font();
    ImGui::InputTextMultiline("##aacode", app.aaCode, sizeof(app.aaCode), ImVec2(-1, 270),
                              ImGuiInputTextFlags_AllowTabInput);
    hx::pop_code_font();
    ImGui::Checkbox("Expert: admit a decoded, stack-balanced cave body", &app.aaExpert);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Allows flag writes, calls and internal branches when the body\n"
                          "still decodes fully, keeps RSP balanced and ends on the exact\n"
                          "continuation. RIP-relative operands and unbalanced bodies stay refused.");
    ImGui::SameLine();
    ImGui::TextDisabled("default: the proven leaf body only");

    // Launch the script on a worker. A large module AOB scan runs here, not on the
    // UI thread, and can be cancelled. The UI polls and publishes when it finishes.
    auto run_script = [&](bool dry) {
        if (app.aaRunning.load()) return;
        if (app.aaThread.joinable()) app.aaThread.join();
        // Everything the worker needs is copied on the UI thread.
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

    // Publish a finished worker on the UI thread.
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

    // Evaluate the disabled condition ONCE. Reading app.aaRunning twice is a bug:
    // the worker can finish between BeginDisabled and EndDisabled, so the second
    // read is false and ImGui::EndDisabled() runs with nothing on its stack
    // ("Calling EndDisabled() too many times!").
    const bool scriptBusy = !canRun || app.aaRunning.load();
    if (scriptBusy) ImGui::BeginDisabled();
    if (ImGui::Button("Enable (apply)")) run_script(false);
    ImGui::SameLine();
    if (ImGui::Button("Check (no writes)")) run_script(true);
    if (scriptBusy) ImGui::EndDisabled();
    if (app.aaRunning.load()) {
        ImGui::SameLine();
        ImGui::ProgressBar(app.aaProgress.load(), ImVec2(160, 0));
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) app.aaCancel = true;
    }
    ImGui::Spacing();
    // The pipeline's last step: a cave script becomes a real trainer cheat, so
    // it can be hotkeyed, saved to .hexforge, and shipped in an exported .exe.
    if (ImGui::Button("Add to Trainer", ImVec2(132, 0))) {
        hx::Cheat c;
        std::string_view source, name;
        if (!ui_buffer_text(app.aaCode, sizeof(app.aaCode), source) ||
            !ui_buffer_text(app.aaName, sizeof(app.aaName), name) || !fits_ui_text(name, sizeof(c.label))) {
            app.addlog("script Trainer conversion failed: source/name must be terminated and the label must fit 47 bytes");
        } else {
            c.kind = 2;
            c.script.assign(source);
            copy_ui_text(c.label, name);
            snprintf(c.value, sizeof(c.value), "script");
            c.mode = 0;
            c.freeze = false;
            app.cheats.push_back(std::move(c));
            app.gotoTrainer = true;
            app.hotkeysDirty = true;
            app.toast("script added to Trainer");
            app.addlog("auto-asm script added to the trainer table: " + std::string(name));
        }
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Turns this script into a trainer cheat (hotkey + Export Trainer).\n"
                          "It re-applies itself every session, so it survives target restarts.");
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("Check validates caves/labels/encodings without touching the target.");
    ImGui::PopStyleColor();

    if (!app.aaStatus.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, app.aaErr ? ImVec4(1.0f, 0.42f, 0.42f, 1) : ImVec4(0.35f, 0.9f, 0.55f, 1));
        ImGui::TextWrapped("%s", app.aaStatus.c_str());
        ImGui::PopStyleColor();
        if (app.aaErr && app.aaErrLine > 0) ImGui::TextDisabled("(line %d)", app.aaErrLine);
    }

    if (!app.aaNotes.empty()) {
        ImGui::BeginChild("aanotes", ImVec2(0, 92), true);
        for (const auto& n : app.aaNotes) ImGui::TextUnformatted(n.c_str());
        ImGui::EndChild();
    }

    // ── active scripts ──
    ImGui::Separator();
    const auto lifetimes = app.target.exec_allocations();
    const size_t retained = (size_t)std::count_if(lifetimes.begin(), lifetimes.end(), [](const auto& cave) {
        return cave.life != hx::ExecAllocationLife::Unpublished;
    });
    if (retained) {
        ImGui::TextDisabled("Retained code caves: %zu. Published memory stays owned until target exit.", retained);
        ImGui::TextDisabled("Disable restores entries, not saved code references. Switching/closing can wait for exit.");
    }
    ImGui::TextColored(accent, "Active scripts (%zu)", app.aaActive.size());
    if (!app.aaActive.empty()) {
        ImGui::SameLine();
        if (!attached) ImGui::BeginDisabled();
        if (ImGui::SmallButton("Disable all")) {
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
        ImGui::PushID((int)(3000 + i));
        if (!attached) ImGui::BeginDisabled();
        if (ImGui::SmallButton("Disable")) disableIdx = (int)i;
        if (!attached) ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::Text("%s", app.aaActive[i].name.c_str());
        ImGui::SameLine();
        ImGui::TextDisabled("(%zu patch%s, %zu cave%s)",
                            app.aaActive[i].restore.size(),
                            app.aaActive[i].restore.size() == 1 ? "" : "es",
                            app.aaActive[i].allocs.size(),
                            app.aaActive[i].allocs.size() == 1 ? "" : "s");
        if (ImGui::IsItemHovered() && !app.aaActive[i].notes.empty()) {
            ImGui::BeginTooltip();
            for (const auto& n : app.aaActive[i].notes) ImGui::TextUnformatted(n.c_str());
            ImGui::EndTooltip();
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Edit")) {
            import_aa_editor(app, app.aaActive[i].source, app.aaActive[i].name);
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

    // ── reference ──
    ImGui::Separator();
    if (ImGui::CollapsingHeader("Syntax reference")) {
        ImGui::TextWrapped(
            "Directives:\n"
            "  alloc(name, size, nearAddress)   reserve a code cave (near = keep it in jmp range)\n"
            "  label(name)                      declare a label; 'name:' later sets its address\n"
            "  define(name, value)              a named constant (value may use + - * /)\n"
            "  registersymbol/dealloc            bookkeeping only (Disable is automatic)\n"
            "  assert/aobscanmodule/...          unsupported directives are refused\n"
            "\n"
            "Addresses / origins:\n"
            "  \"game.exe\"+1A2B3C:               write at a module offset (survives restarts)\n"
            "  0x7FF6A1B2C3D4:                  write at a raw address\n"
            "  newmem:                          continue writing inside that cave\n"
            "\n"
            "Numbers: instruction values are decimal (999), memory offsets are hex ([rcx+14]).\n"
            "Use 0x.. anywhere to be explicit. (float)100 / (double)100 give IEEE-754 bits.\n"
            "\n"
            "pushad / popad   save and restore everything a cave can clobber (rax, rcx, rdx,\n"
            "                 r8-r11, flags, xmm0-5). Wrap your cave logic in them whenever it\n"
            "                 does more than one simple store - otherwise you may corrupt a\n"
            "                 register the target still needs.\n"
            "\n"
            "Instructions: mov, lea, add, sub, and, or, xor, cmp, test, inc, dec, neg, not,\n"
            "shl/shr/sar/rol/ror (by imm or cl), imul (1/2/3 operand), mul, div, idiv, cmovcc,\n"
            "push, pop, jmp, call, j<cc>, jmpabs (14-byte absolute), movzx, movsx, movsxd,\n"
            "nop, ret, int3, leave, cdq, cqo, pushfq, popfq,\n"
            "movss/movsd/movaps/movups, addss/subss/mulss/divss (+sd), comiss/ucomiss,\n"
            "and raw data: db / dw / dd / dq (hex by default, e.g. db 29 41 40).");
        ImGui::TextDisabled("Unsupported forms are reported with the line number instead of writing wrong bytes.");
        ImGui::TextDisabled("Not supported: rep string ops, x87, AVX, and RIP-relative operands ([rip+X]) -");
        ImGui::TextDisabled("load the absolute address into a register instead.");
    }

    if (!app.aaActive.empty())
        ImGui::TextDisabled("Note: closing Hexforge leaves active patches in the target (by design). "
                            "Disable them first to restore the original code.");
}
