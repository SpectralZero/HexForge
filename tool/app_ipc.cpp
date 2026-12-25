// app_ipc.cpp — async Lua, overlay sync, hook-inspector polling, and the
// per-frame trainer tick (moved out of app.cpp).
#include "app_ipc.hpp"
#include "app_state.hpp"
#include "app_utils.hpp"
#include "debug_controller.hpp"
#include "lua_text.hpp"

#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

using hx::Cheat;
// Push the cheat list to the runtime overlay: one row per cheat with its label,
// hotkey and current on/off. Called when the overlay is enabled and periodically
// so the overlay reflects changes made in the tool. Skips redundant pushes when
// the visible row signature is unchanged (BUG F5).
void overlay_push_rows(App& app) {
    static std::string lastSig;
    static uint32_t lastPid = 0;
    if (!app.rt.connected()) { lastPid = 0; lastSig.clear(); return; }
    if (app.overlayNextSync == 0.0) { lastPid = 0; lastSig.clear(); }
    const uint32_t curPid = app.target.pid();
    std::string sig;
    sig.reserve(app.cheats.size() * 40 + 16);
    for (const auto& c : app.cheats) {
        sig.append(c.label);
        sig.push_back('|');
        sig.append(std::to_string(c.hotkey));
        sig.push_back('|');
        sig.push_back((c.freeze || c.rtApplied) ? '1' : '0');
        sig.push_back('\n');
    }
    if (curPid == lastPid && sig == lastSig) return;
    std::string err;
    app.rt.call("overlayBegin", "null", err);
    for (const auto& c : app.cheats) {
        std::string label(c.label);
        std::string params = "{\"label\":\"" + json_escape(label) + "\",\"hotkey\":\"" +
                             std::to_string(c.hotkey) + "\",\"on\":\"" +
                             (c.freeze || c.rtApplied ? "1" : "0") + "\"}";
        app.rt.call("overlayRow", params, err);
    }
    app.rt.call("overlayEnd", "null", err);
    lastPid = curPid;
    lastSig = std::move(sig);
}

// Read back toggles the user clicked in-game and reflect them on the matching
// cheat. tick_trainer then applies/reverts the actual patch in this process.
void overlay_poll_toggles(App& app) {
    if (!app.rt.connected()) return;
    for (int guard = 0; guard < 64; ++guard) {
        std::string err;
        std::string res = app.rt.call("overlayPoll", "null", err);
        if (res.empty()) return;
        int index = -1, on = 0;
        size_t ip = res.find("\"index\":");
        size_t op = res.find("\"on\":");
        if (ip != std::string::npos) index = atoi(res.c_str() + ip + 8);
        if (op != std::string::npos) on = atoi(res.c_str() + op + 5);
        if (index < 0) return;
        if ((size_t)index < app.cheats.size()) {
            app.cheats[(size_t)index].freeze = on != 0;
            app.addlog(std::string("overlay toggled '") + app.cheats[(size_t)index].label + "' " +
                       (on ? "ON" : "off"));
        }
    }
}

/* Extract and unescape a string field from a small JSON object. Used to show the
 * real Lua error from evalLua's reply, which the runtime now includes. */
static std::string json_string_field(const std::string& json, const char* key) {    std::string pat = std::string("\"") + key + "\":\"";
    size_t p = json.find(pat);
    if (p == std::string::npos) return {};
    p += pat.size();
    std::string out;
    for (; p < json.size(); ++p) {
        char c = json[p];
        if (c == '"') break;
        if (c == '\\' && p + 1 < json.size()) {
            char e = json[++p];
            switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                default:  out += e;    break;
            }
        } else {
            out += c;
        }
    }
    return out;
}

static bool lua_reply_ok(const std::string& res) {
    return res.find("\"ok\":true") != std::string::npos;
}

static std::string lua_reply_text(const std::string& res) {
    if (lua_reply_ok(res)) return "ok";
    std::string err = json_string_field(res, "error");
    return err.empty() ? res : ("error: " + err);
}

// Submit a Lua chunk without blocking the UI. The reply is collected by
// poll_lua_pending() on a later frame, however long the chunk takes.
// `cheatIndex >= 0` tags the reply as a Lua-cheat toggle (enable/disable).
void lua_submit(App& app, const std::string& code, bool repl,
                int cheatIndex, bool enable) {
    if (!app.rt.connected()) { app.rtOutput = "error: not connected"; return; }
    if (app.luaPending) { app.toast("a Lua chunk is still running"); return; }
    std::string err;
    uint64_t id = app.rt.request("evalLua", "{\"code\":\"" + json_escape(code) + "\"}", err);
    if (!id) { app.rtOutput = "error: " + err; return; }
    app.luaPending = id;
    app.luaPendingStart = GetTickCount64();
    app.luaPendingCode = code;
    app.luaPendingRepl = repl;
    app.luaPendingCheat = cheatIndex;
    app.luaPendingEnable = enable;
    if (cheatIndex >= 0 && (size_t)cheatIndex < app.cheats.size())
        app.cheats[(size_t)cheatIndex].rtLuaPending = true;
    if (repl) {
        app.luaTranscript += "> " + code + "\n";
        if (app.luaTranscript.size() > 40000)
            app.luaTranscript.erase(0, app.luaTranscript.size() - 40000);
    } else if (cheatIndex < 0) {
        app.rtOutput = "running...";
    }
}

// Collect a finished async Lua reply. Safe to call every frame from any tab.
void poll_lua_pending(App& app) {
    if (!app.luaPending) return;
    std::string res;
    if (!app.rt.take_result(app.luaPending, res)) {
        if (!app.rt.connected()) {
            app.luaPending = 0;
            app.rtOutput = "error: the runtime disconnected while Lua was running";
            app.luaPendingCode.clear();
            if (app.luaPendingCheat >= 0 && (size_t)app.luaPendingCheat < app.cheats.size())
                app.cheats[(size_t)app.luaPendingCheat].rtLuaPending = false;
            app.luaPendingCheat = -1;
        }
        return;
    }
    const bool ok = lua_reply_ok(res);
    const std::string text = lua_reply_text(res);
    if (app.luaPendingCheat >= 0 && (size_t)app.luaPendingCheat < app.cheats.size()) {
        Cheat& c = app.cheats[(size_t)app.luaPendingCheat];
        c.rtLuaPending = false;
        if (ok) {
            c.rtLuaOn = app.luaPendingEnable;
            c.rtError.clear();
            app.addlog(std::string("Lua cheat '") + c.label + "' " +
                       (app.luaPendingEnable ? "enabled" : "disabled"));
        } else {
            // A failed enable leaves the toggle OFF so it is not mistaken for ON.
            if (app.luaPendingEnable) c.freeze = false;
            c.rtError = text;
            app.addlog(std::string("Lua cheat '") + c.label + "' failed: " + text);
            app.toast("Lua cheat failed - see Log");
        }
    } else if (app.luaPendingRepl) {
        app.luaTranscript += text + "\n\n";
        if (app.luaTranscript.size() > 40000)
            app.luaTranscript.erase(0, app.luaTranscript.size() - 40000);
    } else {
        app.rtOutput = text;
    }
    app.luaErrorLine = ok ? 0 : hx::lua_error_line(text);
    app.luaPending = 0;
    app.luaPendingCode.clear();
    app.luaPendingCheat = -1;
}

// Run the saved script once, on the transition to a connected runtime. The chunk
// goes through the same async evalLua path as Run Lua, so it can never block the
// UI; a script that installs on_frame callbacks stays live for the session.
void maybe_autorun_lua(App& app) {
    if (!app.rt.connected()) { app.luaAutoRan = false; return; }
    if (app.luaAutoRan || !app.luaRunOnConnect || !app.luaScriptPath[0]) return;
    app.luaAutoRan = true;                     // one attempt per connection
    std::string code = read_whole_file(widen(std::string(app.luaScriptPath)));
    if (code.empty()) {
        app.addlog("auto-run: cannot read or the file is empty: " + std::string(app.luaScriptPath));
        return;
    }
    app.addlog("auto-run: executing " + std::string(app.luaScriptPath));
    lua_submit(app, code, false);
}

void tick_trainer(App& app) {
    if (!app.target.attached()) return;
    if (hx::debugger_process_reserved(app.target.pid()) || app.vehWatchRunning) return;
    std::string mismatch;
    bool matches = trainer_target_matches(app, &mismatch);
    for (size_t ci = 0; ci < app.cheats.size(); ++ci) {
        hx::Cheat& c = app.cheats[ci];
        // Lua cheats run through the injected runtime, not the external debugger,
        // so they are not gated by target-module identity or debugger reservation.
        if (hx::is_lua_cheat(c)) {
            if (!app.rt.connected() || app.luaPending) continue;
            if (c.rtLuaPending) continue;   // a chunk for this cheat is in flight
            if (c.freeze && !c.rtLuaOn) {
                if (c.script.empty()) { c.freeze = false; c.rtError = "no enable script"; continue; }
                lua_submit(app, c.script, false, (int)ci, /*enable=*/true);
            } else if (!c.freeze && c.rtLuaOn) {
                if (!c.scriptOff.empty()) lua_submit(app, c.scriptOff, false, (int)ci, /*enable=*/false);
                else { c.rtLuaOn = false; c.rtError.clear(); }
            }
            continue;
        }
        if (!matches) {
            c.rtError = mismatch;
            if (c.kind == 3) c.rtAddr = 0;
            continue;
        }
        if (hx::is_code_cheat(c)) {
            if (c.rtRecoveryPending) { c.freeze = false; continue; }
            // An unacknowledged raw detour is never enabled, even if freeze was set
            // programmatically. Clear it silently (the checkbox is also disabled).
            if (hx::cheat_requires_acknowledgement(c)) { c.freeze = false; continue; }
            if (c.freeze && !c.rtApplied) {
                std::vector<hx::ActiveScript> busy = code_patch_owners(app);
                std::string perr;
                if (!hx::apply_patch_cheat(app.target, c, true, &perr, &busy)) {
                    c.freeze = false;
                    app.addlog("code cheat '" + std::string(c.label) + "' refused: " + perr);
                    app.toast("code cheat refused - see Log");
                }
            } else if (!c.freeze && hx::code_cheat_owns_memory(c)) {
                hx::apply_patch_cheat(app.target, c, false, &c.rtError);
            }
        } else if (hx::is_value_cheat(c) && c.mode == 0 && c.freeze) {
            apply_freeze(app, c);
        } else if (c.kind == 3) {
            hx::resolve_value_address(app.target, c);
        }
    }
}
// Hook inspector: poll the runtime at most four times per second and cache the
// reply; the Runtime tab renders the parsed rows.
void poll_hook_inspector(App& app) {
    if (!app.rt.connected()) return;
    const double now = GetTickCount64() / 1000.0;
    if (now < app.hookInspectAt) return;
    std::string error;
    std::string result = app.rt.call("hookInspect", "null", error);
    app.hookInspectJson = result.empty() ? ("error: " + error) : result;
    app.hookInspectAt = now + 0.25;
}

std::vector<HookInspectRow> parse_hook_inspect(const std::string& j) {
    std::vector<HookInspectRow> rows;
    size_t p = 0;
    while ((p = j.find("\"id\":", p)) != std::string::npos) {
        auto num = [&](const char* key, long long fallback) -> long long {
            size_t k = j.find(key, p);
            if (k == std::string::npos) return fallback;
            k += std::strlen(key);
            return std::strtoll(j.c_str() + k, nullptr, 10);
        };
        auto hexfield = [&](const char* key) -> std::string {
            std::string pat = std::string("\"") + key + "\":\"";
            size_t k = j.find(pat, p);
            if (k == std::string::npos) return "?";
            k += pat.size();
            size_t end = j.find('"', k);
            return j.substr(k, end == std::string::npos ? 0 : end - k);
        };
        auto arrayelem = [&](const char* arr, int i) -> std::string {
            std::string key = std::string("\"") + arr + "\":[";
            size_t k = j.find(key, p);
            if (k == std::string::npos) return "?";
            k += key.size();
            for (int n = 0; n < i; ++n) { k = j.find(',', k); if (k == std::string::npos) return "?"; ++k; }
            const size_t q1 = j.find('"', k);
            const size_t q2 = q1 == std::string::npos ? std::string::npos : j.find('"', q1 + 1);
            return q1 == std::string::npos || q2 == std::string::npos ? "?" : j.substr(q1 + 1, q2 - q1 - 1);
        };
        HookInspectRow row;
        row.id = num("\"id\":", -1);
        row.target = hexfield("target");
        row.hits = num("\"hits\":", 0);
        for (int i = 0; i < 4; ++i) row.args[i] = arrayelem("args", i);
        row.result = hexfield("result");
        for (int i = 0; i < 4; ++i) row.xmm[i] = arrayelem("xmm", i);
        rows.push_back(std::move(row));
        size_t close = j.find('}', p);
        p = close == std::string::npos ? j.size() : close + 1;
    }
    return rows;
}
