#pragma once

#include <functional>
#include <string>

void test_debugger_native(const std::function<void(bool, const std::string&)>& check);
