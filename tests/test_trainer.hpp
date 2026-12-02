#pragma once

#include <functional>
#include <string>

namespace hx { class Target; }

void test_trainer(hx::Target& target, const std::wstring& directory,
                  const std::function<void(bool, const std::string&)>& check);
