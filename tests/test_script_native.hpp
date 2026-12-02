#pragma once

#include <functional>
#include <string>

void test_script_native(const std::function<void(bool, const std::string&)>& check);
