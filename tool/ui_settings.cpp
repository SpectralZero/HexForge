// ui_settings.cpp — Settings tab and toast overlay (moved verbatim out of app.cpp).
#include "app_state.hpp"
#include "app_utils.hpp"
#include "app_runtime.hpp"
#include "brand.hpp"
#include "embedded_runtime.hpp"
#include "update_check.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

#include <shellapi.h>
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>

void draw_settings_tab(App& app) {
    ImGui::TextColored(accent_color(0), "Settings");
    ImGui::TextDisabled("Config file: %s", w2u(exe_dir() + L"hexforge.ini").c_str());
    ImGui::Separator();

    ui_section_header("Appearance", "Nine curated dark RE-tool palettes (Obsidian default)");
    const float cardW = 172.0f, cardH = 62.0f;
    for (int i = 0; i < hx::theme_count(); ++i) {
        const hx::Theme& t = hx::theme_at(i);
        ImGui::PushID(i);
        const ImVec2 p = ImGui::GetCursorScreenPos();
        ImGui::InvisibleButton("##themecard", ImVec2(cardW, cardH));
        const bool hovered = ImGui::IsItemHovered();
        const bool selected = app.theme == (hx::ThemeId)i;
        ImDrawList* dl = ImGui::GetWindowDrawList();
        const ImU32 accent = ImGui::GetColorU32(hx::brand_accent());
        const ImVec2 p1(p.x + cardW, p.y + cardH);
        dl->AddRectFilled(p, p1, ImGui::GetColorU32(t.bg), 6.0f);
        dl->AddRect(p, p1, selected ? accent : ImGui::GetColorU32(t.border), 6.0f, 0,
                    selected ? 2.0f : 1.0f);
        dl->AddRectFilled(ImVec2(p.x + 10, p.y + cardH - 22), ImVec2(p1.x - 10, p.y + cardH - 10),
                          ImGui::GetColorU32(t.surface), 4.0f);
        // Mini syntax token preview dots inside the surface bar.
        const float dotY = p.y + cardH - 16.0f;
        dl->AddCircleFilled(ImVec2(p.x + 22, dotY), 3.5f, ImGui::GetColorU32(t.synKeyword));
        dl->AddCircleFilled(ImVec2(p.x + 34, dotY), 3.5f, ImGui::GetColorU32(t.synReg));
        dl->AddCircleFilled(ImVec2(p.x + 46, dotY), 3.5f, ImGui::GetColorU32(t.synNumber));
        dl->AddCircleFilled(ImVec2(p.x + 58, dotY), 3.5f, ImGui::GetColorU32(t.synLabel));
        dl->AddCircleFilled(ImVec2(p1.x - 20, p.y + 18), 7.0f, accent);
        dl->AddText(ImVec2(p.x + 10, p.y + 10), ImGui::GetColorU32(t.text), t.name);
        if (hovered) {
            dl->AddRect(p, p1, accent, 6.0f, 0, 1.0f);
            if (t.description && t.description[0])
                ImGui::SetTooltip("%s — %s", t.name, t.description);
        }
        if (ImGui::IsItemClicked()) {
            app.theme = (hx::ThemeId)i;
            hx::apply_theme(app.theme);
            save_settings(app);
            app.toast(std::string("theme: ") + t.name);
        }
        ImGui::PopID();
        if (i % 3 != 2 && i + 1 < hx::theme_count()) ImGui::SameLine();
    }
    ImGui::TextDisabled("Fonts: Inter (UI) + JetBrains Mono (code). Brand violet #7D5CFF is fixed.");

    ImGui::Separator();
    if (ImGui::Checkbox("Default scans to writable memory only", &app.writableOnly)) save_settings(app);
    ImGui::TextDisabled("Writable-only is faster and finds values; untick to also scan read-only/code.");

    ui_section_header("Hardware-Aware Limits", "Scaled to host RAM at startup");
    {
        const hx::HostMemoryInfo mem = hx::host_memory_info();
        const size_t recMb = hx::recommended_snapshot_cap_bytes(mem.totalBytes) / (1024u * 1024u);
        const int maxCapMb = (int)(hx::max_snapshot_cap_bytes(mem.totalBytes) / (1024u * 1024u));
        const int minCapMb = (int)(hx::kSnapshotMinCap / (1024u * 1024u));
        if (mem.ok) {
            ImGui::TextDisabled("Available memory: %.1f GB \xC2\xB7 Recommended cap: %zu MB",
                                (double)mem.availBytes / (1024.0 * 1024.0 * 1024.0), recMb);
        }
        int capMb = (int)app.snapshotCapMb;
        if (capMb > maxCapMb) capMb = maxCapMb;
        if (capMb < minCapMb) capMb = minCapMb;
        ImGui::SetNextItemWidth(220);
        if (ImGui::SliderInt("snapshot size cap (MB)", &capMb, minCapMb, maxCapMb)) {
            if (capMb > 2048 && app.snapshotCapMb <= 2048) {
                app.snapshotCapPendingMb = capMb;
                app.snapshotCapConfirmOpen = true;
            } else {
                app.snapshotCapMb = (size_t)capMb;
                save_settings(app);
            }
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("Use recommended")) {
            if (recMb > 2048 && app.snapshotCapMb <= 2048) {
                app.snapshotCapPendingMb = (int)recMb;
                app.snapshotCapConfirmOpen = true;
            } else {
                app.snapshotCapMb = recMb;
                save_settings(app);
            }
        }
        if (app.snapshotCapConfirmOpen) {
            ImGui::OpenPopup("Confirm large snapshot cap");
            app.snapshotCapConfirmOpen = false;
        }
        if (ImGui::BeginPopupModal("Confirm large snapshot cap", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
            const int n = app.snapshotCapPendingMb;
            ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "Large snapshot cap (%d MB)", n);
            ImGui::TextWrapped("Capturing %d MB writes %d MB to disk in %%LOCALAPPDATA%%\\HexForge\\snapshots "
                               "(2x disk for two snapshots). Streaming capture and memory-mapped diff keep peak RAM "
                               "under ~40 MB. Continue?",
                               n, n);
            ImGui::Separator();
            if (ImGui::Button("Cancel", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape))
                ImGui::CloseCurrentPopup();
            ImGui::SameLine();
            if (ui_primary_button("Continue", ImVec2(120, 0))) {
                app.snapshotCapMb = (size_t)n;
                save_settings(app);
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        ImGui::TextDisabled("Whole-process snapshots above this size or >80%% of available RAM are refused.\n"
                            "Snapshots are stored under %%LOCALAPPDATA%%\\HexForge\\snapshots.");

        ImGui::SetNextItemWidth(220);
        if (ImGui::SliderInt("trace ring capacity", &app.traceRingCap, 4096, 65536)) {
            app.traceRingCap = (app.traceRingCap / 1024) * 1024;
            if (app.traceRingCap < 4096) app.traceRingCap = 4096;
            if (app.traceRingCap > 65536) app.traceRingCap = 65536;
            save_settings(app);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Number of recent call hits retained in the runtime lock-free trace ring (4096-65536).");

        ImGui::SetNextItemWidth(220);
        const char* scanCapFmt = app.scanCapMillions == 0 ? "Auto (RAM-aware)" : "%d M candidates";
        if (ImGui::SliderInt("scan candidate cap", &app.scanCapMillions, 0, 96, scanCapFmt)) {
            save_settings(app);
        }
        if (app.scanCapMillions > 4) {
            ImGui::SameLine();
            ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "(~%d MB RAM per unknown scan)",
                               app.scanCapMillions * 16);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Maximum candidates stored by an unknown first scan (0 = Auto sized to 25%% of free RAM).");

        if (ImGui::Button("Reset limits to defaults")) {
            app.snapshotCapMb = recMb;
            app.traceRingCap = 16384;
            app.scanCapMillions = 0;
            save_settings(app);
            app.toast("limits reset to hardware defaults");
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Resets snapshot cap to recommended (%zu MB), trace ring to 16384, and scan cap to Auto.", recMb);
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Expert mode");
    bool expert = app.expertMode;
    if (ImGui::Checkbox("Expert mode (advanced features pre-acknowledged)", &expert)) {
        if (expert) app.expertPromptOpen = true;   // confirm before enabling
        else { app.expertMode = false; save_settings(app); app.toast("expert mode off"); }
    }
    ImGui::TextDisabled("When on, dangerous features (raw detours, unchecked code replacement) are\n"
                        "allowed after a single acceptance instead of being blocked per item. You can still\n"
                        "be prompted per item. Turning it off does not disarm anything already applied.");
    if (app.expertMode)
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.3f, 1), "Expert mode is ON - the target may be corrupted by your own patches.");
    if (app.expertPromptOpen) {
        ImGui::OpenPopup("Confirm expert mode");
        app.expertPromptOpen = false;
    }
    if (ImGui::BeginPopupModal("Confirm expert mode", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.3f, 1),
                           "Advanced Feature: this may crash or corrupt the target.");
        ImGui::TextWrapped("Expert mode removes per-item acknowledgement blockers for dangerous "
                           "features. You accept responsibility for any damage. Nothing here is "
                           "certified for arbitrary code.");
        ImGui::Separator();
        if (ImGui::Button("I understand the risk", ImVec2(200, 0))) {
            app.expertMode = true;
            save_settings(app);
            app.addlog("expert mode ON (risk acknowledged)");
            ImGui::CloseCurrentPopup();
        }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(90, 0))) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Speedhack (experimental clock scaling)");
    static float speedRate = 1.0f;
    ImGui::SetNextItemWidth(220);
    ImGui::SliderFloat("##speed", &speedRate, 0.25f, 4.0f, "%.2fx");
    ImGui::SameLine();
    if (!app.rt.connected() || !app.expertMode) ImGui::BeginDisabled();
    if (ImGui::Button("Apply speed")) {
        char code[128];
        snprintf(code, sizeof(code), "umf.speed(%.3f)", (double)speedRate);
        lua_submit(app, code, false);
        app.addlog("speedhack: requesting " + std::to_string(speedRate).substr(0, 4) + "x (experimental)");
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset clock")) {
        lua_submit(app, "umf.speed_off()", false);
        app.addlog("speedhack: clock restored");
    }
    if (!app.rt.connected() || !app.expertMode) ImGui::EndDisabled();
    if (!app.expertMode)
        ImGui::TextColored(ImVec4(1, 0.71f, 0.33f, 1), "Enable Expert mode above to unlock the speedhack.");
    ImGui::TextDisabled("Hooks QueryPerformanceCounter/GetTickCount64/GetTickCount. Audio and physics can\n"
                        "desync. Requires the injected runtime; rate is clamped to 0.25x..4x.");

    ImGui::Separator();
    ImGui::TextUnformatted("Rights");
    ImGui::TextColored(hx::is_elevated() ? ImVec4(0.24f, 0.86f, 0.52f, 1) : ImVec4(1, 0.71f, 0.33f, 1),
                       hx::is_elevated() ? "Running elevated (full access)" : "Not elevated - some targets need admin");

    ui_section_header("About & Updates");
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "%s v%s", hx::kBrandName, hx::kVersion);
    {
        static std::mutex updMu;
        static hx::UpdateCheckResult updRes;
        static std::atomic<bool> updBusy{false};
        const bool checking = updBusy.load();
        if (checking) ImGui::BeginDisabled();
        if (ImGui::Button(checking ? "Checking..." : "Check for Update")) {
            updBusy = true;
            {
                std::lock_guard<std::mutex> lk(updMu);
                updRes = {};
                updRes.state = hx::UpdateState::Checking;
                updRes.message = "Checking GitHub Releases...";
            }
            std::thread([]() {
                auto r = hx::check_for_update_https(
                    "https://api.github.com/repos/SpectralZero/HexForge/releases/latest",
                    hx::kVersion);
                {
                    std::lock_guard<std::mutex> lk(updMu);
                    updRes = std::move(r);
                }
                updBusy = false;
            }).detach();
        }
        if (checking) ImGui::EndDisabled();
        hx::UpdateCheckResult snap;
        {
            std::lock_guard<std::mutex> lk(updMu);
            snap = updRes;
        }
        if (snap.state != hx::UpdateState::Idle) {
            ImGui::SameLine();
            ImVec4 col = ImVec4(0.65f, 0.70f, 0.78f, 1.0f);
            if (snap.state == hx::UpdateState::UpToDate)        col = ImVec4(0.24f, 0.86f, 0.52f, 1.0f);
            if (snap.state == hx::UpdateState::UpdateAvailable) col = ImVec4(1.0f, 0.78f, 0.25f, 1.0f);
            if (snap.state == hx::UpdateState::Error)           col = ImVec4(1.0f, 0.45f, 0.35f, 1.0f);
            ImGui::TextColored(col, "%s", snap.message.c_str());
            if (snap.state == hx::UpdateState::UpdateAvailable && !snap.releaseUrl.empty()) {
                ImGui::SameLine();
                if (ImGui::SmallButton("Open Release Page")) hx::open_https_url(snap.releaseUrl);
            }
        }
    }
    ImGui::TextDisabled("Global hotkeys: Insert = hide/show in-game overlay | Ctrl+Shift+Insert = bring Studio to front | Ctrl+Insert = bring Trainer to front.");
    ImGui::TextDisabled("For any Windows process you own or are authorized to analyze.");
    ImGui::TextDisabled("Native memory scanner, Zydis auto-assembler + trampoline hooks, hardware Find Writes,");
    ImGui::TextDisabled("snapshots/semantic diff, cheat health/versioning, entity clustering, call tracer,");
    ImGui::TextDisabled("struct dissector, DX11 overlay, async Lua engine, and one-file standalone trainers.");
    ImGui::TextDisabled("By %s - actively developed; issues and pull requests welcome.",
                        hx::kAuthor);
    if (ImGui::CollapsingHeader("Bundled fonts and OFL licences")) {
        ImGui::TextWrapped("Inter and JetBrains Mono are bundled under the SIL Open Font License 1.1 "
                           "and embedded into exported trainers.");
        static bool oflLoaded = false;
        static std::string interOfl;
        static std::string monoOfl;
        if (!oflLoaded) {
            hx::bundled_text_resource(hx::kResInterOfl, L"assets\\fonts\\Inter-OFL.txt", interOfl);
            hx::bundled_text_resource(hx::kResMonoOfl, L"assets\\fonts\\JetBrainsMono-OFL.txt", monoOfl);
            oflLoaded = true;
        }
        if (!interOfl.empty()) {
            ImGui::TextDisabled("Inter-OFL.txt");
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.08f, 0.09f, 0.12f, 0.7f));
            ImGui::BeginChild("##inter-ofl-studio", ImVec2(0, 120), ImGuiChildFlags_Borders);
            ImGui::TextWrapped("%s", interOfl.c_str());
            ImGui::EndChild();
            ImGui::PopStyleColor();
        }
        if (!monoOfl.empty()) {
            ImGui::TextDisabled("JetBrainsMono-OFL.txt");
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.08f, 0.09f, 0.12f, 0.7f));
            ImGui::BeginChild("##mono-ofl-studio", ImVec2(0, 120), ImGuiChildFlags_Borders);
            ImGui::TextWrapped("%s", monoOfl.c_str());
            ImGui::EndChild();
            ImGui::PopStyleColor();
        }
    }
    ImGui::Separator();
    // Community / support: real, clickable links so the repo is discoverable from
    // inside the tool. ShellExecute avoids any dependency on the host framework.
    auto open_url = [](const char* url) {
        if (!url || !url[0]) return;
        int n = MultiByteToWideChar(CP_UTF8, 0, url, -1, nullptr, 0);
        std::wstring w(n, 0);
        MultiByteToWideChar(CP_UTF8, 0, url, -1, w.data(), n);
        if (!w.empty() && w.back() == L'\0') w.pop_back();
        ShellExecuteW(nullptr, L"open", w.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    };
    if (ImGui::Button("GitHub repository", ImVec2(180, 0))) open_url(hx::kRepoUrl);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", hx::kRepoUrl);
    if (hx::kDiscordUrl[0]) {
        ImGui::SameLine();
        if (ImGui::Button("Discord community", ImVec2(180, 0))) open_url(hx::kDiscordUrl);
    } else {
        ImGui::SameLine();
        ImGui::TextDisabled("Discord community: coming soon");
    }
    ImGui::TextDisabled("Report bugs and track the roadmap on GitHub. HexForge keeps evolving:");
    ImGui::TextDisabled("found a problem? open an issue; have a fix? send a pull request.");
}

void draw_toasts(App& app) {
    double now = (double)GetTickCount64() / 1000.0;
    app.toasts.erase(std::remove_if(app.toasts.begin(), app.toasts.end(),
                                    [&](const App::Toast& t) { return t.expire < now; }),
                     app.toasts.end());
    if (app.toasts.empty()) return;
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const hx::Theme& theme = hx::theme_of(app.theme);
    const ImVec4 accent = hx::brand_accent();
    float w = 320, h = 34;
    float x = vp->WorkPos.x + vp->WorkSize.x - w - 20;
    float y = vp->WorkPos.y + vp->WorkSize.y - 20;
    for (size_t i = app.toasts.size(); i-- > 0;) {
        const App::Toast& toast = app.toasts[i];
        y -= (h + 8);
        float fade = 1.0f;
        if (now - toast.start < 0.15) fade = (float)((now - toast.start) / 0.15);
        if (toast.expire - now < 0.4) fade = (std::min)(fade, (float)((toast.expire - now) / 0.4));
        fade = (std::max)(0.0f, (std::min)(1.0f, fade));
        ImVec2 p0(x, y), p1(x + w, y + h);
        auto fade_col = [&](ImVec4 c, float mul = 1.0f) {
            c.w *= fade * mul;
            return ImGui::GetColorU32(c);
        };
        const ImU32 surf = fade_col(theme.surface, 0.98f);
        const ImU32 border = fade_col(accent);
        const ImU32 text = fade_col(theme.text);
        dl->AddRectFilled(p0, p1, surf, 6.0f);
        dl->AddRect(p0, p1, border, 6.0f, 0, 1.5f);
        dl->AddText(ImVec2(x + 12, y + 9), text, toast.text.c_str());
    }
}
