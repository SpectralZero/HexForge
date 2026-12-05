// hook_expr.hpp — turn an operator-typed hook target into a Lua address expression.
//
// Accepts a bare hex address, an 0x-prefixed address, module+offset, or dll!func
// and returns the Lua source that yields the address. Pure, so it is unit tested:
// the bug this replaces emitted `umf.hook(0x0x7FF6..., ...)` (a Lua syntax error)
// for an 0x-prefixed address and never resolved module+offset at all.
#pragma once

#include <string>

namespace hx {

// Returns the Lua expression, or "" when the input cannot be represented.
std::string hook_target_expr(const std::string& raw);

} // namespace hx
