// ui_runtime.cpp — Runtime tab (moved verbatim out of app.cpp).
#include "app_ipc.hpp"
#include "app_state.hpp"
#include "app_utils.hpp"
#include "fonts.hpp"
#include "hook_expr.hpp"
#include "lua_text.hpp"
#include "mod_packager.hpp"
#include "ui_tabs.hpp"

#include "imgui.h"
#include <shellapi.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>
void draw_runtime_tab(App& app) {    if (ImGui::Button("Refresh runtimes")) app.refreshProcs();
    ImGui::SameLine();
    ImGui::TextDisabled("%zu runtime%s detected", app.runtimePids.size(),
                        app.runtimePids.size() == 1 ? "" : "s");

    ImGui::Separator();
    bool connected = app.rt.connected();
    ImGui::Text("Selected: %s (%u)", app.selectedPid ? app.selectedName.c_str() : "(none)", app.selectedPid);
    ImGui::SameLine();
    if (!connected) {
        if (!app.selectedPid || !app.runtimePids.count(app.selectedPid)) {
            if (ImGui::Button("Connect to runtime (inject first)")) app.addlog("selected pid has no runtime pipe");
        } else {
            if (ImGui::Button("Connect to runtime")) {
                std::string err;
                if (app.rt.connect(app.selectedPid, err)) app.addlog("runtime connected (pid " + std::to_string(app.selectedPid) + ")");
                else app.addlog("runtime connect failed: " + err);
            }
        }
    } else {
        if (ImGui::Button("Disconnect")) { app.rt.disconnect(); app.luaAutoRan = false; app.addlog("runtime disconnected"); }
        ImGui::SameLine();
        std::string err;
        if (ImGui::Button("Mitigations")) app.rtOutput = app.rt.call("getMitigations", "null", err);
        ImGui::SameLine();
        if (ImGui::Button("Hooks")) app.rtOutput = app.rt.call("listHooks", "null", err);
        ImGui::SameLine();
        if (ImGui::Button("Mods")) app.rtOutput = app.rt.call("listMods", "null", err);
        ImGui::SameLine();
        if (ImGui::Button("Process info")) app.rtOutput = app.rt.call("getProcessInfo", "null", err);
    }

    // ── In-game overlay ──────────────────────────────────────────────────────
    ImGui::Separator();
    ImGui::TextUnformatted("In-game overlay");
    ImGui::TextDisabled("Draws the cheat list over the target's D3D11 view so you can toggle in-game.");
    if (!connected) ImGui::BeginDisabled();
    if (!app.overlayArmed) {
        if (ImGui::Button("Show in-game overlay")) {
            std::string err;
            std::string res = app.rt.call("overlayArm", "null", err);
            if (res.find("true") != std::string::npos) {
                app.overlayArmed = true;
                overlay_push_rows(app);
                app.addlog("overlay armed; it appears on the target's next frame");
                app.toast("overlay armed");
            } else {
                app.addlog("overlay could not arm: " + (err.empty() ? res : err));
                app.toast("overlay failed - see Log");
            }
        }
    } else {
        if (ImGui::Button("Push rows now")) overlay_push_rows(app);
        ImGui::SameLine();
        if (ImGui::Button("Hide overlay")) {
            std::string err;
            app.rt.call("overlayDisable", "null", err);
            app.overlayArmed = false;
            app.addlog("overlay disabled");
        }
    }
    if (!connected) ImGui::EndDisabled();
    if (!connected) ImGui::TextDisabled("(connect to the runtime first)");
    if (app.overlayArmed)
        ImGui::TextDisabled("Ticked cheats in-game are applied here automatically.");

    ImGui::Separator();
    // No-code hook: by default a safe pass-through detour (callback runs, then the
    // original executes), which is valid at ANY instruction. Force-return is opt-in
    // and warned about, because at a mid-function instruction its `ret` corrupts the
    // stack — the exact crash a "return a constant" hook caused on a 3-byte mov.
    {
        static char hkAddr[96] = "";
        static int hkRet = 0;
        static bool hkForce = false;
        ImGui::TextUnformatted("Quick hook:");
        ImGui::SetNextItemWidth(220);
        ImGui::InputTextWithHint("##hka", "address: 7FF6.. | 0x7FF6.. | mod.exe+1A2B | dll!func",
                                 hkAddr, sizeof(hkAddr));
        ImGui::SameLine();
        ImGui::Checkbox("force return", &hkForce);
        if (hkForce) {
            ImGui::SameLine();
            ImGui::SetNextItemWidth(70);
            ImGui::InputInt("##hkret", &hkRet);
        }
        if (!connected) ImGui::BeginDisabled();
        if (ImGui::Button("Install hook") && hkAddr[0]) {
            std::string expr = hx::hook_target_expr(hkAddr);
            if (expr.empty()) {
                app.addlog(std::string("quick hook: '") + hkAddr +
                           "' is not an address, 0x address, module+offset, or dll!func");
            } else {
                char code[640];
                if (hkForce) {
                    // Force-return: warning note; the runtime refuses it at a site
                    // that does not look like a function entry unless allow_any.
                    snprintf(code, sizeof(code),
                             "local _t = %s\n"
                             "if not _t then umf.log('quick hook: target did not resolve')\n"
                             "else umf.hook(_t, function() return %d end, {mode='return', allow_any=true})\n"
                             "  ; umf.log('force-return hook (expert) at ' .. string.format('%%X', _t)) end\n",
                             expr.c_str(), hkRet);
                } else {
                    // Detour: run a no-op callback, then the original. Safe anywhere.
                    snprintf(code, sizeof(code),
                             "local _t = %s\n"
                             "if not _t then umf.log('quick hook: target did not resolve')\n"
                             "else umf.hook(_t, function(rcx,rdx,r8,r9) umf.log(string.format('hit rcx=%%X rdx=%%X', rcx, rdx)) end)\n"
                             "  ; umf.log('detour hook at ' .. string.format('%%X', _t)) end\n",
                             expr.c_str());
                }
                lua_submit(app, code, false);
                app.toast(hkForce ? "installing force-return hook..." : "installing detour hook...");
            }
        }
        if (!connected) ImGui::EndDisabled();
        if (hkForce)
            ImGui::TextColored(ImVec4(1, 0.55f, 0.3f, 1),
                               "Force-return skips the original and returns a constant. It is only safe at a "
                               "true function entry; at a mid-function instruction it can crash the target.");
        ImGui::TextDisabled("Detour (default) calls your callback then the original - safe at any instruction. "
                            "See 'Hooks' above to list; results in Hook inspector.");
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Lua (sandboxed, via evalLua):");

    // Snippet library demonstrating the API.
    struct Snip { const char* name; const char* code; };
    static const Snip snips[] = {
        { "Resolve export",
          "local p = umf.resolve(\"kernel32.dll\", \"GetProcAddress\")\n"
          "umf.log(\"GetProcAddress @ \" .. tostring(p))\n" },
        { "Module base + read",
          "local base = umf.module_base(\"re3.exe\")\n"
          "umf.log(string.format(\"base = %X\", base))\n"
          "umf.log(\"int32 @ base+0x100 = \" .. tostring(umf.read_i32(base + 0x100)))\n" },
        { "Write a value",
          "local addr = 0x1D9C90A12AC   -- paste an address from the scanner\n"
          "umf.write_i32(addr, 999)\n"
          "umf.log(\"wrote 999, now = \" .. tostring(umf.read_i32(addr)))\n" },
        { "AOB scan -> patch (all-weapon ammo)",
          "-- Get a REAL pattern first: Find Writes -> fire in the target -> 'Make AOB'\n"
          "-- (that fills this in automatically). The pattern below is only a demo.\n"
          "local hit = umf.aob(\"29 41 ?? 48 8B\")   -- replace with your signature\n"
          "if hit then umf.nop(hit, 3); umf.log(string.format('patched @ %X', hit))\n"
          "else umf.log('pattern not found') end\n" },
        { "Hook: force return (god mode)",
          "-- Make a function always return 0 (e.g. TakeDamage / IsDead).\n"
          "local fn = umf.aob(\"48 89 5C 24 08 57 48 83 EC 20\")\n"
          "if fn then\n"
          "  umf.hook(fn, function(a,b,c,d)\n"
          "    return 0   -- skip original, return 0\n"
          "  end)\n"
          "  umf.log(\"hooked\")\n"
          "end\n" },
        { "Hook: wrap + call original",
          "local fn = umf.resolve(\"user32.dll\", \"MessageBoxA\")\n"
          "umf.hook(fn, function(hwnd, text, cap, typ)\n"
          "  umf.log(\"MessageBoxA intercepted\")\n"
          "  return umf.call_original(hwnd, text, cap, typ)\n"
          "end)\n" },
        { "Code cave (alloc + assemble + detour)",
          "-- The scripted twin of the Auto Asm tab: change the CODE, not a value.\n"
          "-- Get a REAL pattern from Find Writes -> 'Make AOB' first.\n"
          "local site = umf.aob(\"29 41 ?? 48 8B\")   -- the writing instruction\n"
          "if not site then umf.log(\"pattern not found\"); return end\n"
          "\n"
          "-- len MUST cover WHOLE instructions and be >= 5 (the jmp needs 5 bytes).\n"
          "-- Read the real length off the Disasm tab. Too small and you split an\n"
          "-- instruction - the target will crash. (The Auto Asm tab does this for you.)\n"
          "local len = 8\n"
          "\n"
          "local orig = umf.read_bytes(site, len)   -- the REAL bytes, no retyping\n"
          "if not orig then umf.log(\"cannot read the site\"); return end\n"
          "\n"
          "local cave = umf.alloc(256, site)        -- cave within jmp range\n"
          "if not cave then umf.log(\"alloc failed\"); return end\n"
          "if cave - (site + 5) > 0x7FFFFFFF or (site + 5) - cave > 0x7FFFFFFF then\n"
          "  umf.log(\"cave too far for a 5-byte jmp\"); umf.free(cave); return\n"
          "end\n"
          "\n"
          "-- cave = [your logic][original instructions][jmp back to site+len]\n"
          "local body, err = umf.assemble(\"mov dword ptr [rcx+14], 999\", cave)\n"
          "if not body then umf.log(\"asm error: \" .. err); return end\n"
          "local tail = cave + #body + #orig\n"
          "local back = umf.assemble(string.format(\"jmp 0x%X\", site + len), tail)\n"
          "umf.write_bytes(cave, body .. orig)\n"
          "umf.write_bytes(tail, back)\n"
          "\n"
          "umf.detour(site, cave)                   -- 5-byte jmp into the cave\n"
          "if len > 5 then umf.nop(site + 5, len - 5) end   -- pad the rest\n"
          "\n"
          "umf.log(string.format(\"cave %X at %X (%d bytes)\", cave, site, len))\n"
          "-- undo:  umf.write_bytes(site, orig); umf.free(cave)\n" },
        { "Ammo floor freeze (scoped scan + per-frame)",
          "-- Scan only writable memory (heap/data): far faster than whole-process.\n"
          "-- Type 2 = I32. Use \"re3.exe\" instead to scan just the module image.\n"
          "-- Run Lua runs in the background, so the window stays responsive.\n"
          "h = umf.scan(2, 30, \"writable\")\n"
          "umf.log(\"candidates: \" .. umf.scan_count(h))\n"
          "for i = 0, math.min(umf.scan_count(h), 8) - 1 do\n"
          "  umf.log(string.format(\"  [%d] 0x%X = %d\", i,\n"
          "           umf.scan_addr(h, i), umf.scan_value(h, i)))\n"
          "end\n"
          "-- Fire one shot, then narrow (3 = DECREASED vs the value you pass):\n"
          "--    umf.scan_next(h, 3, 30)\n"
          "--    umf.scan_next(h, 0, 29)\n"
          "-- Freeze at 30 by re-writing it every frame (no code detour):\n"
          "--    ammo = umf.scan_addr(h, 0)\n"
          "--    umf.on_frame(function()\n"
          "--      if umf.read_i32(ammo) < 30 then umf.write_i32(ammo, 30) end\n"
          "--    end)\n"
          "-- NOTE: use globals (no `local`) so values survive between REPL lines.\n"
          "umf.scan_free(h)\n" },
        { "Freeze through a pointer chain",
          "-- Resolve base -> [base+off1] -> [ptr+off2] and freeze the value there.\n"
          "-- ASLR-proof: base is the module handle, offsets are RVAs you found once.\n"
          "local base = umf.module_base(\"re3.exe\")\n"
          "local addr = base and umf.read_ptr_chain(base, 0x10, 0x20)\n"
          "if not addr then umf.log(\"chain is null\") return end\n"
          "umf.log(string.format(\"value @ 0x%X\", addr))\n"
          "umf.on_frame(function()\n"
          "  if umf.read_i32(addr) < 30 then umf.write_i32(addr, 30) end\n"
          "end)\n" },
    };
    ImGui::SetNextItemWidth(300);
    if (ImGui::BeginCombo("snippet", snips[app.luaSnippet].name)) {
        for (int i = 0; i < (int)(sizeof(snips) / sizeof(snips[0])); ++i)
            if (ImGui::Selectable(snips[i].name, app.luaSnippet == i)) app.luaSnippet = i;
        ImGui::EndCombo();
    }
    ImGui::SameLine();
    if (ImGui::Button("Load snippet"))
        snprintf(app.luaCode, sizeof(app.luaCode), "%s", snips[app.luaSnippet].code);

    hx::push_code_font();
    ImGui::InputTextMultiline("##lua", app.luaCode, sizeof(app.luaCode), ImVec2(-1, 200));
    hx::pop_code_font();

    // Highlighted preview: a colourised read-only view of the same text, so a
    // plain text box still gives readable Lua. Lines are tokenised individually
    // and concatenated with zero spacing, so spaces inside a line are preserved.
    if (ImGui::CollapsingHeader("Highlighted preview")) {
        auto colorFor = [](hx::LuaToken k) -> ImVec4 {
            switch (k) {
                case hx::LuaToken::Keyword: return ImVec4(0.55f, 0.72f, 1.0f, 1);
                case hx::LuaToken::String: return ImVec4(0.85f, 0.68f, 0.45f, 1);
                case hx::LuaToken::Comment: return ImVec4(0.48f, 0.62f, 0.48f, 1);
                case hx::LuaToken::Number: return ImVec4(0.75f, 0.55f, 0.95f, 1);
                case hx::LuaToken::Identifier: return ImVec4(0.90f, 0.90f, 0.90f, 1);
                default: return ImVec4(0.72f, 0.72f, 0.72f, 1);
            }
        };
        ImGui::BeginChild("luahighlight", ImVec2(0, 140), true);
        const std::string_view src(app.luaCode);
        int line = 1;
        size_t start = 0;
        while (start <= src.size()) {
            size_t end = src.find('\n', start);
            const size_t stop = end == std::string_view::npos ? src.size() : end;
            const std::string_view text = src.substr(start, stop - start);
            const bool isErr = (line == app.luaErrorLine);
            ImGui::PushStyleColor(ImGuiCol_Text, isErr ? ImVec4(1, 0.45f, 0.45f, 1) : ImVec4(0.45f, 0.45f, 0.45f, 1));
            ImGui::Text("%3d", line);
            ImGui::PopStyleColor();
            if (!text.empty()) {
                for (const auto& span : hx::tokenize_lua(text)) {
                    ImGui::SameLine(0, 0);
                    ImGui::PushStyleColor(ImGuiCol_Text, colorFor(span.kind));
                    ImGui::TextUnformatted(std::string(text.substr(span.begin, span.length)).c_str());
                    ImGui::PopStyleColor();
                }
            }
            if (end == std::string_view::npos) break;
            start = end + 1;
            ++line;
        }
        ImGui::EndChild();
        if (app.luaErrorLine > 0)
            ImGui::TextColored(ImVec4(1, 0.5f, 0.5f, 1), "last error was on line %d", app.luaErrorLine);
    }

    if (!connected) ImGui::BeginDisabled();
    const bool luaBusy = app.luaPending != 0;
    if (luaBusy) ImGui::BeginDisabled();
    if (ImGui::Button("Run Lua") && !luaBusy) lua_submit(app, app.luaCode, false);
    if (luaBusy) ImGui::EndDisabled();
    if (luaBusy) {
        ImGui::SameLine();
        const double secs = (GetTickCount64() - app.luaPendingStart) / 1000.0;
        ImGui::TextDisabled("running for %.1fs (UI stays responsive; a whole-process scan can take a while)", secs);
    }
    if (!connected) ImGui::EndDisabled();

    // ── Auto-run a saved script on connect ───────────────────────────────────
    ImGui::Separator();
    ImGui::TextUnformatted("Run a saved script when the runtime connects:");
    ImGui::SetNextItemWidth(-150);
    ImGui::InputTextWithHint("##luascript", "path to a .lua file", app.luaScriptPath, sizeof(app.luaScriptPath));
    ImGui::SameLine();
    if (ImGui::Button("Browse##luaauto")) {
        std::string p = pick_file(false, L"Lua scripts (*.lua)\0*.lua\0All files\0*.*\0", L"lua");
        if (!p.empty()) { snprintf(app.luaScriptPath, sizeof(app.luaScriptPath), "%s", p.c_str()); save_settings(app); }
    }
    ImGui::SameLine();
    if (ImGui::Checkbox("Run on connect", &app.luaRunOnConnect)) save_settings(app);
    ImGui::SameLine();
    if (!connected || luaBusy) ImGui::BeginDisabled();
    if (ImGui::Button("Run file now") && app.luaScriptPath[0]) {
        std::string code = read_whole_file(widen(std::string(app.luaScriptPath)));
        if (code.empty()) app.addlog("auto-run: cannot read or the file is empty: " + std::string(app.luaScriptPath));
        else lua_submit(app, code, false);
    }
    if (!connected || luaBusy) ImGui::EndDisabled();
    ImGui::TextDisabled("Saved in hexforge.ini. The file runs once per connection through the async eval path.");
    // One line at a time, with Up/Down history, evaluated through the same
    // evalLua path as Run Lua. The transcript keeps prompt + response together.
    ImGui::Separator();
    ImGui::TextUnformatted("REPL:");
    ImGui::BeginChild("luatranscript", ImVec2(0, 120), true);
    ImGui::TextUnformatted(app.luaTranscript.empty() ? "(type Lua below and press Enter)"
                                                      : app.luaTranscript.c_str());
    ImGui::EndChild();
    ImGui::SetNextItemWidth(-1);
    if (!connected || luaBusy) ImGui::BeginDisabled();
    auto historyCallback = [](ImGuiInputTextCallbackData* data) -> int {
        App* self = static_cast<App*>(data->UserData);
        if (data->EventFlag == ImGuiInputTextFlags_CallbackHistory && self) {
            const int prev = self->luaHistoryIndex;
            if (data->EventKey == ImGuiKey_UpArrow && !self->luaHistory.empty()) {
                if (self->luaHistoryIndex < 0) self->luaHistoryIndex = (int)self->luaHistory.size() - 1;
                else if (self->luaHistoryIndex > 0) --self->luaHistoryIndex;
            } else if (data->EventKey == ImGuiKey_DownArrow && !self->luaHistory.empty()) {
                if (self->luaHistoryIndex >= 0) {
                    ++self->luaHistoryIndex;
                    if (self->luaHistoryIndex >= (int)self->luaHistory.size()) self->luaHistoryIndex = -1;
                }
            }
            if (prev != self->luaHistoryIndex) {
                const char* text = self->luaHistoryIndex >= 0
                                       ? self->luaHistory[self->luaHistoryIndex].c_str() : "";
                data->DeleteChars(0, data->BufTextLen);
                data->InsertChars(0, text);
            }
        }
        return 0;
    };
    const bool submit = ImGui::InputText("##luaprompt", app.luaPrompt, sizeof(app.luaPrompt),
                                         ImGuiInputTextFlags_EnterReturnsTrue |
                                             ImGuiInputTextFlags_CallbackHistory,
                                         historyCallback, &app);
    if (!connected || luaBusy) ImGui::EndDisabled();
    if (submit && !luaBusy && app.luaPrompt[0]) {
        const std::string code = app.luaPrompt;
        app.luaHistory.push_back(code);
        app.luaHistoryIndex = -1;
        lua_submit(app, code, true);
        app.luaPrompt[0] = '\0';
        ImGui::SetKeyboardFocusHere(-1);
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear REPL")) app.luaTranscript.clear();
    ImGui::SameLine();
    if (ImGui::Button("Clear output")) app.rtOutput.clear();
    ImGui::SameLine();
    hx::push_code_font();
    ImGui::TextDisabled("API: read/write_*, read_ptr/write_ptr/read_ptr_chain, aob, nop/restore, module_base,\n"
                        "resolve, hook, log, alloc/free/assemble/detour/protect, scan(type, value [, \"writable\"|module]),\n"
                        "scan_next/scan_addr/scan_value, on_frame/off_frame. umf.nop returns the original bytes.");
    hx::pop_code_font();

    ImGui::TextUnformatted("Response:");
    ImGui::BeginChild("rtresp", ImVec2(0, 160), true);
    ImGui::TextWrapped("%s", app.rtOutput.empty() ? "(no response yet)" : app.rtOutput.c_str());
    ImGui::EndChild();

    ImGui::TextUnformatted("Hook inspector:");
    if (ImGui::Button("Refresh hooks")) app.hookInspectAt = 0.0;   // force a poll now
    ImGui::SameLine();
    ImGui::TextDisabled("each umf.hook slot's last four register arguments and result");
    poll_hook_inspector(app);
    ImGui::BeginChild("hookinsp", ImVec2(0, 150), true, ImGuiWindowFlags_HorizontalScrollbar);
    hx::push_code_font();
    {
        const std::string& j = app.hookInspectJson;
        if (j.empty()) ImGui::TextDisabled("(connect to a runtime and install a umf.hook to see hits)");
        else if (j.rfind("error:", 0) == 0) ImGui::TextColored(ImVec4(1, 0.55f, 0.3f, 1), "%s", j.c_str());
        else if (j == "[]") ImGui::TextDisabled("(no active Lua hooks)");
        else {
            /* Parse the small array the runtime returns. Each element:
             * {"id":N,"target":"HEX","hits":N,"tick":MS,"args":["a","b","c","d"],"result":"HEX"} */
            if (ImGui::BeginTable("hi", 8, ImGuiTableFlags_RowBg | ImGuiTableFlags_Borders |
                                              ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollX)) {
                ImGui::TableSetupColumn("id"); ImGui::TableSetupColumn("target");
                ImGui::TableSetupColumn("hits"); ImGui::TableSetupColumn("rcx");
                ImGui::TableSetupColumn("rdx"); ImGui::TableSetupColumn("r8");
                ImGui::TableSetupColumn("r9 / ret"); ImGui::TableSetupColumn("xmm0-3 (low64)");
                ImGui::TableHeadersRow();
                for (const auto& row : parse_hook_inspect(j)) {
                    ImGui::TableNextRow();
                    ImGui::TableSetColumnIndex(0); ImGui::Text("%lld", row.id);
                    ImGui::TableSetColumnIndex(1); ImGui::TextUnformatted(row.target.c_str());
                    ImGui::TableSetColumnIndex(2); ImGui::Text("%lld", row.hits);
                    ImGui::TableSetColumnIndex(3); ImGui::TextUnformatted(row.args[0].c_str());
                    ImGui::TableSetColumnIndex(4); ImGui::TextUnformatted(row.args[1].c_str());
                    ImGui::TableSetColumnIndex(5); ImGui::TextUnformatted(row.args[2].c_str());
                    ImGui::TableSetColumnIndex(6);
                    ImGui::Text("%s / %s", row.args[3].c_str(), row.result.c_str());
                    ImGui::TableSetColumnIndex(7);
                    ImGui::Text("%s %s %s %s", row.xmm[0].c_str(), row.xmm[1].c_str(),
                                row.xmm[2].c_str(), row.xmm[3].c_str());
                }
                ImGui::EndTable();
            }
        }
    }
    hx::pop_code_font();
    ImGui::EndChild();

    ImGui::TextUnformatted("Runtime log stream:");
    if (ImGui::Button("Copy Log")) {
        std::string all;
        for (const auto& s : app.rt.logs()) { all += s; all += '\n'; }
        ImGui::SetClipboardText(all.c_str());
        app.toast("runtime log copied");
    }
    ImGui::SameLine();
    if (ImGui::Button("Open in Notepad")) {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        std::wstring path = std::wstring(tmp) + L"hexforge-runtime-log.txt";
        std::string all;
        for (const auto& s : app.rt.logs()) { all += s; all += '\n'; }
        std::string error;
        if (hx::save_file(path, all, &error)) {
            ShellExecuteW(nullptr, L"open", L"notepad.exe", path.c_str(), nullptr, SW_SHOWNORMAL);
        } else {
            app.addlog("could not write the runtime log: " + error);
        }
    }
    ImGui::SameLine();
    if (ImGui::Button("Clear stream")) app.rt.clear_logs();
    ImGui::SameLine();
    ImGui::TextDisabled("drag the splitter below the box to resize");

    ImGui::BeginChild("rtlog", ImVec2(0, app.rtLogHeight), true);
    const auto& lg = app.rt.logs();
    size_t shown = std::min<size_t>(lg.size(), 400);
    for (size_t i = lg.size() - shown; i < lg.size(); ++i) ImGui::TextUnformatted(lg[i].c_str());
    if (lg.empty()) ImGui::TextDisabled("(no log notifications)");
    ImGui::EndChild();

    /* Horizontal splitter: a full-width invisible button whose drag changes the
     * box height. Without it the box used the leftover content height, which
     * collapsed to a few pixels inside a scrolling tab. */
    ImGui::InvisibleButton("##rtlogsplit", ImVec2(-1, 6));
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNS);
    if (ImGui::IsItemActive()) {
        app.rtLogHeight += ImGui::GetIO().MouseDelta.y;
        app.rtLogHeight = std::clamp(app.rtLogHeight, 80.0f, 900.0f);
    }
    ImGui::Separator();

    // ── Package a mod (.umf) ────────────────────────────────────────────────
    if (ImGui::CollapsingHeader("Package a mod (.umf)")) {
        ImGui::TextDisabled("Bundle a validated mod.json manifest and its entry file into one .umf.");
        ImGui::SetNextItemWidth(-120);
        ImGui::InputTextWithHint("##modman", "mod.json path", app.modManifestPath, sizeof(app.modManifestPath));
        ImGui::SameLine();
        if (ImGui::Button("Browse##modman")) {
            std::string p = pick_file(false, L"Manifest (*.json)\0*.json\0All files\0*.*\0", L"json");
            if (!p.empty()) snprintf(app.modManifestPath, sizeof(app.modManifestPath), "%s", p.c_str());
        }
        ImGui::SetNextItemWidth(-120);
        ImGui::InputTextWithHint("##modentry", "entry path (.lua or .dll)", app.modEntryPath, sizeof(app.modEntryPath));
        ImGui::SameLine();
        if (ImGui::Button("Browse##modentry")) {
            std::string p = pick_file(false, L"Entry (*.lua;*.dll)\0*.lua;*.dll\0All files\0*.*\0", L"lua");
            if (!p.empty()) snprintf(app.modEntryPath, sizeof(app.modEntryPath), "%s", p.c_str());
        }
        ImGui::SetNextItemWidth(-120);
        ImGui::InputTextWithHint("##modout", "output .umf path", app.modOutPath, sizeof(app.modOutPath));
        ImGui::SameLine();
        if (ImGui::Button("Browse##modout")) {
            std::string p = pick_file(true, L"Mod package (*.umf)\0*.umf\0", L"umf");
            if (!p.empty()) snprintf(app.modOutPath, sizeof(app.modOutPath), "%s", p.c_str());
        }
        if (ImGui::Button("Validate") && app.modManifestPath[0]) {
            std::string manifest, err;
            if (!hx::read_file(widen(std::string(app.modManifestPath)), hx::kMaxModManifest, manifest, &err))
                app.modPackageStatus = "cannot read manifest: " + err;
            else {
                std::string entry;
                app.modPackageStatus = hx::validate_mod_manifest(manifest, entry, &err)
                    ? ("valid manifest; entry = " + entry) : ("invalid manifest: " + err);
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Package .umf") && app.modManifestPath[0] && app.modEntryPath[0] && app.modOutPath[0]) {
            std::string manifest, entryBytes, err;
            if (!hx::read_file(widen(std::string(app.modManifestPath)), hx::kMaxModManifest, manifest, &err))
                app.modPackageStatus = "cannot read manifest: " + err;
            else if (!hx::read_file(widen(std::string(app.modEntryPath)), hx::kMaxModEntry, entryBytes, &err))
                app.modPackageStatus = "cannot read entry: " + err;
            else {
                std::string entryName = std::string(app.modEntryPath);
                size_t slash = entryName.find_last_of("\\/");
                if (slash != std::string::npos) entryName.erase(0, slash + 1);
                auto pkg = hx::build_mod_package({manifest, entryName, entryBytes});
                if (!pkg.ok) app.modPackageStatus = "refused: " + pkg.error;
                else if (!hx::save_file(widen(std::string(app.modOutPath)), pkg.bytes, &err))
                    app.modPackageStatus = "cannot write package: " + err;
                else app.modPackageStatus = "wrote " + std::to_string(pkg.bytes.size()) + " bytes to " + app.modOutPath;
            }
            app.addlog("mod package: " + app.modPackageStatus);
        }
        if (!app.modPackageStatus.empty()) ImGui::TextWrapped("%s", app.modPackageStatus.c_str());
    }
}
