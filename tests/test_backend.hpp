#pragma once

#include <functional>
#include <string>

void test_backend(const std::function<void(bool, const std::string&)>& check);
// Isolated ownership/admission models only; no native memory/fixture suites.
void run_backend_ownership_regressions(const std::function<void(bool, const std::string&)>& check);
