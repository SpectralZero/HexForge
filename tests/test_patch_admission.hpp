#pragma once

#include <functional>
#include <string>

void test_patch_admission(const std::function<void(bool, const std::string&)>& check);
