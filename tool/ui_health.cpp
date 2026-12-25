// ui_health.cpp — Trainer Health UI and version-record helpers (ADR-032).
// The Health column validates cheats against the live target; the detail
// popup shows old AOB/bytes/new bytes/diff offset/suggested AOB and only
// updates or disables a cheat after an explicit click.
#include "app_state.hpp"
#include "aob_migrator.hpp"
#include "app_utils.hpp"
#include "cheat_health.hpp"
#include "ui_tabs.hpp"

#include "imgui.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

using hx::Cheat;

namespace {

const char* health_glyph(hx::CheatHealth h) {
    switch (h) {
        case hx::CheatHealth::Healthy: return "OK";
        case hx::CheatHealth::Changed: return "Changed";
        case hx::CheatHealth::Broken: return "Broken";
        case hx::CheatHealth::Paused: return "Paused";
        case hx::CheatHealth::Unknown: return "?";
    }
    return "?";
}

ImVec4 health_color(hx::CheatHealth h) {
    switch (h) {
        case hx::CheatHealth::Healthy: return ImVec4(0.24f, 0.86f, 0.52f, 1);
        case hx::CheatHealth::Changed: return ImVec4(1.0f, 0.71f, 0.33f, 1);
        case hx::CheatHealth::Broken: return ImVec4(1.0f, 0.4f, 0.4f, 1);
        case hx::CheatHealth::Paused: return ImVec4(0.6f, 0.65f, 0.75f, 1);
        case hx::CheatHealth::Unknown: return ImVec4(0.75f, 0.75f, 0.8f, 1);
    }
    return ImVec4(0.75f, 0.75f, 0.8f, 1);
}

} // namespace

void health_validate_all(App& app) {
    if (!app.target.attached()) {
        app.addlog("health: attach to a target first");
        app.toast("attach to a target first");
        return;
    }
    hx::TrainerDoc doc;
    doc.cheats = app.cheats;
    auto summary = hx::validate_trainer_health(app.target, doc);
    app.healthReports = summary.reports;
    app.healthBuildChanged = summary.moduleBuildChanged;
    app.healthRecordedStamp = summary.recordedTimeDateStamp;
    app.healthLiveStamp = summary.liveTimeDateStamp;
    app.healthValidated = true;
    size_t healthy = 0, changed = 0, broken = 0, paused = 0, unknown = 0;
    for (const auto& r : summary.reports) {
        switch (r.health) {
            case hx::CheatHealth::Healthy: ++healthy; break;
            case hx::CheatHealth::Changed: ++changed; break;
            case hx::CheatHealth::Broken: ++broken; break;
            case hx::CheatHealth::Paused: ++paused; break;
            case hx::CheatHealth::Unknown: ++unknown; break;
        }
    }
    char msg[256];
    snprintf(msg, sizeof(msg), "health: %zu healthy, %zu changed, %zu broken, %zu paused, %zu unknown",
             healthy, changed, broken, paused, unknown);
    app.addlog(msg);
    app.toast("health: " + std::to_string(changed + broken) + " cheat(s) need attention");
    for (size_t i = 0; i < summary.reports.size(); ++i) {
        const auto& r = summary.reports[i];
        if (r.health == hx::CheatHealth::Changed || r.health == hx::CheatHealth::Broken)
            app.addlog("  " + std::string(i < app.cheats.size() ? app.cheats[i].label : "?") + ": " +
                       hx::cheat_health_name(r.health) + " - " + r.detail);
    }
}

void health_validate_one(App& app, size_t index) {
    if (index >= app.cheats.size()) return;
    if (!app.target.attached()) {
        app.addlog("health: attach to a target first");
        return;
    }
    if (app.healthReports.size() != app.cheats.size())
        app.healthReports.resize(app.cheats.size());
    auto builds = hx::read_all_module_builds(app.target);
    auto report = hx::validate_cheat_health(app.target, app.cheats[index], index, &builds);
    app.healthReports[index] = report;
    app.addlog(std::string("health: ") + app.cheats[index].label + " -> " +
               hx::cheat_health_name(report.health) + " (" + report.detail + ")");
}

void health_record_version(App& app, size_t index) {
    if (index >= app.cheats.size()) return;
    if (!app.target.attached()) {
        app.addlog("version record: attach to a target first");
        return;
    }
    auto builds = hx::read_all_module_builds(app.target);
    hx::CheatVersion version;
    std::string error;
    if (!hx::capture_cheat_version(app.target, app.cheats[index], version, &error, &builds)) {
        app.addlog("version record failed: " + error);
        app.toast("version record failed - see Log");
        return;
    }
    app.cheats[index].version = std::move(version);
    app.cheats[index].version.tag =
        "build-" + std::to_string((unsigned long)app.cheats[index].version.moduleTimeDateStamp);
    app.addlog(std::string("version recorded for '") + app.cheats[index].label + "': " + app.cheats[index].version.tag);
}

void health_apply_suggestion(App& app, size_t index) {
    if (index >= app.healthReports.size() || index >= app.cheats.size()) return;
    const auto& report = app.healthReports[index];
    if (report.suggestedAobText.empty() || report.suggestedAob.size() > sizeof(app.cheats[index].aob) - 1) {
        app.addlog("health: no usable suggestion to apply");
        return;
    }
    Cheat& c = app.cheats[index];
    snprintf(c.aob, sizeof(c.aob), "%s", report.suggestedAobText.c_str());
    c.version.aob = report.suggestedAob;
    c.version.aobMask.assign(report.suggestedAob.size(), 1);
    if (!report.newBytes.empty()) c.version.bytesAtMatch = report.newBytes;
    auto builds = hx::read_all_module_builds(app.target);
    if (app.target.attached()) {
        hx::CheatVersion fresh;
        std::string error;
        if (hx::capture_cheat_version(app.target, c, fresh, &error, &builds)) {
            fresh.tag = c.version.tag.empty() ? "build-" + std::to_string((unsigned long)fresh.moduleTimeDateStamp)
                                              : c.version.tag;
            c.version = std::move(fresh);
        }
    }
    app.addlog(std::string("health: updated AOB for '") + c.label + "' to " + report.suggestedAobText);
    app.toast("AOB updated from suggestion");
    health_validate_one(app, index);
}

void health_disable_cheat(App& app, size_t index) {
    if (index >= app.cheats.size()) return;
    Cheat& c = app.cheats[index];
    c.freeze = false;
    if (app.target.attached() && hx::code_cheat_owns_memory(c)) {
        std::string error;
        if (!hx::apply_patch_cheat(app.target, c, false, &error))
            app.addlog("health: disable failed: " + error);
    }
    app.healthDisabled.insert(index);
    app.addlog(std::string("health: disabled '") + c.label + "'");
}

void health_dismiss(App& app, size_t index) {
    if (index < app.healthReports.size()) {
        app.healthReports[index].health = hx::CheatHealth::Unknown;
        app.healthReports[index].detail = "dismissed";
        app.healthDismissed.insert(index);
    }
}

void health_validate_on_attach(App& app) {
    if (!app.target.attached()) return;
    health_validate_all(app);
}

// Draws the banner (called near the top of the Trainer tab) and the per-row
// health cell + detail popup. Returns true when the row's detail popup is open.
bool health_row_controls(App& app, size_t index) {
    if (index >= app.cheats.size()) return false;
    if (app.healthReports.size() <= index) {
        app.healthReports.resize(app.cheats.size());
        app.healthReports[index].index = index;
        app.healthReports[index].health = hx::CheatHealth::Unknown;
    }
    hx::CheatHealthReport& report = app.healthReports[index];
    const Cheat& cheat = app.cheats[index];
    hx::CheatHealth shown = report.health;
    if (cheat.version.present == false && shown == hx::CheatHealth::Unknown && !app.healthValidated) {
        shown = hx::CheatHealth::Unknown;
    }
    ImGui::PushID((int)index);
    const char* glyph = app.healthDismissed.count(index) && shown != hx::CheatHealth::Healthy ? "?" : health_glyph(shown);
    ImGui::TextColored(health_color(shown), "%s", glyph);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s%s%s%s%s", hx::cheat_health_name(shown),
                          report.detail.empty() ? "" : " - ", report.detail.c_str(),
                          shown == hx::CheatHealth::Unknown ? "\n" : "",
                          shown == hx::CheatHealth::Unknown ? "click Validate to check health of this cheat" : "");
    ImGui::SameLine();
    if (ImGui::SmallButton("Validate")) health_validate_one(app, index);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Click Validate to check health of this cheat against the live game build.");
    const bool hasDetail = shown == hx::CheatHealth::Changed || shown == hx::CheatHealth::Broken;
    if (hasDetail) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Details")) ImGui::OpenPopup("health_detail");
    }
    if (ImGui::BeginPopup("health_detail")) {
        ImGui::Text("Cheat: %s", cheat.label);
        ImGui::TextColored(health_color(report.health), "Health: %s (%s)",
                           hx::cheat_health_name(report.health), report.detail.c_str());
        if (cheat.version.present) ImGui::TextDisabled("Recorded version: %s", cheat.version.tag.c_str());
        ImGui::Separator();
        ImGui::TextUnformatted("Recorded AOB:");
        ImGui::TextWrapped("%s", cheat.aob[0] ? cheat.aob : "(none)");
        ImGui::TextUnformatted("Recorded bytes at match:");
        ImGui::TextWrapped("%s", hx::format_aob_bytes(cheat.version.bytesAtMatch).c_str());
        ImGui::TextUnformatted("New bytes at live match:");
        ImGui::TextWrapped("%s", hx::format_aob_bytes(report.newBytes).c_str());
        if (report.diffOffset != SIZE_MAX)
            ImGui::TextColored(ImVec4(1, 0.71f, 0.33f, 1), "First diff offset: +0x%zX", report.diffOffset);
        else
            ImGui::TextDisabled("No byte diff at the live match.");
        ImGui::Separator();
        ImGui::TextUnformatted("Suggested AOB:");
        ImGui::TextWrapped("%s", report.suggestedAobText.empty() ? "(no suggestion)" : report.suggestedAobText.c_str());
        ImGui::Separator();
        if (!cheat.version.bytesAtMatch.empty() && app.target.attached()) {
            if (ImGui::Button("Migrate AOB (C3 Zydis)")) {
                std::wstring wantMod = cheat.module[0] ? widen(cheat.module) : widen(app.attachedName);
                const auto mods = app.target.modules();
                const decltype(mods)::value_type* targetMod = nullptr;
                for (const auto& m : mods) {
                    if (_wcsicmp(m.name.c_str(), wantMod.c_str()) == 0) { targetMod = &m; break; }
                }
                if (!targetMod && !mods.empty()) targetMod = &mods[0];
                if (targetMod && targetMod->size > 0 && targetMod->size <= 128u * 1024u * 1024u) {
                    std::vector<uint8_t> modBuf(targetMod->size);
                    if (app.target.read(targetMod->base, modBuf.data(), modBuf.size())) {
                        auto mig = hx::migrate_aob_in_buffer(cheat.version.bytesAtMatch, modBuf.data(),
                                                             modBuf.size(), false);
                        if (mig.status == hx::MigrateStatus::UniqueMatch) {
                            report.suggestedAobText = mig.semanticPattern;
                            report.detail = "C3 unique match @ +0x" +
                                            ([&]{ char b[24]; snprintf(b, sizeof(b), "%llX", (unsigned long long)mig.matchOffset); return std::string(b); })();
                            app.addlog("C3 migrate unique match for '" + std::string(cheat.label) + "': " + mig.semanticPattern);
                        } else {
                            report.detail = "C3 refused: " + mig.reason;
                            app.addlog("C3 migrate refused for '" + std::string(cheat.label) + "': " + mig.reason);
                        }
                    }
                }
            }
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Zydis-semantic update migrator (ADR-055): wildcards volatile displacements/branches\n"
                                  "and proposes a new AOB ONLY if there is a unique (1-of-1) match.");
            ImGui::SameLine();
        }
        const bool noSug = report.suggestedAobText.empty();
        if (noSug) ImGui::BeginDisabled();
        if (ImGui::Button("Update AOB")) {
            health_apply_suggestion(app, index);
            ImGui::CloseCurrentPopup();
        }
        if (noSug) ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Disable cheat")) {
            health_disable_cheat(app, index);
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Dismiss")) {
            health_dismiss(app, index);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::PopID();
    return hasDetail;
}

void health_draw_banner(App& app) {
    if (!app.healthBuildChanged) return;
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.35f, 0.25f, 0.05f, 0.85f));
    ImGui::BeginChild("versionbanner", ImVec2(0, 86), true);
    ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Game version changed");
    ImGui::TextWrapped("Recorded module TimeDateStamp %u differs from the live build %u. "
                       "Cheats marked with a warning or cross may need a new AOB or to be disabled.",
                       app.healthRecordedStamp, app.healthLiveStamp);
    if (ImGui::Button("Validate all now")) health_validate_all(app);
    ImGui::SameLine();
    if (ImGui::Button("Hide banner")) app.healthBuildChanged = false;
    ImGui::EndChild();
    ImGui::PopStyleColor();
}
