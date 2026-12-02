#pragma once

#include <functional>
#include <string>

// Actual backend injection owner/parser with isolated immutable Win32 callbacks.
void test_injection(const std::function<void(bool, const std::string&)>& check);
