// ui_scanner.cpp — Targets panel, Scanner tab, and Hex viewer (moved verbatim
// out of app.cpp).
#include "app_patch.hpp"
#include "app_state.hpp"
#include "app_utils.hpp"
#include "app_worker.hpp"
#include "fonts.hpp"
#include "ui_struct.hpp"
#include "ui_tabs.hpp"

#include "imgui.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

// ── panels ───────────────────────────────────────────────────────────────────

void draw_targets(App& app) {
    ImGui::BeginChild("targets", ImVec2(360, 0), true);
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "TARGETS");
    ImGui::SameLine(ImGui::GetContentRegionAvail().x - 60);
    if (ImGui::SmallButton("Rescan")) app.refreshProcs();
    ImGui::Separator();

    ImGui::SetNextItemWidth(-1);
    ImGui::InputTextWithHint("##filter", "search name or PID", app.procFilter, sizeof(app.procFilter));

    std::string f = lower(app.procFilter);
    ImGui::BeginChild("proclist", ImVec2(0, -118), true);
    for (const auto& p : app.procs) {
        std::string name = w2u(p.name);
        std::string pids = std::to_string(p.pid);
        if (!f.empty() && lower(name).find(f) == std::string::npos && pids.find(f) == std::string::npos)
            continue;
        bool hasRuntime = app.runtimePids.count(p.pid) != 0;
        char label[192];
        snprintf(label, sizeof(label), "%-24s %-7u%s", name.c_str(), p.pid,
                 hasRuntime ? "  [runtime]" : "");
        if (hasRuntime)
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.24f, 0.86f, 0.52f, 1.0f));
        if (ImGui::Selectable(label, app.selectedPid == p.pid)) {
            app.selectedPid = p.pid;
            app.selectedName = name;
        }
        if (hasRuntime) ImGui::PopStyleColor();
    }
    ImGui::EndChild();

    ImGui::Separator();
    ImGui::Text("Selected: %s", app.selectedPid ? app.selectedName.c_str() : "(none)");
    bool has = app.selectedPid != 0;
    if (!has) ImGui::BeginDisabled();
    ImGui::BeginDisabled(app.scanning.load() || app.ptrScanning.load());
    if (ui_primary_button("Attach", ImVec2(110, 0))) {
        std::string err;
        bool ownedCode = !app.aaActive.empty() || !app.patches.empty();
        for (const auto& c : app.cheats) if (hx::code_cheat_owns_memory(c)) ownedCode = true;
        hx::TargetLife life = app.target.liveness(&err);
        if (life == hx::TargetLife::QueryFailed) {
            app.addlog("switch refused: current process liveness is unknown - " + err);
        } else if (life != hx::TargetLife::Exited &&
                   ((life == hx::TargetLife::Running && app.target.pid() == app.selectedPid) || ownedCode ||
                    app.watch.pending() || app.target.debugger_status().pending())) {
            app.addlog(app.target.pid() == app.selectedPid ? "already attached to this process" :
                       "disable active code patches and stop Find Writes before switching processes");
        } else if (app.ptrRevalidating.load() || app.ptrScanning.load() || app.aaRunning.load()) {
            app.addlog("switch refused: a worker is still running a scan or script - cancel it first");
        } else if (app.target.attach_custom(hx::TargetOps::win32(), app.selectedPid, err)) {
            app.staticPe.reset();
            app.addlog("attached to pid " + std::to_string(app.selectedPid) + " (" + app.selectedName + ")");
            app.attachedName = app.selectedName;
            app.modules = app.target.modules();
            app.regions = app.target.regions();
            // Annotations are per-target and keyed by module+RVA. Loading needs
            // the module list, and the helper is defined below, so mark it for
            // the Disasm tab to load on its next frame.
            app.xrefLoaded = false;
            app.xrefAutoLoad = true;
            // Any code patch from a previous process is gone with it: drop the
            // stale undo state so ticked cheats re-arm against this process.
            hx::reset_code_cheat_state(app.cheats);
            app.aaActive.clear();
            app.patches.clear();
            cancel_scalar_edit(app);
            cancel_struct_edit(app);
            health_validate_on_attach(app);
        } else {
            app.addlog("attach failed: " + err);
        }
    }
    ImGui::EndDisabled();
    if (!has) ui_disabled_tooltip("Select a process from the list above first.");
    ImGui::SameLine();
    if (app.staticPe) ImGui::BeginDisabled();
    if (ImGui::Button("Inject runtime", ImVec2(150, 0))) {
        std::string err;
        std::string loadedRuntime;
        const uint32_t pid = app.selectedPid;
        if (hx::runtime_pipe_available(pid)) {
            if (app.rt.connect(pid, err)) {
                app.addlog("runtime already active in pid " + std::to_string(pid) +
                           " - connected to existing pipe (no second inject)");
                app.toast("connected to existing runtime");
            } else {
                app.addlog("runtime pipe for pid " + std::to_string(pid) +
                           " could not be opened (" + err +
                           ") - close the standalone trainer or restart the game");
                app.toast("runtime already loaded - pipe busy");
            }
        } else if (hx::find_loaded_runtime_module(pid, loadedRuntime)) {
            app.addlog("inject refused: pid " + std::to_string(pid) +
                       " already has a runtime loaded (" + loadedRuntime +
                       ") - close the trainer or restart the game");
            app.toast("target already has a runtime loaded");
        } else if (hx::inject_dll(pid, hx::runtime_dll_path(), err)) {
            app.addlog("injected umf_runtime.dll into pid " + std::to_string(pid));
            if (app.rt.connect(pid, err)) {
                app.addlog("runtime connected (pid " + std::to_string(pid) + ")");
            }
        } else {
            app.addlog("inject failed: " + err);
        }
    }
    if (app.staticPe) ImGui::EndDisabled();
    if (app.staticPe) ui_disabled_tooltip("Static PE mode is read-only; live runtime injection is not available.");
    if (!has) ImGui::EndDisabled();

    // Static PE file mode (ADR-039): open an EXE/DLL/SYS from disk read-only.
    ImGui::BeginDisabled(app.scanning.load() || app.ptrScanning.load() || app.aaRunning.load());
    if (ImGui::Button("Open PE file...", ImVec2(-1, 0))) {
        std::string chosen = pick_file(false, L"PE Binaries (*.exe;*.dll;*.sys)\0*.exe;*.dll;*.sys\0All\0*.*\0", L"exe");
        if (!chosen.empty()) {
            bool ownedCode = !app.aaActive.empty() || !app.patches.empty();
            for (const auto& c : app.cheats) if (hx::code_cheat_owns_memory(c)) ownedCode = true;
            if (ownedCode || app.watch.pending() || app.target.debugger_status().pending()) {
                app.addlog("PE open refused: disable active code patches and stop Find Writes first");
                app.toast("disable active patches first");
            } else {
                auto img = std::make_shared<hx::PeImageInfo>();
                std::string err;
                if (!hx::load_pe_image(widen(chosen), *img, &err)) {
                    app.addlog("PE open failed: " + err);
                    app.toast("PE open failed - see Log");
                } else if (!app.target.attach_custom(hx::make_pe_target_ops(img), hx::kPeStaticPid, err)) {
                    app.addlog("PE attach failed: " + err);
                    app.toast("PE attach failed - see Log");
                } else {
                    app.staticPe = img;
                    app.attachedName = w2u(img->name) + " [PE]";
                    app.modules = app.target.modules();
                    app.regions = app.target.regions();
                    app.xrefLoaded = false;
                    app.xrefAutoLoad = true;
                    hx::reset_code_cheat_state(app.cheats);
                    app.aaActive.clear();
                    app.patches.clear();
                    cancel_scalar_edit(app);
                    cancel_struct_edit(app);
                    const uintptr_t ep = img->imageBase + img->entryPointRva;
                    snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)ep);
                    snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)img->imageBase);
                    std::string msg = "opened static PE (read-only): " + w2u(img->name) +
                                      (img->is64 ? " [PE32+]" : " [PE32]") +
                                      ", base=0x" + std::string(app.hexAddr) +
                                      ", sections=" + std::to_string(img->sections.size());
                    if (img->isClr) msg += " [.NET/CLR raw byte image]";
                    if (img->hasAuthenticode) msg += " [Authenticode signed]";
                    app.addlog(msg);
                    app.toast("opened " + w2u(img->name) + " (static PE, read-only)");
                }
            }
        }
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Open a PE32/PE32+ binary (.exe/.dll/.sys) from disk as a read-only virtual image (ADR-039).");
    if (app.staticPe) {
        ImGui::TextColored(ImVec4(0.21f, 0.88f, 0.82f, 1.0f), "STATIC PE (read-only)%s",
                           app.staticPe->isClr ? " [.NET raw]" : "");
        ImGui::SameLine();
        if (ImGui::SmallButton("Close PE")) {
            app.target.detach();
            app.staticPe.reset();
            app.selectedPid = 0;
            app.selectedName.clear();
            app.modules.clear();
            app.regions.clear();
            app.attachedName.clear();
            app.disasmLines.clear();
            app.disasmMeta.clear();
            app.disasmFuncs.clear();
            app.disasmFuncsModBase = 0;
            app.symbols.clear();
            app.refreshProcs();
            app.addlog("closed static PE file");
            app.toast("static PE closed");
        }
    }
    ImGui::EndChild();
}

void draw_scanner_tab(App& app) {
    const char* types[] = { "int8", "int16", "int32", "int64", "float", "double" };
    const char* cmps[] = { "exact", "changed", "unchanged", "increased", "decreased" };
    bool attached = app.target.attached();
    bool scanning = app.scanning.load();

    // Format the status here, on the UI thread. Worker threads only publish the
    // count, because writing the shared std::string from a worker is a heap race.
    if (app.scanJustFinished.exchange(false)) {
        app.scanStatus = std::to_string(app.scanResultCount.load()) +
                         (app.scanResultCancelled.load() ? " matches (cancelled)" : " matches");
        if (app.target.scan_truncated())
            app.scanStatus += " (CAPPED: this target is too large for a complete unknown scan - "
                              "use a typed value scan instead)";
    }

    if (app.target.scan_truncated())
        ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f),
            "This list is INCOMPLETE: the process was larger than the scan cap, so some addresses "
            "were never recorded. Narrowing it can miss the real value. Reset and use a typed "
            "(exact) First Scan, or attach to a smaller target.");

    ui_section_header("Memory Scanner", "Typed values, AOB byte signatures, and UTF-8/UTF-16 strings");
    ImGui::TextDisabled("1) type + number -> First Scan.  2) change it in the target -> pick increased/decreased -> Next Scan.  3) repeat. Right-click a result for options.");
    ImGui::Spacing();

    const char* kinds[] = { "Value", "AOB pattern", "Text string" };
    ImGui::SetNextItemWidth(130);
    ImGui::Combo("search", &app.scanKind, kinds, 3);
    ImGui::SameLine();
    ImGui::Checkbox("writable only", &app.writableOnly);

    if (app.scanKind == 0) {
        // ── classic value scan ──
        ImGui::SetNextItemWidth(120);
        ImGui::Combo("type", &app.scanType, types, 6);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(160);
        ImGui::InputText("value", app.scanValue, sizeof(app.scanValue));

        if (!attached || scanning) ImGui::BeginDisabled();
        if (ui_primary_button("First Scan", ImVec2(110, 0))) {
            if (start_first_scan(app, false))
                app.addlog("first scan started (" + std::string(types[app.scanType]) + " = " + app.scanValue + ")");
        }
        if (!attached) ui_disabled_tooltip("Attach to a process or open a static PE first.");
        ImGui::SameLine();
        if (ImGui::Button("First Scan (unknown)", ImVec2(160, 0))) {
            if (start_first_scan(app, true)) app.addlog("unknown-value first scan started");
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120);
        ImGui::Combo("##cmp", &app.scanCompare, cmps, 5);
        ImGui::SameLine();
        if (ImGui::Button("Next Scan", ImVec2(110, 0))) {
            if (start_next_scan(app)) app.addlog("next scan (" + std::string(cmps[app.scanCompare]) + ")");
        }
        ImGui::SameLine();
        if (ui_danger_button("Reset")) {
            app.target.clear_scan();
            app.scanStatus = "cleared";
            app.hasScanned = false;
        }
        if (!attached || scanning) ImGui::EndDisabled();

        // ── Auto-Track ────────────────────────────────────────────────────────
        // Start an unknown scan, then narrow with the buttons or Ctrl+F5/F6/F7
        // while playing. Same certified scan path; nothing here auto-writes.
        ImGui::Spacing();
        if (!attached) ImGui::BeginDisabled();
        if (!app.autoTrackArmed) {
            ImGui::Checkbox("search inside the target module only", &app.autoTrackMainModule);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Leave unticked for almost all targets: values are kept\n"
                                  "in heap memory, which is outside the module. Ticking it limits\n"
                                  "the search to the target's .exe module, for values stored there.");
            ImGui::SameLine();
            if (ImGui::Button("Start Auto-Track (unknown value)")) autotrack_start(app);
        } else {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.20f, 0.55f, 0.33f, 1.0f));
            if (ImGui::Button("Decreased (Ctrl+F5)")) autotrack_step(app, 0);
            ImGui::PopStyleColor();
            ImGui::SameLine();
            if (ImGui::Button("Increased (Ctrl+F6)")) autotrack_step(app, 1);
            ImGui::SameLine();
            if (ImGui::Button("Unchanged (Ctrl+F7)")) autotrack_step(app, 2);
            ImGui::SameLine();
            if (ImGui::Button("Stop Auto-Track")) autotrack_stop(app);
        }
        if (!attached) ImGui::EndDisabled();
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Find a value without knowing its type: start, then press the\n"
                              "matching button (or hotkey) after each change in the target.\n"
                              "Finish by clicking a result -> Add to Trainer, so you confirm it.");
        if (app.autoTrackArmed)
            ImGui::TextDisabled("Auto-Track: play, then Ctrl+F5 when it drops, Ctrl+F6 when it rises, "
                                "Ctrl+F7 when unchanged.");
    } else if (app.scanKind == 1) {
        // ── AOB / byte-pattern scan ──
        ImGui::SetNextItemWidth(-120);
        ImGui::InputTextWithHint("pattern", "48 8B ?? C3 90  (hex bytes, ?? = wildcard)", app.aobText, sizeof(app.aobText));
        if (!attached || scanning) ImGui::BeginDisabled();
        ImGui::SameLine();
        if (ui_primary_button("Scan AOB", ImVec2(100, 0))) start_aob_scan(app);
        ImGui::SameLine();
        if (ui_danger_button("Reset##aob")) { app.target.clear_scan(); app.scanStatus = "cleared"; }
        if (!attached || scanning) ImGui::EndDisabled();
        ImGui::TextDisabled("Finds a byte signature. Survives target restarts/updates better than a raw address; great for Lua AOB cheats.");
    } else {
        // ── text / string scan ──
        ImGui::SetNextItemWidth(-200);
        ImGui::InputTextWithHint("text", "text to find in memory", app.strText, sizeof(app.strText));
        ImGui::SameLine();
        ImGui::Checkbox("UTF-16", &app.strUtf16);
        if (!attached || scanning) ImGui::BeginDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Scan text", ImVec2(100, 0))) start_string_scan(app);
        ImGui::SameLine();
        if (ImGui::Button("Reset##str")) { app.target.clear_scan(); app.scanStatus = "cleared"; }
        if (!attached || scanning) ImGui::EndDisabled();
        ImGui::TextDisabled("ASCII by default; tick UTF-16 for wide strings (most Windows apps/games).");
    }

    ImGui::Separator();

    scanning = app.scanning.load();
    if (scanning) {
        ImGui::Text("Scanning... (window stays responsive)");
        ImGui::ProgressBar(app.scanProgress.load(), ImVec2(-1, 0));
        if (ImGui::Button("Cancel scan")) app.scanCancel = true;
        return;   // don't touch results while the worker owns them
    }

    ImGui::Text("Results: %s", app.scanStatus.c_str());

    ImGui::SetNextItemWidth(160);
    ImGui::InputText("new value", app.setValue, sizeof(app.setValue));
    ImGui::SameLine();
    size_t resultCount = app.target.result_count();
    bool noResults = resultCount == 0;
    if (!attached || noResults) ImGui::BeginDisabled();
    if (ImGui::Button("Apply to all results")) {
        auto all = app.target.results_snapshot(resultCount);
        size_t successes = 0, failures = 0;
        std::string error;
        if (!write_scalar_batch(app.target, all, scanTypeOf(app.scanType), app.setValue,
                                successes, failures, &error))
            app.addlog("bulk value write failed before writing any addresses: " + error);
        else
            app.addlog("bulk value write: " + std::to_string(successes) + " succeeded, " +
                       std::to_string(failures) + " failed" + (failures ? " - " + error : ""));
    }
    if (!attached || noResults) ImGui::EndDisabled();
    ImGui::TextDisabled("Writes go straight into the target (no trainer needed): a row's [Set] pokes the 'new value' into that one address; right-click -> Edit value to type a value; [Apply to all] writes every result.");

    ImGui::BeginChild("results", ImVec2(0, 0), true);
    // Paging: a scan can return millions of hits. Showing only the first 500
    // silently hid the rest, which looked like the scanner had lost results.
    const size_t kPageSize = 500;
    size_t total = app.target.result_count();
    size_t pages = total ? (total + kPageSize - 1) / kPageSize : 1;
    if (app.scanPage >= pages) app.scanPage = pages - 1;
    if (total > kPageSize) {
        if (ImGui::SmallButton("<< first")) app.scanPage = 0;
        ImGui::SameLine();
        if (ImGui::SmallButton("< prev") && app.scanPage > 0) app.scanPage--;
        ImGui::SameLine();
        ImGui::Text("page %zu / %zu", app.scanPage + 1, pages);
        ImGui::SameLine();
        if (ImGui::SmallButton("next >") && app.scanPage + 1 < pages) app.scanPage++;
        ImGui::SameLine();
        if (ImGui::SmallButton("last >>")) app.scanPage = pages - 1;
        ImGui::SameLine();
        ImGui::TextDisabled("(%zu results, %zu per page)", total, kPageSize);
        ImGui::Separator();
    }
    if (ImGui::BeginTable("res", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Address");
        ImGui::TableSetupColumn("Value (live)");
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthFixed, 130);
        ImGui::TableHeadersRow();
        // Iterate a private copy: the worker thread may rewrite the live
        // result set at any time, so never hold a reference into it.
        std::vector<uintptr_t> res = app.target.results_page(app.scanPage * kPageSize, kPageSize);
        size_t shown = res.size();
        for (size_t i = 0; i < shown; ++i) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            char a[32];
            snprintf(a, sizeof(a), "%016llX", (unsigned long long)res[i]);
            if (ImGui::Selectable(a, false, ImGuiSelectableFlags_SpanAllColumns)) {
                snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)res[i]);
                snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)res[i]);
                snprintf(app.ptrAddr, sizeof(app.ptrAddr), "%llX", (unsigned long long)res[i]);
            }
            if (ImGui::BeginPopupContextItem()) {
                if (ImGui::MenuItem("Add to Trainer")) add_cheat_from(app, res[i], app.scanType);
                if (ImGui::MenuItem("Add to Watch")) {
                    hx::Cheat w;
                    w.addr = res[i];
                    w.type = app.scanType;
                    snprintf(w.label, sizeof(w.label), "watch %zu", app.watches.size() + 1);
                    app.watches.push_back(w);
                }
                if (ImGui::MenuItem("Edit value (write live)")) {
                    open_scalar_edit(app, res[i], scanTypeOf(app.scanType));
                }
                if (ImGui::MenuItem("Browse in Hex")) { snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)res[i]); app.pendingTab = "Hex"; }
                if (ImGui::MenuItem("Disassemble")) { snprintf(app.disasmAddr, sizeof(app.disasmAddr), "%llX", (unsigned long long)res[i]); app.pendingTab = "Disasm"; }
                if (ImGui::MenuItem("Pointer scan")) { snprintf(app.ptrAddr, sizeof(app.ptrAddr), "%llX", (unsigned long long)res[i]); app.pendingTab = "Pointer Scan"; }
                if (ImGui::MenuItem("Copy address")) ImGui::SetClipboardText(a);
                ImGui::EndPopup();
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(fmtValueAt(app.target, res[i], scanTypeOf(app.scanType)).c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::PushID((int)(app.scanPage * kPageSize + i));
            if (ImGui::SmallButton("Set")) {
                writeTyped(app, res[i], scanTypeOf(app.scanType), app.setValue);
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("+cheat")) add_cheat_from(app, res[i], app.scanType);
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (resultCount > shown)
            ImGui::TextDisabled("... %zu more (showing first %zu). Narrow further with Next Scan.", resultCount - shown, shown);
    }
    ImGui::EndChild();

    // Live single-address poke (right-click a result -> Edit value). This writes
    // straight into the running game so you can test a value with no trainer.
    if (app.wantEditPopup) { ImGui::OpenPopup("poke_value"); app.wantEditPopup = false; }
    if (ImGui::BeginPopup("poke_value")) {
        if (!app.editAddr) ImGui::CloseCurrentPopup();
        else {
            ImGui::Text("Write live to %016llX", (unsigned long long)app.editAddr);
            ImGui::SetNextItemWidth(180);
            bool enter = ImGui::InputText("value", app.editBuf, sizeof(app.editBuf),
                                          ImGuiInputTextFlags_EnterReturnsTrue);
            if (ImGui::Button("Write") || enter) {
                if (write_scalar_edit(app)) ImGui::CloseCurrentPopup();
            }
            ImGui::SameLine();
            if (ImGui::Button("Close")) { cancel_scalar_edit(app); ImGui::CloseCurrentPopup(); }
        }
        ImGui::EndPopup();
    }
}

// Interpret the bytes at an address as every common type at once. This is the
// fastest way to tell a stable value (health/ammo) from one that updates every
// frame (position, timers, RNG): watch which row stops changing when you act.
static void draw_data_inspector(uintptr_t base, const uint8_t* b) {
    if (ImGui::BeginTable("inspect", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders)) {
        ImGui::TableSetupColumn("int8");
        ImGui::TableSetupColumn("int16");
        ImGui::TableSetupColumn("int32");
        ImGui::TableSetupColumn("int64");
        ImGui::TableHeadersRow();
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0); ImGui::Text("%d", *(int8_t*)b);
        ImGui::TableSetColumnIndex(1); ImGui::Text("%d", *(int16_t*)b);
        ImGui::TableSetColumnIndex(2); ImGui::Text("%d", *(int32_t*)b);
        ImGui::TableSetColumnIndex(3); ImGui::Text("%lld", (long long)*(int64_t*)b);
        ImGui::EndTable();
    }
    ImGui::Text("uint32 %u    float %.4f    double %.6f    ptr %016llX",
                *(uint32_t*)b, *(float*)b, *(double*)b, (unsigned long long)*(uintptr_t*)b);
    (void)base;
}

void draw_hex_tab(App& app) {
    bool attached = app.target.attached();
    ImGui::SetNextItemWidth(240);
    const bool addrEnter = ImGui::InputTextWithHint("##addr", "address | module+offset", app.hexAddr,
                                                    sizeof(app.hexAddr), ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine();
    std::string resolveErr;
    uintptr_t base = resolve_addr_input(app, app.hexAddr, &resolveErr);
    auto set_base = [&](uintptr_t b) {
        snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)b);
        app.hexHasPrev = false;
        app.hexStatus.clear();
    };
    if (!attached) ImGui::BeginDisabled();
    if (ImGui::Button("Go") || addrEnter) {
        std::string perr;
        uintptr_t resolved = resolve_addr_input(app, app.hexAddr, &perr);
        if (!resolved) {
            app.hexStatus = perr.empty() ? "invalid address or module+offset" : perr;
            app.addlog("hex: " + app.hexStatus + ": " + std::string(app.hexAddr));
        } else {
            base = resolved;
            app.hexHasPrev = false;
            app.hexStatus.clear();
        }
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Accepts hex addresses (0x...) and module+offset (e.g. re3.exe+CD41E1).");
    ImGui::SameLine();
    ImGui::Checkbox("Live", &app.hexAuto);
    ImGui::SameLine();
    const char* sizes[] = { "256 B", "512 B", "1 KB", "2 KB", "4 KB" };
    int si = app.hexBytes <= 256 ? 0 : app.hexBytes <= 512 ? 1 : app.hexBytes <= 1024 ? 2 : app.hexBytes <= 2048 ? 3 : 4;
    ImGui::SetNextItemWidth(80);
    if (ImGui::Combo("##size", &si, sizes, 5)) {
        static const int szv[5] = { 256, 512, 1024, 2048, 4096 };
        app.hexBytes = szv[si];
    }
    ImGui::SameLine();
    if (ImGui::ArrowButton("##pgup", ImGuiDir_Up)) set_base(base >= (uintptr_t)app.hexBytes ? base - app.hexBytes : 0);
    ImGui::SameLine();
    if (ImGui::ArrowButton("##pgdn", ImGuiDir_Down)) set_base(base + app.hexBytes);
    if (!attached) ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled("wheel/arrows page; Live flashes changed bytes red");
    if (!app.hexStatus.empty())
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.35f, 1.0f), "Hex: %s", app.hexStatus.c_str());

    int rows = app.hexBytes / 16;
    if (rows > 256) rows = 256;

    // Robust per-row read: a row that straddles an unmapped page just shows '??'
    // instead of failing the whole view (so paging past region ends is safe).
    app.hexValid = false;
    if (attached && base) {
        if (app.hexHasPrev) memcpy(app.hexPrev, app.hexBuf, sizeof(app.hexBuf));
        for (int r = 0; r < rows; ++r) {
            bool ok = app.target.read(base + r * 16, app.hexBuf + r * 16, 16);
            app.hexRowOk[r] = ok;
            if (!ok) memset(app.hexBuf + r * 16, 0, 16);
            if (ok) app.hexValid = true;
        }
        app.hexHasPrev = true;
    }

    ImGui::Separator();
    if (app.hexValid) {
        draw_data_inspector(base, app.hexBuf);
        if (app.hexSel >= 0 && app.hexSel < app.hexBytes) {
            ImGui::SetNextItemWidth(60);
            ImGui::InputText("##edb", app.hexEditByte, sizeof(app.hexEditByte), ImGuiInputTextFlags_CharsHexadecimal);
            ImGui::SameLine();
            if (ImGui::Button(app.staticPe ? "Stage PE byte" : "Write byte")) {
                uint8_t v = (uint8_t)strtoul(app.hexEditByte, nullptr, 16);
                if (app.staticPe) {
                    std::string perr;
                    if (hx::stage_pe_patch(*app.staticPe, base + app.hexSel, {v}, "Hex byte edit", &perr)) {
                        app.hexBuf[app.hexSel] = v;
                        app.toast("PE byte staged (source file untouched)");
                    } else {
                        app.hexStatus = perr;
                    }
                } else if (app.target.write(base + app.hexSel, &v, 1)) {
                    app.hexBuf[app.hexSel] = v;
                    app.toast("byte written");
                }
            }
            ImGui::SameLine();
            ImGui::TextDisabled("editing +%X (%016llX)", app.hexSel, (unsigned long long)(base + app.hexSel));
        } else {
            ImGui::TextDisabled("Click any byte below to edit it; right-click to copy as hex or C array.");
        }
        if (app.staticPe) {
            ImGui::TextColored(ImVec4(0.21f, 0.88f, 0.82f, 1.0f), "Static PE staged patches: %zu",
                               app.staticPe->stagedPatches.size());
            ImGui::SameLine();
            // Capture empty state once so clicking Undo last/all on the final
            // patch never creates an unbalanced BeginDisabled/EndDisabled (BUG F2).
            const bool noStaged = app.staticPe->stagedPatches.empty();
            if (noStaged) ImGui::BeginDisabled();
            if (ImGui::SmallButton("Undo last")) {
                hx::undo_last_pe_patch(*app.staticPe);
                app.toast("last PE patch undone");
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Undo all")) {
                hx::undo_all_pe_patches(*app.staticPe);
                app.toast("all PE patches undone");
            }
            ImGui::SameLine();
            auto run_save_patched_pe = [&]() {
                std::wstring stem = app.staticPe->name;
                size_t dot = stem.find_last_of(L'.');
                std::wstring defName = dot != std::wstring::npos
                    ? stem.substr(0, dot) + L".patched" + stem.substr(dot)
                    : stem + L".patched.exe";
                std::string dest = pick_file(true, L"PE Binaries (*.exe;*.dll)\0*.exe;*.dll\0All\0*.*\0", L"exe", defName.c_str());
                if (!dest.empty()) {
                    uint32_t oldSum = 0, newSum = 0;
                    bool signedWarn = false;
                    std::string serr;
                    if (hx::save_patched_pe_copy(*app.staticPe, widen(dest), &oldSum, &newSum, &signedWarn, &serr)) {
                        char msg[320];
                        snprintf(msg, sizeof(msg), "saved patched PE copy: %s (CheckSum 0x%08X -> 0x%08X)%s",
                                 dest.c_str(), oldSum, newSum,
                                 signedWarn ? " [WARNING: Authenticode signature invalidated]" : "");
                        app.addlog(msg);
                        app.toast(signedWarn ? "saved patched PE (Authenticode invalidated)" : "saved patched PE copy");
                    } else {
                        app.addlog("save patched PE refused: " + serr);
                        app.toast(serr);
                    }
                }
            };
            if (ImGui::SmallButton("Save Patched Copy As...")) {
                if (app.staticPe->hasAuthenticode) {
                    ImGui::OpenPopup("Authenticode Signature Warning##pe_auth_warn");
                } else {
                    run_save_patched_pe();
                }
            }
            if (noStaged) ImGui::EndDisabled();
            if (ImGui::BeginPopupModal("Authenticode Signature Warning##pe_auth_warn", nullptr,
                                       ImGuiWindowFlags_AlwaysAutoResize)) {
                ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "Digital signature will be invalidated");
                ImGui::Separator();
                ImGui::PushTextWrapPos(ImGui::GetCursorPos().x + 420.0f);
                ImGui::TextUnformatted("This file is digitally signed (Authenticode / Windows catalog). "
                                       "Saving a patched copy will invalidate its digital signature.");
                ImGui::Spacing();
                ImGui::TextDisabled("The original file on disk is never modified; only the new copy will be written.");
                ImGui::PopTextWrapPos();
                ImGui::Spacing();
                ImGui::Separator();
                if (ImGui::Button("Cancel", ImVec2(110, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) {
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ui_primary_button("Save Patched Copy", ImVec2(160, 0))) {
                    ImGui::CloseCurrentPopup();
                    run_save_patched_pe();
                }
                ImGui::EndPopup();
            }
            if (app.staticPe->hasAuthenticode) {
                ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f),
                                   "Warning: binary carries an Authenticode signature - patching invalidates it.");
            }
        }
        // Inline search in current hex buffer (hex bytes or ASCII).
        static char hexFind[128] = "";
        static bool hexFindAscii = false;
        ImGui::SetNextItemWidth(200);
        ImGui::InputTextWithHint("##hexfind", hexFindAscii ? "search ASCII..." : "search hex (e.g. 89 41 20)",
                                 hexFind, sizeof(hexFind));
        ImGui::SameLine();
        ImGui::Checkbox("ASCII##hfa", &hexFindAscii);
        ImGui::SameLine();
        if (ImGui::SmallButton("Find next") && hexFind[0]) {
            std::vector<uint8_t> needle;
            if (hexFindAscii) {
                for (const char* p = hexFind; *p; ++p) needle.push_back((uint8_t)*p);
            } else {
                const char* p = hexFind;
                while (*p) {
                    while (*p == ' ' || *p == '\t' || *p == ',') ++p;
                    if (!*p) break;
                    char* end = nullptr;
                    unsigned long v = strtoul(p, &end, 16);
                    if (end == p) break;
                    needle.push_back((uint8_t)(v & 0xFF));
                    p = end;
                }
            }
            if (!needle.empty() && (int)needle.size() <= app.hexBytes) {
                int start = (app.hexSel >= 0 && app.hexSel + 1 < app.hexBytes) ? app.hexSel + 1 : 0;
                int found = -1;
                for (int pass = 0; pass < 2 && found < 0; ++pass) {
                    int lo = pass == 0 ? start : 0;
                    int hi = pass == 0 ? app.hexBytes - (int)needle.size() : (std::min)(start, app.hexBytes - (int)needle.size());
                    for (int pos = lo; pos <= hi; ++pos) {
                        if (memcmp(app.hexBuf + pos, needle.data(), needle.size()) == 0) {
                            found = pos;
                            break;
                        }
                    }
                }
                if (found >= 0) {
                    app.hexSel = found;
                    snprintf(app.hexEditByte, sizeof(app.hexEditByte), "%02X", app.hexBuf[found]);
                    app.hexStatus.clear();
                } else {
                    app.hexStatus = "pattern not found in current hex window";
                }
            }
        }
        ImGui::Separator();
    }

    ImGui::BeginChild("hexdump", ImVec2(0, 0), true);
    // Mouse wheel pages through memory when hovering the dump.
    if (attached && ImGui::IsWindowHovered()) {
        float w = ImGui::GetIO().MouseWheel;
        if (w != 0) {
            int delta = (int)(-w) * 16 * 3;   // 3 rows per notch
            uintptr_t nb = (delta < 0 && base < (uintptr_t)(-delta)) ? 0 : base + delta;
            set_base(nb);
        }
    }
    hx::push_code_font();
    if (app.hexValid) {
        const ImVec4 white(0.85f, 0.86f, 0.9f, 1.0f);
        const ImVec4 red(1.0f, 0.33f, 0.33f, 1.0f);
        const ImVec4 dim(0.5f, 0.52f, 0.58f, 1.0f);
        for (int row = 0; row < rows; ++row) {
            int off = row * 16;
            ImGui::TextColored(dim, "%016llX ", (unsigned long long)(base + off));
            if (!app.hexRowOk[row]) {
                ImGui::SameLine(0, 6);
                ImGui::TextColored(dim, "?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ?? ??   (unmapped)");
                continue;
            }
            for (int i = 0; i < 16; ++i) {
                ImGui::SameLine(0, 6);
                int idx = off + i;
                uint8_t byte = app.hexBuf[idx];
                bool changed = app.hexHasPrev && byte != app.hexPrev[idx];
                char bb[4];
                snprintf(bb, sizeof(bb), "%02X", byte);
                ImGui::PushID(idx);
                ImGui::PushStyleColor(ImGuiCol_Text, changed ? red : white);
                if (ImGui::Selectable(bb, app.hexSel == idx, 0, ImVec2(19, 0))) {
                    app.hexSel = idx;
                    snprintf(app.hexEditByte, sizeof(app.hexEditByte), "%02X", byte);
                }
                if (ImGui::BeginPopupContextItem("##hexctx")) {
                    auto fmt_hex_range = [&](int start, int count) {
                        std::string out;
                        char b[4];
                        for (int k = 0; k < count && start + k < app.hexBytes; ++k) {
                            if (k) out += ' ';
                            snprintf(b, sizeof(b), "%02X", app.hexBuf[start + k]);
                            out += b;
                        }
                        return out;
                    };
                    auto fmt_c_array = [&](int start, int count) {
                        std::string out = "const uint8_t bytes[] = { ";
                        char b[8];
                        for (int k = 0; k < count && start + k < app.hexBytes; ++k) {
                            if (k) out += ", ";
                            snprintf(b, sizeof(b), "0x%02X", app.hexBuf[start + k]);
                            out += b;
                        }
                        out += " };";
                        return out;
                    };
                    if (ImGui::MenuItem("Copy address")) {
                        char ab[32];
                        snprintf(ab, sizeof(ab), "%016llX", (unsigned long long)(base + idx));
                        ImGui::SetClipboardText(ab);
                        app.toast("address copied");
                    }
                    if (ImGui::MenuItem("Copy 16-byte row as hex")) {
                        ImGui::SetClipboardText(fmt_hex_range(off, 16).c_str());
                        app.toast("row copied as hex");
                    }
                    if (ImGui::MenuItem("Copy 16-byte row as C array")) {
                        ImGui::SetClipboardText(fmt_c_array(off, 16).c_str());
                        app.toast("row copied as C array");
                    }
                    if (ImGui::MenuItem("Copy entire view as hex")) {
                        ImGui::SetClipboardText(fmt_hex_range(0, app.hexBytes).c_str());
                        app.toast("hex view copied");
                    }
                    if (ImGui::MenuItem("Copy entire view as C array")) {
                        ImGui::SetClipboardText(fmt_c_array(0, app.hexBytes).c_str());
                        app.toast("hex view copied as C array");
                    }
                    ImGui::EndPopup();
                }
                ImGui::PopStyleColor();
                ImGui::PopID();
            }
            ImGui::SameLine(0, 12);
            char ascii[17];
            for (int i = 0; i < 16; ++i) {
                uint8_t ch = app.hexBuf[off + i];
                ascii[i] = (ch >= 32 && ch < 127) ? (char)ch : '.';
            }
            ascii[16] = 0;
            ImGui::TextColored(dim, "%s", ascii);
        }
    } else {
        ui_empty_state("No memory region loaded",
                       "Enter an address or module+offset above and press Go (attach a target first). "
                       "Tip: click a Scanner result to fill this. Find bytes/strings on the Scanner tab (AOB / Text).");
    }
    hx::pop_code_font();
    ImGui::EndChild();
}
