#pragma once

#include <functional>
#include <string>

void run_debug_controller_regressions(const std::function<void(bool, const std::string&)>& check);
void test_debug_controller(const std::function<void(bool, const std::string&)>& check);
