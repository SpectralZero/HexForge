// ui_settings.cpp — Settings tab and toast overlay (moved verbatim out of app.cpp).
#include "app_state.hpp"
#include "app_utils.hpp"
#include "app_runtime.hpp"
#include "brand.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

#include <shellapi.h>
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <string>

void draw_settings_tab(App& app) {
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "Settings");
    ImGui::TextDisabled("Saved to hexforge.ini next to the exe.");
    ImGui::Separator();

    ImGui::TextUnformatted("Accent color");
    const char* accents[] = { "Violet", "Teal", "Amber", "Crimson" };
    for (int i = 0; i < 4; ++i) {
        ImVec4 col = accent_color(i);
        ImGui::PushStyleColor(ImGuiCol_Button, col);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, col);
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, col);
        if (ImGui::Button(accents[i], ImVec2(90, 0))) {
            app.accent = i;
            StyleHexforge(app.accent);
            save_settings(app);
            app.toast(std::string("accent: ") + accents[i]);
        }
        ImGui::PopStyleColor(3);
        if (i < 3) ImGui::SameLine();
    }

    ImGui::Separator();
    if (ImGui::Checkbox("Default scans to writable memory only", &app.writableOnly)) save_settings(app);
    ImGui::TextDisabled("Writable-only is faster and finds values; untick to also scan read-only/code.");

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

    ImGui::Separator();
    ImGui::TextUnformatted("About");
    ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "%s v%s", hx::kBrandName, hx::kVersion);
    ImGui::TextDisabled("Native memory scanner, Zydis auto-assembler + trampoline hooks, hardware");
    ImGui::TextDisabled("Find Writes, struct dissector, DX11 in-game overlay, and an async Lua engine.");
    ImGui::TextDisabled("By %s - actively developed; issues and pull requests welcome.", hx::kAuthor);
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
    float w = 320, h = 34;
    float x = vp->WorkPos.x + vp->WorkSize.x - w - 20;
    float y = vp->WorkPos.y + vp->WorkSize.y - 20;
    ImVec4 ac = accent_color(app.accent);
    ImU32 border = IM_COL32((int)(ac.x * 255), (int)(ac.y * 255), (int)(ac.z * 255), 220);
    for (size_t i = app.toasts.size(); i-- > 0;) {
        y -= (h + 8);
        ImVec2 p0(x, y), p1(x + w, y + h);
        dl->AddRectFilled(p0, p1, IM_COL32(16, 19, 28, 245), 6.0f);
        dl->AddRect(p0, p1, border, 6.0f, 0, 1.5f);
        dl->AddText(ImVec2(x + 12, y + 9), IM_COL32(230, 232, 240, 255), app.toasts[i].text.c_str());
    }
}
