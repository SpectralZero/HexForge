// ui_snapshot.cpp — Snapshots tab: read-only capture, on-disk snapshot list,
// and semantic diff view (ADR-031). Capture and diff run on a worker thread so
// the UI does not freeze; the worker publishes results under snapshotMtx.
#include "app_state.hpp"
#include "app_utils.hpp"
#include "ui_struct.hpp"
#include "ui_tabs.hpp"

#include "imgui.h"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

using hx::SnapshotChange;

namespace {

std::wstring snapshot_path_for_stem(const std::string& stem) {
    return hx::snapshot_directory() + u2w(stem) + L".hxs";
}

std::wstring snapshot_path_for_name(const std::string& name) {
    return snapshot_path_for_stem(hx::snapshot_file_stem(name));
}

void refresh_snapshot_list(App& app) {
    app.snapshotFiles = hx::list_snapshot_files(hx::snapshot_directory());
    app.snapshotRefreshList = false;
    if (app.snapshotSelected >= (int)app.snapshotFiles.size()) app.snapshotSelected = -1;
    if (app.snapshotCompareA >= (int)app.snapshotFiles.size()) app.snapshotCompareA = -1;
    if (app.snapshotCompareB >= (int)app.snapshotFiles.size()) app.snapshotCompareB = -1;
}

std::vector<hx::SnapshotFieldLabel> current_layout_labels(const App& app) {
    std::vector<hx::SnapshotFieldLabel> labels;
    if (!app.snapshotUseLayoutLabels || app.structFields.empty()) return labels;
    for (const auto& f : app.structFields) {
        if (f.offset < 0 || !valid_field_type(f.type)) continue;
        std::string_view name;
        if (!ui_buffer_text(f.name, sizeof(f.name), name) || name.empty()) continue;
        hx::SnapshotFieldLabel l;
        l.offset = (uint32_t)f.offset;
        l.name = std::string(name);
        l.size = (size_t)kFieldTypes[f.type].size;
        labels.push_back(std::move(l));
    }
    return labels;
}

void start_capture(App& app, const hx::SnapshotCaptureOptions& options) {
    if (app.snapshotBusy.load()) return;
    std::string why;
    if (!hx::snapshot_target_supported(app.target, &why)) {
        app.addlog("snapshot refused: " + why);
        app.toast("snapshot refused - see Log");
        app.snapshotStatus = "refused: " + why;
        return;
    }
    if (options.capBytes < hx::kSnapshotMinCap) {
        app.snapshotStatus = "cap too small";
        return;
    }
    if (app.snapshotThread.joinable()) app.snapshotThread.join();
    app.snapshotCancel = false;
    app.snapshotProgress = 0.0f;
    app.snapshotBusy = true;
    app.snapshotDone = false;
    app.snapshotLastOptions = options;
    app.snapshotHasLastOptions = true;
    app.snapshotPendingIsDiff = false;
    app.snapshotPendingIsLoad = false;
    app.snapshotStatus = "capturing...";
    app.snapshotThread = std::thread([&app, options] {
        std::string status;
        bool isError = false;
        std::string stem = hx::unique_snapshot_stem(hx::snapshot_directory(), hx::snapshot_file_stem(options.name));
        std::wstring path = snapshot_path_for_stem(stem);
        hx::SnapshotCaptureOptions live = options;
        live.name = stem;
        auto result = hx::capture_snapshot(app.target, live, &app.snapshotCancel, &app.snapshotProgress);
        std::string error;
        if (!result.ok) {
            status = "capture failed: " + result.error;
            isError = true;
        } else if (!hx::save_snapshot(path, result.snapshot, &error)) {
            status = "capture saved in memory only: " + error;
            isError = true;
        } else {
            char msg[256];
            if (result.snapshot.partial) {
                snprintf(msg, sizeof(msg), "captured '%s' (%s, %zu regions, %s; partial: %s unreadable)",
                         result.snapshot.name.c_str(), result.snapshot.scopeLabel.c_str(),
                         result.snapshot.regions.size(),
                         hx::format_snapshot_size(result.snapshot.totalBytes).c_str(),
                         hx::format_snapshot_size(result.snapshot.unreadableBytes).c_str());
            } else {
                snprintf(msg, sizeof(msg), "captured '%s' (%s, %zu regions, %s)",
                         result.snapshot.name.c_str(), result.snapshot.scopeLabel.c_str(),
                         result.snapshot.regions.size(),
                         hx::format_snapshot_size(result.snapshot.totalBytes).c_str());
            }
            status = msg;
        }
        {
            std::lock_guard<std::mutex> lk(app.snapshotMtx);
            app.snapshotPendingStatus = status;
            app.snapshotPendingStatusError = isError;
            app.snapshotPendingPath = isError ? std::wstring() : path;
            if (!isError && result.ok) {
                app.snapshotPendingLoaded = std::move(result.snapshot);
                app.snapshotPendingIsLoad = true;
            }
        }
        app.snapshotDone = true;
        app.snapshotBusy = false;
    });
}

void start_load(App& app, const std::wstring& path, const std::string& name) {
    if (app.snapshotBusy.load()) return;
    if (app.snapshotThread.joinable()) app.snapshotThread.join();
    app.snapshotCancel = false;
    app.snapshotProgress = 0.0f;
    app.snapshotBusy = true;
    app.snapshotDone = false;
    app.snapshotPendingIsDiff = false;
    app.snapshotStatus = "loading '" + name + "'...";
    app.snapshotThread = std::thread([&app, path, name] {
        hx::Snapshot loaded;
        std::string error;
        std::string status;
        bool isError = false;
        if (!hx::load_snapshot(path, loaded, &error)) {
            status = "could not load '" + name + "': " + error;
            isError = true;
        } else {
            char msg[256];
            snprintf(msg, sizeof(msg), "loaded '%s' (%s, %zu regions, %s)", loaded.name.c_str(),
                     loaded.scopeLabel.c_str(), loaded.regions.size(),
                     hx::format_snapshot_size(loaded.totalBytes).c_str());
            status = msg;
        }
        {
            std::lock_guard<std::mutex> lk(app.snapshotMtx);
            app.snapshotPendingStatus = status;
            app.snapshotPendingStatusError = isError;
            app.snapshotPendingPath = isError ? std::wstring() : path;
            if (!isError) {
                app.snapshotPendingLoaded = std::move(loaded);
                app.snapshotPendingIsLoad = true;
            }
        }
        app.snapshotDone = true;
        app.snapshotBusy = false;
    });
}

void start_diff(App& app, const std::wstring& olderPath, const std::wstring& newerPath,
                const std::string& olderName, const std::string& newerName) {
    if (app.snapshotBusy.load()) return;
    if (olderPath == newerPath) {
        app.snapshotStatus = "diff refused: select two different snapshots";
        app.toast("pick two snapshots to compare");
        return;
    }
    if (app.snapshotThread.joinable()) app.snapshotThread.join();
    app.snapshotCancel = false;
    app.snapshotProgress = 0.0f;
    app.snapshotBusy = true;
    app.snapshotDone = false;
    app.snapshotPendingIsDiff = true;
    app.snapshotPendingIsLoad = false;
    app.snapshotStatus = "diffing...";
    auto labels = current_layout_labels(app);
    uintptr_t labelBase = 0;
    {
        uint64_t bits = 0;
        if (parse_hex_uint(app.snapshotLabelBase, bits) && bits <= UINTPTR_MAX) labelBase = (uintptr_t)bits;
    }
    app.snapshotThread = std::thread([&app, olderPath, newerPath, olderName, newerName, labels, labelBase] {
        hx::Snapshot older, newer;
        std::string error;
        std::string status;
        bool isError = false;
        std::vector<SnapshotChange> changes;
        if (!hx::load_snapshot(olderPath, older, &error)) {
            status = "could not load '" + olderName + "': " + error;
            isError = true;
        } else if (!hx::load_snapshot(newerPath, newer, &error)) {
            status = "could not load '" + newerName + "': " + error;
            isError = true;
        } else {
            changes = hx::diff_snapshots(older, newer);
            if (!labels.empty()) {
                if (labelBase) hx::apply_snapshot_layout_labels(changes, labelBase, labels);
                // Module-labelled layout: apply against each change's module+offset.
                for (const auto& m : newer.modules) {
                    std::string name = w2u(m.name);
                    hx::apply_snapshot_labels(changes, name, labels);
                }
            }
            char msg[256];
            snprintf(msg, sizeof(msg), "diff of '%s' -> '%s': %zu changed block%s%s",
                     olderName.c_str(), newerName.c_str(), changes.size(),
                     changes.size() == 1 ? "" : "s",
                     changes.size() >= hx::kSnapshotMaxChanges ? " (capped)" : "");
            status = msg;
        }
        {
            std::lock_guard<std::mutex> lk(app.snapshotMtx);
            app.snapshotPendingChanges = std::move(changes);
            app.snapshotPendingStatus = status;
            app.snapshotPendingStatusError = isError;
            app.snapshotPendingIsLoad = false;
        }
        app.snapshotDone = true;
        app.snapshotBusy = false;
    });
}

void poll_snapshot_worker(App& app) {
    if (app.snapshotDone.load()) {
        app.snapshotDone = false;
        std::vector<SnapshotChange> changes;
        std::string status;
        bool isError = false;
        bool loadedPending = false;
        std::wstring path;
        {
            std::lock_guard<std::mutex> lk(app.snapshotMtx);
            if (!app.snapshotPendingChanges.empty() || app.snapshotPendingIsDiff)
                changes.swap(app.snapshotPendingChanges);
            status.swap(app.snapshotPendingStatus);
            isError = app.snapshotPendingStatusError;
            path.swap(app.snapshotPendingPath);
            loadedPending = app.snapshotPendingIsLoad;
            if (loadedPending) app.snapshotPendingIsLoad = false;
        }
        if (app.snapshotPendingIsDiff && !changes.empty()) {
            app.snapshotChanges = std::move(changes);
            app.snapshotDiffReady = !isError;
        } else if (app.snapshotPendingIsDiff) {
            app.snapshotChanges.clear();
            app.snapshotDiffReady = !isError;
        }
        if (loadedPending) {
            app.snapshotLoaded = std::move(app.snapshotPendingLoaded);
            app.snapshotPendingLoaded = hx::Snapshot{};
            if (!path.empty()) app.snapshotLoadedPath = path;
        }
        app.snapshotStatus = status;
        if (isError) app.toast("snapshot action failed - see Log");
        app.addlog("snapshot: " + status);
        app.snapshotRefreshList = true;
        app.snapshotPendingIsDiff = false;
    }
}

std::string bytes_to_hex(const std::vector<uint8_t>& bytes, size_t maxBytes = 16) {
    std::string out;
    for (size_t i = 0; i < bytes.size() && i < maxBytes; ++i) {
        char b[4];
        snprintf(b, sizeof(b), "%02X", bytes[i]);
        if (!out.empty()) out.push_back(' ');
        out += b;
    }
    if (bytes.size() > maxBytes) out += " ..";
    return out;
}

std::string format_diff_value(const SnapshotChange& c, int mode) {
    const size_t n = (std::min)(c.oldBytes.size(), c.newBytes.size());
    char buf[256] = {};
    if (mode == 1) { // Hex
        return bytes_to_hex(c.oldBytes, 16) + " -> " + bytes_to_hex(c.newBytes, 16);
    }
    if (mode == 2) { // Int
        if (n >= 8) {
            int64_t a = 0, b = 0;
            memcpy(&a, c.oldBytes.data(), 8);
            memcpy(&b, c.newBytes.data(), 8);
            snprintf(buf, sizeof(buf), "%lld -> %lld (%+lld)", (long long)a, (long long)b, (long long)(b - a));
            return buf;
        }
        if (n >= 4) {
            int32_t a = 0, b = 0;
            memcpy(&a, c.oldBytes.data(), 4);
            memcpy(&b, c.newBytes.data(), 4);
            snprintf(buf, sizeof(buf), "%d -> %d (%+lld)", a, b, (long long)b - (long long)a);
            return buf;
        }
        if (n >= 2) {
            int16_t a = 0, b = 0;
            memcpy(&a, c.oldBytes.data(), 2);
            memcpy(&b, c.newBytes.data(), 2);
            snprintf(buf, sizeof(buf), "%d -> %d (%+d)", (int)a, (int)b, (int)b - (int)a);
            return buf;
        }
        if (n == 1) {
            snprintf(buf, sizeof(buf), "%u -> %u (%+d)", (unsigned)c.oldBytes[0], (unsigned)c.newBytes[0],
                     (int)c.newBytes[0] - (int)c.oldBytes[0]);
            return buf;
        }
        return bytes_to_hex(c.oldBytes, 16) + " -> " + bytes_to_hex(c.newBytes, 16);
    }
    if (mode == 3) { // Float
        if (n >= 8) {
            double a = 0, b = 0;
            memcpy(&a, c.oldBytes.data(), 8);
            memcpy(&b, c.newBytes.data(), 8);
            snprintf(buf, sizeof(buf), "%.6g -> %.6g (f64)", a, b);
            return buf;
        }
        if (n >= 4) {
            float a = 0, b = 0;
            memcpy(&a, c.oldBytes.data(), 4);
            memcpy(&b, c.newBytes.data(), 4);
            snprintf(buf, sizeof(buf), "%.6g -> %.6g (f32)", (double)a, (double)b);
            return buf;
        }
        return bytes_to_hex(c.oldBytes, 16) + " -> " + bytes_to_hex(c.newBytes, 16);
    }
    // Auto (0): interpreted value for typed changes + compact hex, or full hex for Other.
    if (c.kind == hx::SnapshotValueKind::Float) {
        if (n >= 8) {
            double a = 0, b = 0;
            memcpy(&a, c.oldBytes.data(), 8);
            memcpy(&b, c.newBytes.data(), 8);
            snprintf(buf, sizeof(buf), "%.6g -> %.6g  [%s -> %s]", a, b,
                     bytes_to_hex(c.oldBytes, 8).c_str(), bytes_to_hex(c.newBytes, 8).c_str());
            return buf;
        }
        snprintf(buf, sizeof(buf), "%.6g -> %.6g  [%s -> %s]", c.oldNumber, c.newNumber,
                 bytes_to_hex(c.oldBytes, 8).c_str(), bytes_to_hex(c.newBytes, 8).c_str());
        return buf;
    }
    if (c.kind == hx::SnapshotValueKind::Int || c.kind == hx::SnapshotValueKind::Bool) {
        snprintf(buf, sizeof(buf), "%lld -> %lld (%+lld)  [%s -> %s]", (long long)c.oldNumber,
                 (long long)c.newNumber, (long long)c.delta,
                 bytes_to_hex(c.oldBytes, 8).c_str(), bytes_to_hex(c.newBytes, 8).c_str());
        return buf;
    }
    return bytes_to_hex(c.oldBytes, 8) + " -> " + bytes_to_hex(c.newBytes, 8);
}

std::string format_diff_tooltip(const SnapshotChange& c) {
    const size_t n = (std::min)(c.oldBytes.size(), c.newBytes.size());
    std::string tip = "Hex: " + bytes_to_hex(c.oldBytes, 16) + " -> " + bytes_to_hex(c.newBytes, 16);
    char line[160];
    if (n >= 4) {
        int32_t i32a = 0, i32b = 0;
        float f32a = 0, f32b = 0;
        memcpy(&i32a, c.oldBytes.data(), 4);
        memcpy(&i32b, c.newBytes.data(), 4);
        memcpy(&f32a, c.oldBytes.data(), 4);
        memcpy(&f32b, c.newBytes.data(), 4);
        snprintf(line, sizeof(line), "\nint32: %d -> %d (%+lld)\nfloat: %.6g -> %.6g",
                 i32a, i32b, (long long)i32b - (long long)i32a, (double)f32a, (double)f32b);
        tip += line;
    }
    if (n >= 8) {
        int64_t i64a = 0, i64b = 0;
        double f64a = 0, f64b = 0;
        memcpy(&i64a, c.oldBytes.data(), 8);
        memcpy(&i64b, c.newBytes.data(), 8);
        memcpy(&f64a, c.oldBytes.data(), 8);
        memcpy(&f64b, c.newBytes.data(), 8);
        snprintf(line, sizeof(line), "\nint64: %lld -> %lld (%+lld)\ndouble: %.6g -> %.6g",
                 (long long)i64a, (long long)i64b, (long long)(i64b - i64a), f64a, f64b);
        tip += line;
    }
    return tip;
}

} // namespace

void draw_snapshot_tab(App& app) {
    poll_snapshot_worker(app);
    if (app.snapshotRefreshList) refresh_snapshot_list(app);
    bool attached = app.target.attached();
    bool busy = app.snapshotBusy.load();

    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "Snapshots and semantic diff");
    ImGui::TextDisabled("Read-only capture of target memory. Act in-game, capture again, then compare to see what "
                        "changed. Nothing is written, suspended or debugged.");

    // ── capture controls ──────────────────────────────────────────────────
    const char* scopeNames[] = { "All (whole process)", "Module", "Writable", "Range {base,size}" };
    ImGui::SetNextItemWidth(200);
    ImGui::Combo("scope", &app.snapshotScope, scopeNames, 4);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Module: the loaded PE image only; Writable: heap and stack;\n"
                          "All: whole process (large); {base,size}: an explicit range.");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(220);
    ImGui::InputTextWithHint("##snapname", "snapshot name", app.snapshotName, sizeof(app.snapshotName));
    if (app.snapshotScope == 1) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(180);
        ImGui::InputTextWithHint("##snapmod", "module name (empty = main)", app.snapshotModule,
                                 sizeof(app.snapshotModule));
    } else if (app.snapshotScope == 3) {
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120);
        ImGui::InputTextWithHint("##snapbase", "base (hex)", app.snapshotRangeBase, sizeof(app.snapshotRangeBase));
        ImGui::SameLine();
        ImGui::SetNextItemWidth(120);
        ImGui::InputTextWithHint("##snapsize", "size (hex)", app.snapshotRangeSize, sizeof(app.snapshotRangeSize));
    }
    ImGui::TextDisabled("Cap: %zu MB (change in Settings). Capture is refused when the selected memory exceeds it.",
                        app.snapshotCapMb);

    bool canCapture = attached && !busy;
    if (!attached) ImGui::BeginDisabled();
    if (busy) ImGui::BeginDisabled();
    if (ImGui::Button("Capture snapshot", ImVec2(150, 0))) {
        hx::SnapshotCaptureOptions opts;
        opts.scope = (hx::SnapshotScope)app.snapshotScope;
        opts.moduleName = app.snapshotModule;
        if (parse_hex_uint(app.snapshotRangeBase, opts.rangeBase) && parse_hex_uint(app.snapshotRangeSize, opts.rangeSize)) {
        } else {
            opts.rangeBase = 0;
            opts.rangeSize = 0;
        }
        opts.capBytes = app.snapshotCapMb * 1024u * 1024u;
        if (opts.capBytes < hx::kSnapshotMinCap) opts.capBytes = hx::kSnapshotMinCap;
        if (opts.capBytes > hx::kSnapshotMaxCap) opts.capBytes = hx::kSnapshotMaxCap;
        opts.pid = app.target.pid();
        opts.targetName = app.attachedName;
        if (app.snapshotName[0]) {
            opts.name = app.snapshotName;
        } else {
            opts.name = hx::snapshot_default_name((int64_t)time(nullptr));
        }
        start_capture(app, opts);
    }
    if (busy) ImGui::EndDisabled();
    if (!attached) ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        ImGui::SetTooltip("Read-only, no debugger, no suspends.");
    (void)canCapture;

    if (busy) {
        ImGui::SameLine();
        ImGui::ProgressBar(app.snapshotProgress.load(), ImVec2(220, 0));
        ImGui::SameLine();
        if (ImGui::Button("Cancel")) app.snapshotCancel = true;
    }
    ImGui::TextDisabled("%s", app.snapshotStatus.c_str());
    if (ImGui::IsItemHovered() && app.snapshotHasLastOptions)
        ImGui::SetTooltip("last capture scope: %s", app.snapshotLastOptions.moduleName.c_str());
    ImGui::Separator();

    // ── snapshot list ─────────────────────────────────────────────────────
    ImGui::Text("Saved snapshots (%zu)", app.snapshotFiles.size());
    ImGui::SameLine();
    if (ImGui::SmallButton("Refresh")) app.snapshotRefreshList = true;
    ImGui::SameLine();
    ImGui::TextDisabled("stored in %s", w2u(hx::snapshot_directory()).c_str());
    ImGui::BeginChild("snaplist", ImVec2(0, 180), true);
    if (ImGui::BeginTable("snaptbl", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                             ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableSetupColumn("Scope", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableSetupColumn("Size", ImGuiTableColumnFlags_WidthFixed, 90);
        ImGui::TableSetupColumn("Captured", ImGuiTableColumnFlags_WidthFixed, 150);
        ImGui::TableSetupColumn("State", ImGuiTableColumnFlags_WidthFixed, 90);
        ImGui::TableSetupColumn("A / B / actions", ImGuiTableColumnFlags_WidthFixed, 330);
        ImGui::TableHeadersRow();
        for (size_t i = 0; i < app.snapshotFiles.size(); ++i) {
            const auto& f = app.snapshotFiles[i];
            ImGui::TableNextRow();
            ImGui::PushID((int)i);
            ImGui::TableSetColumnIndex(0);
            if (ImGui::Selectable(f.name.c_str(), app.snapshotSelected == (int)i)) {
                app.snapshotSelected = (int)i;
                snprintf(app.snapshotRename, sizeof(app.snapshotRename), "%s", f.name.c_str());
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", w2u(f.path).c_str());
            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(f.scopeLabel.c_str());
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(hx::format_snapshot_size(f.bytes).c_str());
            ImGui::TableSetColumnIndex(3);
            ImGui::TextUnformatted(hx::format_snapshot_time(f.timestamp).c_str());
            ImGui::TableSetColumnIndex(4);
            const bool loaded = !app.snapshotLoadedPath.empty() && app.snapshotLoadedPath == f.path;
            ImGui::TextColored(loaded ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(0.6f, 0.62f, 0.7f, 1),
                               "%s", loaded ? "loaded" : "on-disk");
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("loaded = this snapshot is currently held in memory in Studio.\n"
                                  "Click Load to read an on-disk snapshot back into memory.");
            ImGui::TableSetColumnIndex(5);
            if (ImGui::RadioButton("A##sa", app.snapshotCompareA == (int)i)) app.snapshotCompareA = (int)i;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("A = first snapshot to diff (older).");
            ImGui::SameLine();
            if (ImGui::RadioButton("B##sb", app.snapshotCompareB == (int)i)) app.snapshotCompareB = (int)i;
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("B = second snapshot to diff (newer).");
            ImGui::SameLine();
            if (busy) ImGui::BeginDisabled();
            if (ImGui::SmallButton("Load")) start_load(app, f.path, f.name);
            if (busy) ImGui::EndDisabled();
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Load this on-disk snapshot back into memory.");
            ImGui::SameLine();
            if (ImGui::SmallButton("Diff")) {
                int a = app.snapshotCompareA >= 0 ? app.snapshotCompareA : (int)i;
                int b = app.snapshotCompareB >= 0 ? app.snapshotCompareB : (int)i;
                if (a == b) {
                    // Pick the nearest other snapshot automatically when only one is selected.
                    if ((int)i + 1 < (int)app.snapshotFiles.size()) b = (int)i + 1;
                    else if ((int)i - 1 >= 0) a = (int)i - 1;
                }
                if (a >= 0 && b >= 0 && a != b && a < (int)app.snapshotFiles.size() &&
                    b < (int)app.snapshotFiles.size()) {
                    app.snapshotCompareA = a;
                    app.snapshotCompareB = b;
                    start_diff(app, app.snapshotFiles[(size_t)a].path, app.snapshotFiles[(size_t)b].path,
                               app.snapshotFiles[(size_t)a].name, app.snapshotFiles[(size_t)b].name);
                } else {
                    app.snapshotStatus = "select two snapshots (A and B) first";
                }
            }
            ImGui::SameLine();
            if (busy) ImGui::BeginDisabled();
            if (ImGui::SmallButton("Recapture")) {
                std::string stem = hx::snapshot_file_stem(f.name);
                hx::SnapshotCaptureOptions opts;
                if (app.snapshotHasLastOptions) opts = app.snapshotLastOptions;
                else {
                    opts.scope = (hx::SnapshotScope)app.snapshotScope;
                    opts.moduleName = app.snapshotModule;
                    if (!parse_hex_uint(app.snapshotRangeBase, opts.rangeBase) ||
                        !parse_hex_uint(app.snapshotRangeSize, opts.rangeSize)) {
                        opts.rangeBase = opts.rangeSize = 0;
                    }
                }
                opts.capBytes = app.snapshotCapMb * 1024u * 1024u;
                if (opts.capBytes < hx::kSnapshotMinCap) opts.capBytes = hx::kSnapshotMinCap;
                if (opts.capBytes > hx::kSnapshotMaxCap) opts.capBytes = hx::kSnapshotMaxCap;
                opts.name = stem;
                opts.pid = app.target.pid();
                opts.targetName = app.attachedName;
                start_capture(app, opts);
            }
            if (busy) ImGui::EndDisabled();
            ImGui::SameLine();
            if (ImGui::SmallButton("X")) {
                app.snapshotSelected = (int)i;
                ImGui::CloseCurrentPopup();
                // Trigger confirmation modal rendered below the table.
                app.snapshotStatus = "confirm_delete:" + std::to_string(i);
            }
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Delete this snapshot from disk (asks for confirmation).");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    {
        static int pendingDeleteIdx = -1;
        if (app.snapshotStatus.rfind("confirm_delete:", 0) == 0) {
            pendingDeleteIdx = atoi(app.snapshotStatus.c_str() + 15);
            app.snapshotStatus.clear();
            if (pendingDeleteIdx >= 0 && pendingDeleteIdx < (int)app.snapshotFiles.size())
                ImGui::OpenPopup("Delete Snapshot?");
        }
        if (ImGui::BeginPopupModal("Delete Snapshot?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            if (pendingDeleteIdx >= 0 && pendingDeleteIdx < (int)app.snapshotFiles.size()) {
                const auto& f = app.snapshotFiles[(size_t)pendingDeleteIdx];
                ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "Delete snapshot '%s' from disk?", f.name.c_str());
                ImGui::TextDisabled("Path: %s", w2u(f.path).c_str());
                ImGui::TextWrapped("This removes the HXSNAP01 file permanently and cannot be undone.");
                ImGui::Separator();
                if (ImGui::Button("Delete", ImVec2(110, 0))) {
                    std::string error;
                    if (hx::delete_snapshot_file(f.path, &error)) {
                        app.addlog("deleted snapshot: " + f.name);
                        if (app.snapshotLoadedPath == f.path) {
                            app.snapshotLoadedPath.clear();
                            app.snapshotLoaded = hx::Snapshot{};
                        }
                        app.snapshotRefreshList = true;
                        app.snapshotSelected = -1;
                    } else {
                        app.addlog("snapshot delete failed: " + error);
                    }
                    pendingDeleteIdx = -1;
                    ImGui::CloseCurrentPopup();
                }
                ImGui::SameLine();
                if (ImGui::Button("Cancel", ImVec2(110, 0))) {
                    pendingDeleteIdx = -1;
                    ImGui::CloseCurrentPopup();
                }
            } else {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
    }
    if (app.snapshotFiles.empty())
        ImGui::TextDisabled("No saved snapshots yet. Attach, click Capture snapshot, act in-game, capture again.");
    ImGui::EndChild();

    if (app.snapshotSelected >= 0 && app.snapshotSelected < (int)app.snapshotFiles.size()) {
        ImGui::SetNextItemWidth(220);
        ImGui::InputText("rename to", app.snapshotRename, sizeof(app.snapshotRename));
        ImGui::SameLine();
        if (ImGui::Button("Rename")) {
            const auto& f = app.snapshotFiles[(size_t)app.snapshotSelected];
            std::wstring dst = snapshot_path_for_name(app.snapshotRename);
            std::string error;
            if (hx::rename_snapshot_file(f.path, dst, &error)) {
                app.addlog("renamed snapshot '" + f.name + "' -> '" + app.snapshotRename + "'");
                if (app.snapshotLoadedPath == f.path) app.snapshotLoadedPath = dst;
                app.snapshotRefreshList = true;
            } else {
                app.addlog("snapshot rename failed: " + error);
                app.toast("rename failed - see Log");
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Set as A")) app.snapshotCompareA = app.snapshotSelected;
        ImGui::SameLine();
        if (ImGui::Button("Set as B")) app.snapshotCompareB = app.snapshotSelected;
        ImGui::SameLine();
        if (ImGui::Button("Diff A -> B")) {
            if (app.snapshotCompareA >= 0 && app.snapshotCompareB >= 0 &&
                app.snapshotCompareA < (int)app.snapshotFiles.size() &&
                app.snapshotCompareB < (int)app.snapshotFiles.size()) {
                start_diff(app, app.snapshotFiles[(size_t)app.snapshotCompareA].path,
                           app.snapshotFiles[(size_t)app.snapshotCompareB].path,
                           app.snapshotFiles[(size_t)app.snapshotCompareA].name,
                           app.snapshotFiles[(size_t)app.snapshotCompareB].name);
            } else {
                app.snapshotStatus = "select snapshot A (older) and B (newer) first";
            }
        }
    }

    ImGui::Separator();
    // ── diff view ─────────────────────────────────────────────────────────
    ImGui::TextUnformatted("Diff");
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160);
    char filterText[128] = {};
    snprintf(filterText, sizeof(filterText), "%s", app.snapshotFilter.text.c_str());
    if (ImGui::InputTextWithHint("##sfield", "filter text (addr/module/field)", filterText, sizeof(filterText)))
        app.snapshotFilter.text = filterText;
    ImGui::SameLine();
    const char* groups[] = { "any group", "Module", "Heap", "Stack", "Other" };
    int groupSel = app.snapshotFilter.group + 1;
    ImGui::SetNextItemWidth(110);
    if (ImGui::Combo("##sgroup", &groupSel, groups, 5)) app.snapshotFilter.group = groupSel - 1;
    ImGui::SameLine();
    const char* kinds[] = { "any kind", "bool", "int", "float", "other" };
    int kindSel = app.snapshotFilter.kind + 1;
    ImGui::SetNextItemWidth(100);
    if (ImGui::Combo("##skind", &kindSel, kinds, 5)) app.snapshotFilter.kind = kindSel - 1;
    ImGui::SameLine();
    ImGui::Checkbox("delta ==", &app.snapshotFilter.useDelta);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(80);
    int deltaVal = (int)app.snapshotFilter.delta;
    if (ImGui::InputInt("##sdelta", &deltaVal)) app.snapshotFilter.delta = deltaVal;
    // Second filter row so controls never clip at 1280x720.
    ImGui::SetNextItemWidth(160);
    char fieldPat[128] = {};
    snprintf(fieldPat, sizeof(fieldPat), "%s", app.snapshotFilter.fieldPattern.c_str());
    if (ImGui::InputTextWithHint("##fieldpat", "field name pattern", fieldPat, sizeof(fieldPat)))
        app.snapshotFilter.fieldPattern = fieldPat;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(150);
    ImGui::InputTextWithHint("##rbase", "module+0x.. / range", app.snapshotLabelBase,
                             sizeof(app.snapshotLabelBase));
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("StructLayout object base for field labels, or a range base when paired with size.");

    // range filter from the label base + snapshot range size box when valid
    uint64_t rangeBase = 0, rangeSize = 0;
    const bool rangeOk = parse_hex_uint(app.snapshotLabelBase, rangeBase) &&
                         parse_hex_uint(app.snapshotRangeSize, rangeSize) && rangeBase && rangeSize;
    app.snapshotFilter.rangeBase = rangeOk ? (uintptr_t)rangeBase : 0;
    app.snapshotFilter.rangeEnd = rangeOk ? (uintptr_t)(rangeBase + rangeSize) : 0;

    ImGui::SameLine();
    const char* sorts[] = { "address", "module+offset", "byte count", "group" };
    ImGui::SetNextItemWidth(115);
    ImGui::Combo("sort", &app.snapshotSort, sorts, 4);
    ImGui::SameLine();
    const char* displayModes[] = { "Auto", "Hex", "Int", "Float" };
    ImGui::SetNextItemWidth(85);
    ImGui::Combo("view", &app.snapshotDiffDisplayMode, displayModes, 4);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Display mode for the Old -> New column: Auto, Hex, Int, or Float.");

    auto filtered = hx::filter_changes(app.snapshotChanges, app.snapshotFilter);
    std::vector<const SnapshotChange*> rows = filtered;
    if (app.snapshotSort == 1) {
        std::stable_sort(rows.begin(), rows.end(), [](const SnapshotChange* a, const SnapshotChange* b) {
            if (a->module != b->module) return a->module < b->module;
            return a->moduleOffset < b->moduleOffset;
        });
    } else if (app.snapshotSort == 2) {
        std::stable_sort(rows.begin(), rows.end(), [](const SnapshotChange* a, const SnapshotChange* b) {
            return a->length > b->length;
        });
    } else if (app.snapshotSort == 3) {
        std::stable_sort(rows.begin(), rows.end(), [](const SnapshotChange* a, const SnapshotChange* b) {
            if (a->group != b->group) return (int)a->group < (int)b->group;
            return a->addr < b->addr;
        });
    }
    ImGui::TextDisabled("%zu changed block%s%s", rows.size(), rows.size() == 1 ? "" : "s",
                        app.snapshotDiffReady ? "" : " (capture two snapshots and diff)");
    if (!rows.empty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Copy all diff blocks")) {
            std::string clip;
            const size_t limit = (std::min)(rows.size(), (size_t)5000);
            clip.reserve(limit * 64);
            for (size_t ri = 0; ri < limit; ++ri) {
                const SnapshotChange& c = *rows[ri];
                char line[160];
                snprintf(line, sizeof(line), "%016llX\t%uB\t%s\t%s\t%s\t%s -> %s\n",
                         (unsigned long long)c.addr, c.length,
                         hx::snapshot_group_name(c.group),
                         hx::snapshot_value_kind_name(c.kind),
                         c.fieldName.empty() ? "-" : c.fieldName.c_str(),
                         bytes_to_hex(c.oldBytes, 8).c_str(),
                         bytes_to_hex(c.newBytes, 8).c_str());
                clip += line;
            }
            ImGui::SetClipboardText(clip.c_str());
            app.toast("copied " + std::to_string(limit) + " diff block(s)");
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Copies every changed block as text.");
        ImGui::SameLine();
        if (ImGui::SmallButton("Save diff...")) {
            std::string p = pick_file(true, L"Diff text (*.txt)\0*.txt\0JSON (*.json)\0*.json\0All files\0*.*\0",
                                      L"txt", L"snapshot-diff.txt");
            if (!p.empty()) {
                const bool isJson = p.size() >= 5 && _stricmp(p.c_str() + p.size() - 5, ".json") == 0;
                const size_t limit = (std::min)(rows.size(), (size_t)20000);
                std::string out;
                out.reserve(limit * 96);
                if (isJson) {
                    out += "[\n";
                    for (size_t ri = 0; ri < limit; ++ri) {
                        const SnapshotChange& c = *rows[ri];
                        char line[256];
                        snprintf(line, sizeof(line),
                                 "  {\"address\":\"0x%llX\",\"bytes\":%u,\"group\":\"%s\",\"kind\":\"%s\",\"old\":\"%s\",\"new\":\"%s\"}%s\n",
                                 (unsigned long long)c.addr, c.length,
                                 hx::snapshot_group_name(c.group), hx::snapshot_value_kind_name(c.kind),
                                 bytes_to_hex(c.oldBytes, 16).c_str(), bytes_to_hex(c.newBytes, 16).c_str(),
                                 ri + 1 < limit ? "," : "");
                        out += line;
                    }
                    out += "]\n";
                } else {
                    for (size_t ri = 0; ri < limit; ++ri) {
                        const SnapshotChange& c = *rows[ri];
                        char line[256];
                        snprintf(line, sizeof(line), "%016llX\t%uB\t%s\t%s\t%s\t%s\n",
                                 (unsigned long long)c.addr, c.length,
                                 hx::snapshot_group_name(c.group), hx::snapshot_value_kind_name(c.kind),
                                 c.fieldName.empty() ? "-" : c.fieldName.c_str(),
                                 format_diff_value(c, app.snapshotDiffDisplayMode).c_str());
                        out += line;
                    }
                }
                std::string err;
                if (hx::save_file(widen(p), out, &err)) app.toast("saved diff to " + p);
                else app.addlog("save diff failed: " + err);
            }
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Export filtered diff blocks to a .txt or .json file.");
    }

    ImGui::BeginChild("snapdiff", ImVec2(0, 0), true);
    if (ImGui::BeginTable("sdifftbl", 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                             ImGuiTableFlags_ScrollY | ImGuiTableFlags_ScrollX |
                                             ImGuiTableFlags_Resizable)) {
        ImGui::TableSetupColumn("Address", ImGuiTableColumnFlags_WidthFixed, 145);
        ImGui::TableSetupColumn("Module+Offset", ImGuiTableColumnFlags_WidthFixed, 165);
        ImGui::TableSetupColumn("Group", ImGuiTableColumnFlags_WidthFixed, 65);
        ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed, 55);
        ImGui::TableSetupColumn("Old -> New", ImGuiTableColumnFlags_WidthFixed, 320);
        ImGui::TableSetupColumn("Bytes", ImGuiTableColumnFlags_WidthFixed, 48);
        ImGui::TableSetupColumn("First off / field", ImGuiTableColumnFlags_WidthFixed, 125);
        ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, 175);
        ImGui::TableHeadersRow();
        int actionAdd = -1;
        for (size_t i = 0; i < rows.size(); ++i) {
            const SnapshotChange& c = *rows[i];
            ImGui::TableNextRow();
            ImGui::PushID((int)i);
            ImGui::TableSetColumnIndex(0);
            char addrBuf[24];
            snprintf(addrBuf, sizeof(addrBuf), "%016llX", (unsigned long long)c.addr);
            ImGui::Selectable(addrBuf, false, ImGuiSelectableFlags_AllowOverlap);
            const std::string valStr = format_diff_value(c, app.snapshotDiffDisplayMode);
            if (ImGui::BeginPopupContextItem("diffctx")) {
                if (ImGui::MenuItem("Copy address")) {
                    ImGui::SetClipboardText(addrBuf);
                    app.toast("address copied");
                }
                if (!c.module.empty() && ImGui::MenuItem("Copy Module+Offset")) {
                    char mb[160];
                    snprintf(mb, sizeof(mb), "%s+%llX", c.module.c_str(), (unsigned long long)c.moduleOffset);
                    ImGui::SetClipboardText(mb);
                    app.toast("module+offset copied");
                }
                if (ImGui::MenuItem("Copy Old -> New")) {
                    ImGui::SetClipboardText(valStr.c_str());
                    app.toast("diff value copied");
                }
                ImGui::Separator();
                if (ImGui::MenuItem("Add to Trainer")) actionAdd = (int)i;
                if (ImGui::MenuItem("Open in Hex")) {
                    snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)c.addr);
                    app.pendingTab = "Hex";
                }
                if (ImGui::MenuItem("Open in Struct")) {
                    snprintf(app.structAddr, sizeof(app.structAddr), "%llX", (unsigned long long)c.addr);
                    struct_analyze(app, c.addr);
                    app.pendingTab = "Struct";
                }
                ImGui::EndPopup();
            }
            ImGui::TableSetColumnIndex(1);
            if (!c.module.empty()) ImGui::Text("%s+%llX", c.module.c_str(), (unsigned long long)c.moduleOffset);
            else ImGui::TextDisabled("-");
            ImGui::TableSetColumnIndex(2);
            ImGui::TextUnformatted(hx::snapshot_group_name(c.group));
            ImGui::TableSetColumnIndex(3);
            ImGui::TextUnformatted(hx::snapshot_value_kind_name(c.kind));
            ImGui::TableSetColumnIndex(4);
            if (app.snapshotDiffDisplayMode == 1 || c.kind == hx::SnapshotValueKind::Other)
                ImGui::TextDisabled("%s", valStr.c_str());
            else
                ImGui::TextUnformatted(valStr.c_str());
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("%s", format_diff_tooltip(c).c_str());
            ImGui::TableSetColumnIndex(5);
            ImGui::Text("%u", c.length);
            ImGui::TableSetColumnIndex(6);
            ImGui::Text("+%u%s%s", c.offset, c.fieldName.empty() ? "" : "  ", c.fieldName.c_str());
            ImGui::TableSetColumnIndex(7);
            if (ImGui::SmallButton("Add")) actionAdd = (int)i;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("Add this address as a value cheat (int32).");
            ImGui::SameLine();
            if (ImGui::SmallButton("Hex")) {
                snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)c.addr);
                app.pendingTab = "Hex";
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Struct")) {
                snprintf(app.structAddr, sizeof(app.structAddr), "%llX", (unsigned long long)c.addr);
                struct_analyze(app, c.addr);
                app.pendingTab = "Struct";
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
        if (actionAdd >= 0 && actionAdd < (int)rows.size()) {
            const SnapshotChange& c = *rows[(size_t)actionAdd];
            int type = 2;
            if (c.kind == hx::SnapshotValueKind::Float && c.length == 4) type = 4;
            else if (c.kind == hx::SnapshotValueKind::Int && c.length == 8) type = 3;
            add_cheat_from(app, c.addr, type);
            app.toast("snapshot change added to Trainer");
        }
    }
    ImGui::EndChild();
}
