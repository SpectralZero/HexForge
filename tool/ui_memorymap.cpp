// ui_memorymap.cpp — Memory Map tab renderer (sortable, resizable, copyable regions).
#include "app_state.hpp"
#include "ui_tabs.hpp"
#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

void draw_memorymap_tab(App& app) {
    static bool writableOnly = false;
    if (ImGui::Button("Refresh")) app.regions = app.target.regions();
    ImGui::SameLine();
    ImGui::Checkbox("writable only", &writableOnly);
    ImGui::SameLine();
    if (ImGui::Button("Copy all regions")) {
        std::string out = "Base\tSizeKB\tProt\tType\n";
        char line[128];
        for (const auto& r : app.regions) {
            uint32_t b = r.protect & 0xFF;
            bool writ = b == PAGE_READWRITE || b == PAGE_WRITECOPY ||
                        b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
            if (writableOnly && !writ) continue;
            snprintf(line, sizeof(line), "%016llX\t%llu\t%s\t%s\n",
                     (unsigned long long)r.base, (unsigned long long)(r.size / 1024),
                     hx::protect_name(r.protect),
                     r.type == MEM_IMAGE ? "image" : r.type == MEM_MAPPED ? "mapped" : "private");
            out += line;
        }
        ImGui::SetClipboardText(out.c_str());
        app.toast("regions copied to clipboard");
    }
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

    std::vector<size_t> order;
    order.reserve(app.regions.size());
    for (size_t i = 0; i < app.regions.size(); ++i) {
        uint32_t b = app.regions[i].protect & 0xFF;
        bool writ = b == PAGE_READWRITE || b == PAGE_WRITECOPY ||
                    b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
        if (writableOnly && !writ) continue;
        order.push_back(i);
    }

    ImGui::BeginChild("regions", ImVec2(0, 0), true);
    if (ImGui::BeginTable("rgn", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                        ImGuiTableFlags_ScrollY | ImGuiTableFlags_Resizable |
                                        ImGuiTableFlags_Sortable)) {
        ImGui::TableSetupColumn("Base", ImGuiTableColumnFlags_DefaultSort);
        ImGui::TableSetupColumn("Size");
        ImGui::TableSetupColumn("Prot");
        ImGui::TableSetupColumn("Type");
        ImGui::TableHeadersRow();

        if (ImGuiTableSortSpecs* specs = ImGui::TableGetSortSpecs()) {
            if (specs->SpecsCount > 0) {
                const auto& s = specs->Specs[0];
                const bool asc = s.SortDirection == ImGuiSortDirection_Ascending;
                std::stable_sort(order.begin(), order.end(), [&](size_t ia, size_t ib) {
                    const auto& a = app.regions[ia];
                    const auto& b = app.regions[ib];
                    int cmp = 0;
                    if (s.ColumnIndex == 0) cmp = a.base < b.base ? -1 : (a.base > b.base ? 1 : 0);
                    else if (s.ColumnIndex == 1) cmp = a.size < b.size ? -1 : (a.size > b.size ? 1 : 0);
                    else if (s.ColumnIndex == 2) cmp = strcmp(hx::protect_name(a.protect), hx::protect_name(b.protect));
                    else if (s.ColumnIndex == 3) cmp = a.type < b.type ? -1 : (a.type > b.type ? 1 : 0);
                    return asc ? (cmp < 0) : (cmp > 0);
                });
            }
        }

        for (size_t idx : order) {
            const auto& r = app.regions[idx];
            uint32_t b = r.protect & 0xFF;
            bool guard = (r.protect & PAGE_GUARD) || b == PAGE_NOACCESS;
            bool exec = b == PAGE_EXECUTE || b == PAGE_EXECUTE_READ ||
                        b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
            bool writ = b == PAGE_READWRITE || b == PAGE_WRITECOPY ||
                        b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
            ImVec4 col = guard ? ImVec4(1.0f, 0.33f, 0.33f, 1)
                       : exec  ? ImVec4(0.3f, 0.66f, 1.0f, 1)
                       : writ  ? ImVec4(0.24f, 0.86f, 0.52f, 1)
                               : ImVec4(0.85f, 0.86f, 0.9f, 1);
            ImGui::TableNextRow();
            ImGui::PushID((int)idx);
            ImGui::TableSetColumnIndex(0);
            char a[32];
            snprintf(a, sizeof(a), "%016llX", (unsigned long long)r.base);
            if (ImGui::Selectable(a, false, ImGuiSelectableFlags_SpanAllColumns)) {
                snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)r.base);
                app.pendingTab = "Hex";
            }
            if (ImGui::BeginPopupContextItem("##rgnctx")) {
                if (ImGui::MenuItem("Open in Hex")) {
                    snprintf(app.hexAddr, sizeof(app.hexAddr), "%llX", (unsigned long long)r.base);
                    app.pendingTab = "Hex";
                }
                if (ImGui::MenuItem("Copy base")) {
                    ImGui::SetClipboardText(a);
                    app.toast("base address copied");
                }
                if (ImGui::MenuItem("Copy size (hex)")) {
                    char sb[32];
                    snprintf(sb, sizeof(sb), "0x%llX", (unsigned long long)r.size);
                    ImGui::SetClipboardText(sb);
                    app.toast("region size copied");
                }
                ImGui::EndPopup();
            }
            ImGui::TableSetColumnIndex(1);
            ImGui::Text("%llu KB", (unsigned long long)(r.size / 1024));
            ImGui::TableSetColumnIndex(2);
            ImGui::TextColored(col, "%s", hx::protect_name(r.protect));
            ImGui::TableSetColumnIndex(3);
            ImGui::Text("%s", r.type == MEM_IMAGE ? "image" : r.type == MEM_MAPPED ? "mapped" : "private");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::EndChild();
}
