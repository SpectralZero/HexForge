// ui_trace.cpp — Trace tab: function call tracer UI (ADR-034).
// Starts/stops the C-level trace backend in the injected runtime over IPC,
// then shows per-register top-5 histograms with small bar charts, return
// histogram, strong correlations and timing. Saves JSON to
// %LOCALAPPDATA%\HexForge\traces\trace-<fn>.json on stop.
#include "app_state.hpp"
#include "app_utils.hpp"
#include "ui_tabs.hpp"

#include "imgui.h"

#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdio>
#include <cctype>
#include <fstream>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

std::string trace_directory_utf8() {
    wchar_t local[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH);
    std::wstring root = (n && n < MAX_PATH) ? std::wstring(local, n) : L".";
    std::wstring hfDir = root + L"\\HexForge";
    std::wstring traceDir = hfDir + L"\\traces";
    CreateDirectoryW(hfDir.c_str(), nullptr);
    CreateDirectoryW(traceDir.c_str(), nullptr);
    return w2u(traceDir) + "\\";
}

bool json_find_string_after(const std::string& s, const std::string& key, std::string& out) {
    std::string pat = "\"" + key + "\"";
    size_t p = s.find(pat);
    if (p == std::string::npos) return false;
    p = s.find(':', p + pat.size());
    if (p == std::string::npos) return false;
    ++p;
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t')) ++p;
    if (p >= s.size()) return false;
    if (s[p] == '"') {
        ++p;
        size_t e = s.find('"', p);
        if (e == std::string::npos) return false;
        out = s.substr(p, e - p);
        return true;
    }
    size_t e = p;
    while (e < s.size() && (isdigit((unsigned char)s[e]) || s[e] == '-' || s[e] == '.' || s[e] == 'e' ||
                            s[e] == 'E' || s[e] == '+')) ++e;
    out = s.substr(p, e - p);
    return !out.empty();
}

// Extract the "message" of a JSON-RPC error object, or empty when not an error.
std::string rpc_error_message(const std::string& raw) {
    if (raw.find("\"error\"") == std::string::npos) return {};
    std::string msg;
    if (json_find_string_after(raw, "message", msg)) return msg;
    return "runtime error";
}

// Unwrap {"jsonrpc":"2.0","id":N,"result":{...}} to the inner {...} object.
std::string unwrap_rpc_result(const std::string& raw) {
    std::string body = raw;
    size_t rp = body.find("\"result\":");
    if (rp != std::string::npos) {
        body = body.substr(rp + 9);
        while (!body.empty() && (body.back() == '\n' || body.back() == '\r' || body.back() == ' '))
            body.pop_back();
        if (!body.empty() && body.back() == '}') body.pop_back();
    }
    while (!body.empty() && (body.back() == '\n' || body.back() == '\r' || body.back() == ' '))
        body.pop_back();
    return body;
}

void reveal_trace_path(const std::string& path) {
    if (path.empty()) return;
    const std::wstring w = u2w(path);
    const std::wstring args = L"/select,\"" + w + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

std::string trace_function_slug(const std::string& input) {
    std::string out;
    for (char c : input) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) out.push_back(c);
        else if (c == '+' || c == '-' || c == '.') out.push_back('_');
        else if (c == '_') out.push_back('_');
    }
    if (out.size() > 48) out.resize(48);
    if (out.empty()) out = "fn";
    return out;
}

bool save_trace_json(App& app, const std::string& fnLabel) {
    const std::string raw = app.traceJson;
    const std::string rpcErr = rpc_error_message(raw);
    if (!rpcErr.empty()) {
        app.traceStatus = "could not fetch trace JSON: " + rpcErr;
        app.addlog("trace: " + app.traceStatus);
        app.toast("trace JSON failed: " + rpcErr);
        return false;
    }
    std::string body = unwrap_rpc_result(raw);
    if (body.empty() || body.front() != '{' || body.find("\"timing\"") == std::string::npos) {
        app.traceStatus = "could not fetch trace JSON: runtime returned no trace data";
        app.addlog("trace: " + app.traceStatus);
        return false;
    }
    std::string dir = trace_directory_utf8();
    std::string path = dir + "trace-" + trace_function_slug(fnLabel) + ".json";
    std::ofstream ofs(u2w(path), std::ios::binary | std::ios::trunc);
    if (!ofs) {
        app.traceStatus = "could not write " + path + " (directory or file is not writable)";
        app.addlog("trace: " + app.traceStatus);
        return false;
    }
    ofs.write(body.data(), (std::streamsize)body.size());
    ofs.close();
    if (!ofs) {
        app.traceStatus = "could not finish writing " + path;
        app.addlog("trace: " + app.traceStatus);
        return false;
    }
    app.traceJsonPath = path;
    app.traceLastPath = path;
    app.traceJson = body;
    return true;
}

const char* reg_name(int reg) {
    static const char* names[9] = {"rcx", "rdx", "r8", "r9", "xmm0", "xmm1", "xmm2", "xmm3", "rax"};
    return reg >= 0 && reg < 9 ? names[reg] : "?";
}

void draw_bar_row(const char* label, uint64_t value, uint64_t count, double fraction, int rowId) {
    ImGui::PushID(rowId);
    char txt[96];
    snprintf(txt, sizeof(txt), "%s = %llu (0x%llX)", label, (unsigned long long)value, (unsigned long long)value);
    ImGui::Selectable(txt, false, ImGuiSelectableFlags_AllowOverlap, ImVec2(240, 0));
    if (ImGui::BeginPopupContextItem("trrow")) {
        if (ImGui::MenuItem("Copy value (hex)")) {
            char b[32];
            snprintf(b, sizeof(b), "%llX", (unsigned long long)value);
            ImGui::SetClipboardText(b);
        }
        if (ImGui::MenuItem("Copy value (dec)")) {
            char b[32];
            snprintf(b, sizeof(b), "%llu", (unsigned long long)value);
            ImGui::SetClipboardText(b);
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine(255);
    ImGui::Text("x%llu", (unsigned long long)count);
    ImGui::SameLine(315);
    ImGui::ProgressBar((float)fraction, ImVec2(160, 0), "");
    ImGui::PopID();
}

} // namespace

void draw_trace_tab(App& app) {
    bool connected = app.rt.connected();
    ui_section_header("Function Call Tracer", "Observation-only C-speed detour with histograms, timing, and Trace Diff");
    ImGui::TextDisabled("Per-register argument histograms, return correlation and timing at C speed. "
                        "Observation-only: arguments are never modified and the original is never skipped.");

    ImGui::SetNextItemWidth(260);
    ImGui::InputTextWithHint("##tracefn", "function: 0x... or module+offset (re3.exe+1A2B)", app.traceAddr,
                             sizeof(app.traceAddr));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(110);
    ImGui::InputInt("max calls (0 = all)", &app.traceMaxCalls);
    if (app.traceMaxCalls < 0) app.traceMaxCalls = 0;
    ImGui::SameLine();
    if (!connected) ImGui::BeginDisabled();
    if (!app.traceRunning) {
        if (ui_primary_button("Start trace")) {
            // Resolve "module+offset" against the attached modules or a hex address.
            uint64_t addr = 0;
            std::string label = app.traceAddr;
            if (parse_hex_uint(app.traceAddr, addr) && addr) {
                // ok
            } else {
                std::string text = app.traceAddr;
                size_t plus = text.find('+');
                if (plus != std::string::npos && app.target.attached()) {
                    std::string modName = text.substr(0, plus);
                    uint64_t off = 0;
                    if (parse_hex_uint(text.substr(plus + 1), off)) {
                        for (const auto& m : app.target.modules()) {
                            std::string mn = w2u(m.name);
                            if (!_stricmp(mn.c_str(), modName.c_str())) {
                                addr = m.base + (uintptr_t)off;
                                break;
                            }
                        }
                    }
                }
            }
            if (!addr) {
                app.addlog("trace refused: enter a hex address or module+offset");
                app.traceStatus = "invalid function address";
            } else {
                char params[256];
                snprintf(params, sizeof(params), "{\"address\":\"%llX\",\"maxCalls\":\"%d\",\"ringCap\":\"%d\"}",
                         (unsigned long long)addr, app.traceMaxCalls, app.traceRingCap);
                std::string err;
                std::string res = app.rt.call("traceStart", params, err);
                bool ok = !res.empty() && res.find("\"ok\":true") != std::string::npos;
                if (ok) {
                    app.traceRunning = true;
                    app.traceLabel = label;
                    app.traceJsonPath.clear();
                    app.traceStatus = "tracing " + label + "...";
                    app.addlog("trace started at " + label);
                } else {
                    app.traceStatus = "trace start failed: " + (err.empty() ? std::string("runtime refused") : err);
                    app.toast("trace start failed");
                }
            }
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("Starts manual recording; click Stop trace to end recording and view results.");
    } else {
        if (ImGui::Button("Stop trace")) {
            std::string err;
            std::string res = app.rt.call("traceStop", "null", err);
            app.traceRunning = false;
            if (!res.empty()) {
                std::string recorded;
                if (json_find_string_after(res, "recorded", recorded))
                    app.traceRecorded = atoi(recorded.c_str());
                std::string err2;
                std::string json = app.rt.call("traceJson", "null", err2);
                if (!json.empty()) {
                    app.traceJson = json;   // raw reply; save_trace_json unwraps and validates
                } else {
                    app.traceJson.clear();
                }
                save_trace_json(app, app.traceLabel.empty() ? app.traceAddr : app.traceLabel);
                if (!app.traceJsonPath.empty()) app.traceStatus = "stopped; saved " + app.traceJsonPath;
                else app.traceStatus = "stopped; " + app.traceStatus;
            } else {
                app.traceStatus = "stop failed: " + err;
            }
        }
    }
    if (!connected) ImGui::EndDisabled();
    if (!connected) ImGui::TextDisabled("Runtime not connected - inject it from the Runtime tab first.");
    ImGui::SameLine();
    if (ImGui::Button("Clear")) {
        if (connected && !app.traceRunning) {
            std::string err;
            app.rt.call("traceReset", "null", err);
        }
        app.traceJson.clear();
        app.traceJsonPath.clear();
        app.traceRecorded = 0;
        app.traceStatus = "cleared";
    }
    if (!app.traceJson.empty()) {
        ImGui::SameLine();
        if (ImGui::Button("Save trace JSON")) {
            if (save_trace_json(app, app.traceLabel.empty() ? app.traceAddr : app.traceLabel)) {
                app.traceStatus = "saved " + app.traceJsonPath;
                app.toast("trace JSON saved");
            }
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Write the captured trace JSON to %%LOCALAPPDATA%%\\HexForge\\traces\\.");
        ImGui::SameLine();
        if (ImGui::Button("Save JSON As...")) {
            std::string def = "trace-" + trace_function_slug(app.traceLabel.empty() ? app.traceAddr : app.traceLabel) + ".json";
            std::string picked = pick_file(true, L"JSON (*.json)\0*.json\0All files\0*.*\0", L"json", widen(def).c_str());
            if (!picked.empty()) {
                std::ofstream ofs(u2w(picked), std::ios::binary | std::ios::trunc);
                if (ofs && ofs.write(app.traceJson.data(), (std::streamsize)app.traceJson.size())) {
                    app.traceJsonPath = picked;
                    app.traceLastPath = picked;
                    app.traceStatus = "saved " + picked;
                    app.addlog("trace: saved " + picked);
                    app.toast("trace JSON saved");
                } else {
                    app.traceStatus = "could not write " + picked;
                    app.toast("save failed");
                }
            }
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Choose a folder and file name to save the trace JSON.");
    }
    ImGui::TextDisabled("%s", app.traceStatus.c_str());
    if (app.traceRunning) {
        ImGui::SameLine();
        ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1), "(recording - click Stop trace to end)");
    }
    if (!app.traceLastPath.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("| Last: %s", app.traceLastPath.c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", app.traceLastPath.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("Reveal in Explorer")) reveal_trace_path(app.traceLastPath);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Open the folder and select the file.\n%s", app.traceLastPath.c_str());
    }

    if (app.traceJson.empty()) {
        ImGui::Separator();
        ImGui::TextDisabled("Start a trace on a function, let it run, then Stop to see histograms, "
                            "return values, strong correlations and timing.");
        return;
    }

    // ── analysis view parsed directly from the runtime JSON ───────────────
    const std::string& j = app.traceJson;
    ImGui::Separator();
    std::string countStr, minNs, avgNs, maxNs, fnAddr, recordedStr, capStr, dropStr;
    json_find_string_after(j, "count", countStr);
    json_find_string_after(j, "recorded", recordedStr);
    json_find_string_after(j, "capacity", capStr);
    json_find_string_after(j, "dropped", dropStr);
    json_find_string_after(j, "function", fnAddr);
    json_find_string_after(j, "minNs", minNs);
    json_find_string_after(j, "avgNs", avgNs);
    json_find_string_after(j, "maxNs", maxNs);
    if (!fnAddr.empty() && fnAddr != "0x0") {
        uintptr_t fnVal = 0;
        if (fnAddr.size() > 2 && fnAddr[0] == '0' && (fnAddr[1] == 'x' || fnAddr[1] == 'X'))
            fnVal = (uintptr_t)strtoull(fnAddr.c_str() + 2, nullptr, 16);
        const std::string sym = fnVal ? app.symbols.format(fnVal) : std::string();
        ImGui::Text("Traced function: %s%s%s", fnAddr.c_str(),
                    app.traceLabel.empty() ? "" : ("  (" + app.traceLabel + ")").c_str(),
                    sym.empty() ? "" : ("  [" + sym + "]").c_str());
    }
    const uint64_t dropped = dropStr.empty() ? 0 : strtoull(dropStr.c_str(), nullptr, 10);
    ImGui::Text("Calls recorded: %s", countStr.c_str());
    if (!recordedStr.empty() && !capStr.empty()) {
        ImGui::SameLine();
        if (dropped > 0) {
            ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "(%s/%s - drops: %llu)",
                               recordedStr.c_str(), capStr.c_str(), (unsigned long long)dropped);
            if (ImGui::IsItemHovered())
                ImGui::SetTooltip("Ring buffer wrapped; oldest %llu call(s) were overwritten. Raise Trace ring capacity in Settings (up to 65536).",
                                  (unsigned long long)dropped);
        } else {
            ImGui::TextDisabled("(%s/%s)", recordedStr.c_str(), capStr.c_str());
        }
    }
    ImGui::SameLine();
    ImGui::TextDisabled("entry-to-entry timing min %s ns / avg %s ns / max %s ns",
                        minNs.empty() ? "0" : minNs.c_str(), avgNs.empty() ? "0" : avgNs.c_str(),
                        maxNs.empty() ? "0" : maxNs.c_str());
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Gap between consecutive call entries (not the duration of the traced function).");

    // C1: Differential Call Tracer (ADR-044) — Baseline A vs Action B
    if (ImGui::SmallButton("Save as Baseline A")) {
        app.traceBaselineJson = j;
        app.traceDiffRows.clear();
        app.toast("trace saved as Baseline A");
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Save this trace as Baseline A (idle/background), then record Action B and click Diff.");
    ImGui::SameLine();
    if (app.traceBaselineJson.empty()) ImGui::BeginDisabled();
    if (ImGui::SmallButton("Diff vs Baseline A")) {
        app.traceDiffRows = hx::diff_trace_json(app.traceBaselineJson, j);
        app.toast("trace diff: " + std::to_string(app.traceDiffRows.size()) + " highlighted value(s)");
    }
    if (app.traceBaselineJson.empty()) ImGui::EndDisabled();
    if (!app.traceBaselineJson.empty()) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear Baseline")) {
            app.traceBaselineJson.clear();
            app.traceDiffRows.clear();
        }
    }

    ImGui::BeginChild("traceanalysis", ImVec2(0, 0), true);
    if (!app.traceDiffRows.empty()) {
        ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1.0f),
                           "Differential Trace (Action B vs Baseline A): %zu value(s)", app.traceDiffRows.size());
        if (ImGui::BeginTable("trdiff", 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders | ImGuiTableFlags_Resizable)) {
            ImGui::TableSetupColumn("Reg", ImGuiTableColumnFlags_WidthFixed, 50);
            ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthFixed, 150);
            ImGui::TableSetupColumn("A", ImGuiTableColumnFlags_WidthFixed, 55);
            ImGui::TableSetupColumn("B", ImGuiTableColumnFlags_WidthFixed, 55);
            ImGui::TableSetupColumn("Signal", ImGuiTableColumnFlags_WidthFixed, 95);
            ImGui::TableSetupColumn("Actions");
            ImGui::TableHeadersRow();
            for (size_t di = 0; di < app.traceDiffRows.size() && di < 40; ++di) {
                const auto& r = app.traceDiffRows[di];
                ImGui::TableNextRow();
                ImGui::PushID((int)(70000 + di));
                ImGui::TableSetColumnIndex(0); ImGui::TextUnformatted(r.reg.c_str());
                ImGui::TableSetColumnIndex(1); ImGui::Text("0x%llX", (unsigned long long)r.value);
                ImGui::TableSetColumnIndex(2); ImGui::Text("%llu", (unsigned long long)r.countA);
                ImGui::TableSetColumnIndex(3); ImGui::Text("%llu", (unsigned long long)r.countB);
                ImGui::TableSetColumnIndex(4);
                if (r.exclusiveB)
                    ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1.0f), "ONLY IN B");
                else
                    ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "%.1fx spike", r.ratio);
                ImGui::TableSetColumnIndex(5);
                if (r.value >= 0x10000 && ImGui::SmallButton("Struct")) {
                    snprintf(app.structAddr, sizeof(app.structAddr), "%llX", (unsigned long long)r.value);
                    app.pendingTab = "Struct";
                }
                if (r.value >= 0x10000) {
                    ImGui::SameLine();
                    if (ImGui::SmallButton("Cluster")) {
                        cluster_start(app, (uintptr_t)r.value);
                        app.pendingTab = "Cluster";
                    }
                    ImGui::SameLine();
                }
                if (ImGui::SmallButton("Copy Lua filter")) {
                    char fb[128];
                    snprintf(fb, sizeof(fb), "if %s == 0x%llX then\n  -- action B match\nend",
                             r.reg.c_str(), (unsigned long long)r.value);
                    ImGui::SetClipboardText(fb);
                    app.toast("Lua filter copied");
                }
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::Separator();
    }
    // Registers: for each register, read the "top":[{value,count}...] entries.
    for (int reg = 0; reg < 9; ++reg) {
        std::string key = std::string("\"") + reg_name(reg) + "\"";
        size_t kp = j.find(key);
        if (kp == std::string::npos) continue;
        size_t top = j.find("\"top\":", kp);
        if (top == std::string::npos) continue;
        size_t arrStart = j.find('[', top);
        size_t arrEnd = j.find(']', arrStart);
        if (arrStart == std::string::npos || arrEnd == std::string::npos) continue;
        std::string arr = j.substr(arrStart, arrEnd - arrStart);
        struct Entry { uint64_t value = 0, count = 0; };
        std::vector<Entry> entries;
        uint64_t maxCount = 1;
        size_t p = 0;
        while ((p = arr.find("\"value\":", p)) != std::string::npos) {
            size_t vq = arr.find('"', p + 8);
            size_t ve = arr.find('"', vq + 1);
            size_t cp = arr.find("\"count\":", ve);
            size_t ce = cp == std::string::npos ? std::string::npos : arr.find('}', cp);
            if (vq == std::string::npos || ve == std::string::npos || cp == std::string::npos || ce == std::string::npos) break;
            Entry e;
            e.value = strtoull(arr.substr(vq + 1, ve - vq - 1).c_str(), nullptr, 10);
            e.count = strtoull(arr.substr(cp + 8, ce - cp - 8).c_str(), nullptr, 10);
            if (e.count > maxCount) maxCount = e.count;
            entries.push_back(e);
            p = ce;
        }
        if (entries.empty()) continue;
        if (reg == 8) {
            ImGui::Separator();
            ImGui::TextColored(ImVec4(1.0f, 0.71f, 0.33f, 1.0f), "Return value (%s) - top %zu:", reg_name(reg),
                               entries.size());
        } else {
            ImGui::TextColored(ImVec4(0.49f, 0.36f, 1.0f, 1.0f), "%s - top %zu values:", reg_name(reg),
                               entries.size());
        }
        for (size_t ei = 0; ei < entries.size(); ++ei)
            draw_bar_row(reg_name(reg), entries[ei].value, entries[ei].count,
                         (double)entries[ei].count / (double)maxCount, reg * 100 + (int)ei);
        if (reg == 3) ImGui::Separator();
    }

    // Correlations: list entries in "correlations":[ {"arg":"rcx","r2":..,"strong":true,...} ].
    ImGui::Separator();
    ImGui::TextColored(ImVec4(0.24f, 0.86f, 0.52f, 1.0f), "Strong correlations (arg bucket -> return)");
    size_t cpos = j.find("\"correlations\":[");
    if (cpos != std::string::npos) {
        size_t p = cpos + 16;
        bool any = false;
        while ((p = j.find("\"arg\":", p)) != std::string::npos) {
            size_t q1 = j.find('"', p + 6);
            size_t q2 = j.find('"', q1 + 1);
            if (q1 == std::string::npos || q2 == std::string::npos) break;
            std::string arg = j.substr(q1 + 1, q2 - q1 - 1);
            std::string r2 = "?";
            json_find_string_after(j.substr(p, 64), "r2", r2);
            ImGui::BulletText("%s return strongly tracks %s bucket (r2 = %s)", arg.c_str(), arg.c_str(), r2.c_str());
            any = true;
            p = q2 + 1;
        }
        if (!any) ImGui::TextDisabled("No register/return correlation above the strong threshold.");
    }
    ImGui::EndChild();
}
