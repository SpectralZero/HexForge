// app_worker.hpp — scan / auto-track worker launchers (extracted from app.cpp).
#pragma once

#include <cstdint>

struct App;

// Auto-Track hotkey ids/step count live here so app.cpp (hotkey dispatch) and
// app_worker.cpp (arm/disarm) share one definition.
constexpr int HK_AUTOTRACK_BASE = 0xC000;
constexpr int kAutoTrackSteps = 3;

bool start_first_scan(App& app, bool unknown, int typeIndex = -1, const char* input = nullptr,
                      uintptr_t rangeLo = 0, uintptr_t rangeHi = 0, bool forceWritable = false);
bool start_next_scan(App& app, int compare = -1, const char* input = nullptr);
void autotrack_step(App& app, int step);
void autotrack_start(App& app);
void autotrack_stop(App& app);
void start_aob_scan(App& app);
void start_string_scan(App& app);
