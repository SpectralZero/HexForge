// ui_tabs.hpp — tab renderers that have been extracted from app.cpp.
//
// Each renderer keeps the original body and takes the whole app state by
// reference. app.cpp's drawUI() still owns the tab bar and dispatch; it just
// calls these entry points instead of defining them.
#pragma once

struct App;

void draw_help_tab(App& app);
void draw_memorymap_tab(App& app);
void draw_modules_tab(App& app);
void draw_watch_tab(App& app);
void draw_log_tab(App& app);
void draw_settings_tab(App& app);
void draw_toasts(App& app);
void draw_wizard_tab(App& app);
void draw_struct_tab(App& app);
void draw_snapshot_tab(App& app);
void draw_trace_tab(App& app);

// Entity clustering from a seed (ADR-033, tool/ui_cluster.cpp).
void draw_cluster_tab(App& app);
void cluster_start(App& app, uintptr_t seed);

// Cheat health + versioning (ADR-032, tool/ui_health.cpp).
void health_validate_all(App& app);
void health_validate_one(App& app, size_t index);
void health_record_version(App& app, size_t index);
void health_apply_suggestion(App& app, size_t index);
void health_disable_cheat(App& app, size_t index);
void health_dismiss(App& app, size_t index);
void health_validate_on_attach(App& app);
bool health_row_controls(App& app, size_t index);
void health_draw_banner(App& app);
void draw_disasm_tab(App& app);
void draw_autoasm_tab(App& app);
void draw_targets(App& app);
void draw_scanner_tab(App& app);
void draw_hex_tab(App& app);
void draw_runtime_tab(App& app);
void draw_trainer_tab(App& app);
