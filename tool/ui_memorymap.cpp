// ui_memorymap.cpp — Memory Map tab renderer (moved verbatim out of app.cpp).
#include "app_state.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

#include <cstdio>

void draw_memorymap_tab(App& app) {
    static bool writableOnly = false;
    if (ImGui::Button("Refresh")) app.regions = app.target.regions();
    ImGui::SameLine();
    ImGui::Checkbox("writable only", &writableOnly);
    ImGui::SameLine();
    ImGui::TextDisabled("%zu regions", app.regions.size());
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.3f, 0.66f, 1.0f, 1), "  exec");
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1), "write");
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(0.85f, 0.86f, 0.9f, 1), "read");
    ImGui::SameLine();
    ImGui::TextColored(ImVec4(1.0f, 0.33f, 0.33f, 1), "guard/none");
    ImGui::BeginChild("regions", ImVec2(0, 0), true);
    if (ImGui::BeginTable("rgn", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_ScrollY)) {
        ImGui::TableSetupColumn("Base");
        ImGui::TableSetupColumn("Size");
        ImGui::TableSetupColumn("Prot");
        ImGui::TableSetupColumn("Type");
        ImGui::TableHeadersRow();
        for (const auto& r : app.regions) {
            uint32_t b = r.protect & 0xFF;
            bool guard = (r.protect & PAGE_GUARD) || b == PAGE_NOACCESS;
            bool exec = b == PAGE_EXECUTE || b == PAGE_EXECUTE_READ ||
                        b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
            bool writ = b == PAGE_READWRITE || b == PAGE_WRITECOPY ||
                        b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
            if (writableOnly && !writ) continue;
            ImVec4 col = guard ? ImVec4(1.0f, 0.33f, 0.33f, 1)
                       : exec  ? ImVec4(0.3f, 0.66f, 1.0f, 1)
                       : writ  ? ImVec4(0.24f, 0.86f, 0.52f, 1)
                               : ImVec4(0.85f, 0.86f, 0.9f, 1);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            char a[32];
            snprintf(a, sizeof(a), "%016llX", (unsigned long long)r.base);
            if (ImGui::Selectable(a, false, ImGuiSelectableFlags_SpanAllColumns))
                { snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)r.base); app.pendingTab = "Hex"; }
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%llu KB", (unsigned long long)(r.size / 1024));
            ImGui::TableSetColumnIndex(2);
            ImGui::TextColored(col, "%s", hx::protect_name(r.protect));
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%s", r.type == MEM_IMAGE ? "image" : r.type == MEM_MAPPED ? "mapped" : "private");
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}
