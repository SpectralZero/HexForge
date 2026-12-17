// ui_cluster.cpp — Entity clustering from a seed panel/tab (ADR-033).
// Read-only scan on a worker; bulk actions (Set all, Freeze all, Add all to
// Trainer, Copy all addresses) only run on an explicit user click.
#include "app_state.hpp"
#include "app_utils.hpp"
#include "ui_tabs.hpp"

#include "imgui.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

void publish_cluster(App& app, hx::ClusterResult result, std::string status, bool error) {
    {
        std::lock_guard<std::mutex> lk(app.clusterMtx);
        app.clusterPending = std::move(result);
        app.clusterPendingStatus = std::move(status);
        app.clusterPendingError = error;
    }
    app.clusterDone = true;
    app.clusterBusy = false;
}

void poll_cluster_worker(App& app) {
    if (!app.clusterDone.load()) return;
    app.clusterDone = false;
    hx::ClusterResult result;
    std::string status;
    bool error = false;
    {
        std::lock_guard<std::mutex> lk(app.clusterMtx);
        result = std::move(app.clusterPending);
        status = app.clusterPendingStatus;
        error = app.clusterPendingError;
        app.clusterPending = hx::ClusterResult{};
    }
    app.clusterResult = std::move(result);
    app.clusterStatus = status;
    app.clusterFrozen.assign(app.clusterResult.matches.size(), false);
    app.addlog("cluster: " + status);
    if (error) app.toast("cluster failed - see Log");
}

} // namespace

void cluster_start(App& app, uintptr_t seed) {
    if (!app.target.attached()) {
        app.addlog("cluster refused: attach to a target first");
        app.toast("attach to a target first");
        return;
    }
    if (!seed) {
        app.addlog("cluster refused: seed address is zero");
        return;
    }
    if (app.clusterBusy.load()) {
        app.addlog("cluster: a scan is already running");
        return;
    }
    if (app.clusterThread.joinable()) app.clusterThread.join();
    snprintf(app.clusterSeed, sizeof(app.clusterSeed), "%llX", (unsigned long long)seed);
    hx::ClusterOptions options;
    uint64_t sizeBits = 0;
    if (parse_hex_uint(app.clusterObjectSize, sizeBits) && sizeBits >= 8 && sizeBits <= hx::kClusterMaxObjectSize)
        options.objectSize = (size_t)sizeBits;
    options.matchCap = hx::kClusterMaxMatches;
    options.minScore = 0.0;   // return scored matches; UI filters at >= 0.8
    app.clusterCancel = false;
    app.clusterBusy = true;
    app.clusterDone = false;
    app.clusterStatus = "clustering from " + std::to_string((unsigned long long)seed) + "...";
    app.clusterThread = std::thread([&app, seed, options] {
        std::atomic<float> progress{0.0f};
        auto result = hx::cluster_from_seed(app.target, seed, options, &app.clusterCancel, &progress);
        std::string status;
        bool error = !result.ok;
        if (!result.ok) {
            status = "cluster failed: " + result.error;
        } else {
            char msg[256];
            snprintf(msg, sizeof(msg), "clustered %zu object(s) from seed %llX (%zu candidates tested)%s",
                     result.matches.size(), (unsigned long long)seed, result.candidatesTested,
                     result.capped ? " (capped)" : "");
            status = msg;
        }
        publish_cluster(app, std::move(result), std::move(status), error);
    });
}

void draw_cluster_tab(App& app) {
    poll_cluster_worker(app);
    bool attached = app.target.attached();
    bool busy = app.clusterBusy.load();

    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "Entity clustering from a seed");
    ImGui::TextDisabled("From one known object, find all same-type objects in writable memory and score the matches. "
                        "Read-only: nothing is written to the seed or candidates.");

    ImGui::SetNextItemWidth(180);
    ImGui::InputTextWithHint("##seed", "seed address (hex)", app.clusterSeed, sizeof(app.clusterSeed));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    ImGui::InputTextWithHint("##objsize", "object size (hex)", app.clusterObjectSize, sizeof(app.clusterObjectSize));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(130);
    ImGui::SliderFloat("min score", &app.clusterMinScore, 0.0f, 1.0f, "%.2f");
    ImGui::SameLine();
    if (!attached || busy) ImGui::BeginDisabled();
    if (ImGui::Button("Cluster")) {
        uint64_t seed = 0;
        if (parse_hex_uint(app.clusterSeed, seed) && seed) cluster_start(app, (uintptr_t)seed);
        else app.addlog("cluster refused: invalid seed address");
    }
    if (!attached || busy) ImGui::EndDisabled();
    if (busy) {
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) app.clusterCancel = true;
        ImGui::SameLine();
        ImGui::TextDisabled("scanning...");
    }
    ImGui::TextDisabled("%s", app.clusterStatus.c_str());
    ImGui::TextDisabled("Cap: %zu matches (a larger result set is refused). Score is a weighted field-match fraction "
                        "plus surrounding-byte similarity.", hx::kClusterMaxMatches);

    const hx::ClusterResult& res = app.clusterResult;
    if (!res.fields.empty() && res.seed == (app.clusterSeed[0] ? strtoull(app.clusterSeed, nullptr, 16) : 0)) {
        ImGui::Separator();
        ImGui::Text("Seed %016llX - sampled fields (%zu):", (unsigned long long)res.seed, res.fields.size());
        ImGui::BeginChild("clusterfields", ImVec2(0, 86), true);
        for (const auto& f : res.fields) {
            ImGui::TextColored(f.distinctive ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(0.65f, 0.68f, 0.78f, 1),
                               "%s%s", hx::cluster_field_text(f).c_str(), f.distinctive ? " *" : "");
        }
        ImGui::EndChild();
    }

    // Match table: address / score / preview.
    std::vector<size_t> shown;
    for (size_t i = 0; i < res.matches.size(); ++i)
        if (res.matches[i].score >= (double)app.clusterMinScore) shown.push_back(i);
    ImGui::Text("Match count: %zu shown / %zu total (score >= %.2f)", shown.size(), res.matches.size(),
                (double)app.clusterMinScore);
    ImGui::SameLine();
    if (ImGui::SmallButton("Clear results")) {
        app.clusterResult = hx::ClusterResult{};
        app.clusterFrozen.clear();
        app.clusterStatus = "results cleared";
    }

    // Bulk actions — explicit clicks only, never automatic.
    if (!attached || shown.empty()) ImGui::BeginDisabled();
    ImGui::SetNextItemWidth(110);
    ImGui::InputTextWithHint("##cval", "set value", app.clusterSetValue, sizeof(app.clusterSetValue));
    ImGui::SameLine();
    const char* types[] = { "int8", "int16", "int32", "int64", "float", "double" };
    ImGui::SetNextItemWidth(90);
    ImGui::Combo("##ctype", &app.clusterSetType, types, 6);
    ImGui::SameLine();
    if (ImGui::Button("Set all to value")) {
        size_t ok = 0, fail = 0;
        for (size_t idx : shown) {
            uintptr_t a = res.matches[idx].addr;
            if (writeTyped(app, a, scanTypeOf(app.clusterSetType), app.clusterSetValue)) ++ok;
            else ++fail;
        }
        app.addlog("cluster: set " + std::to_string(ok) + " object(s), " + std::to_string(fail) + " failed");
        app.toast("set " + std::to_string(ok) + " object(s)");
    }
    ImGui::SameLine();
    if (ImGui::Button("Freeze all")) {
        if (app.clusterFrozen.size() != res.matches.size()) app.clusterFrozen.assign(res.matches.size(), false);
        for (size_t idx : shown) {
            uintptr_t a = res.matches[idx].addr;
            // Add/update a value cheat per address, set to freeze with the chosen value.
            bool found = false;
            for (auto& c : app.cheats) {
                if (c.kind == 0 && c.addr == a) {
                    c.type = app.clusterSetType;
                    snprintf(c.value, sizeof(c.value), "%s", app.clusterSetValue);
                    c.freeze = true;
                    c.mode = 0;
                    found = true;
                    break;
                }
            }
            if (!found) {
                add_cheat_from(app, a, app.clusterSetType);
                if (!app.cheats.empty()) {
                    auto& c = app.cheats.back();
                    snprintf(c.value, sizeof(c.value), "%s", app.clusterSetValue);
                    c.freeze = true;
                    c.mode = 0;
                }
            }
            app.clusterFrozen[idx] = true;
        }
        app.addlog("cluster: froze " + std::to_string(shown.size()) + " object(s) in Trainer");
    }
    ImGui::SameLine();
    if (ImGui::Button("Add all to Trainer")) {
        for (size_t idx : shown) add_cheat_from(app, res.matches[idx].addr, app.clusterSetType);
        app.toast(std::to_string(shown.size()) + " added to Trainer");
    }
    ImGui::SameLine();
    if (ImGui::Button("Copy all addresses")) {
        std::string text;
        for (size_t idx : shown) {
            char b[32];
            snprintf(b, sizeof(b), "%llX\n", (unsigned long long)res.matches[idx].addr);
            text += b;
        }
        ImGui::SetClipboardText(text.c_str());
        app.toast("addresses copied");
    }
    if (!attached || shown.empty()) ImGui::EndDisabled();

    ImGui::BeginChild("clustermatch", ImVec2(0, 0), true);
    if (ImGui::BeginTable("clustertbl", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                              ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableSetupColumn("Score", ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableSetupColumn("Field", ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableSetupColumn("Bytes", ImGuiTableColumnFlags_WidthFixed, 70);
        ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (size_t idx : shown) {
            const hx::ClusterMatch& m = res.matches[idx];
            ImGui::TableNextRow();
            ImGui::PushID((int)idx);
            ImGui::TableSetColumnIndex(0);
            char ab[32];
            snprintf(ab, sizeof(ab), "%016llX", (unsigned long long)m.addr);
            if (ImGui::Selectable(ab)) {
                snprintf(app.hexAddr, sizeof(app.hexAddr), "%s", ab);
                app.pendingTab = "Hex";
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::TextColored(m.score >= 0.9 ? ImVec4(0.24f, 0.86f, 0.52f, 1)
                               : m.score >= 0.8 ? ImVec4(1.0f, 0.71f, 0.33f, 1)
                               : ImVec4(0.75f, 0.75f, 0.8f, 1), "%.3f", m.score);
            ImGui::TableSetColumnIndex(2);
            ImGui::Text("%.2f", m.fieldFraction);
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%.2f", m.byteSimilarity);
            ImGui::TableSetColumnIndex(4);
            std::string hex;
            for (size_t k = 0; k < m.preview.size(); ++k) {
                char hb[4];
                snprintf(hb, sizeof(hb), "%02X ", m.preview[k]);
                hex += hb;
            }
            ImGui::TextUnformatted(hex.c_str());
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}
