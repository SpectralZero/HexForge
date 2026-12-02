#pragma once

#include <functional>
#include <string>

// Run in an isolated process. HX_POINTER_INDEX_TEST_MAIN adds real crash tests.
void test_pointer_index(const std::function<void(bool, const std::string&)>& check);
