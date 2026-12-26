// app_selftest.hpp — headless self-test entry point (`hexforge_tool.exe --selftest`).
#pragma once

struct App;
extern App* g_app;
bool prepare_app_close() noexcept;
int run_selftest_big_stack();
