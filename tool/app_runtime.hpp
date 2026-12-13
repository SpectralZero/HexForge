// app_runtime.hpp — declarations for the runtime/IPC action helpers.
//
// Historically these lived as file-static functions in app.cpp; promoting the
// declaration lets tabs in other translation units call them before the whole
// IPC cluster moves into app_ipc.cpp.
#pragma once

#include <string>

struct App;

// Queue a Lua chunk for the injected runtime. cheatIndex >= 0 ties the reply to
// a script cheat's toggle. Defined in app.cpp until the IPC cluster is split.
void lua_submit(App& app, const std::string& code, bool repl,
                int cheatIndex = -1, bool enable = false);
