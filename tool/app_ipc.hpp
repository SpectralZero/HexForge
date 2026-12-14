// app_ipc.hpp — shared declarations for the runtime/IPC cluster: async Lua,
// overlay synchronization, hook-inspector polling, and the trainer tick.
#pragma once

#include <string>
#include <vector>

struct App;

void lua_submit(App& app, const std::string& code, bool repl,
                int cheatIndex = -1, bool enable = false);
void poll_lua_pending(App& app);
void maybe_autorun_lua(App& app);
void overlay_push_rows(App& app);
void overlay_poll_toggles(App& app);
void poll_hook_inspector(App& app);

struct HookInspectRow {
    long long id = -1;
    std::string target;
    long long hits = 0;
    std::string args[4];
    std::string result;
    std::string xmm[4];
};
std::vector<HookInspectRow> parse_hook_inspect(const std::string& json);

void tick_trainer(App& app);
