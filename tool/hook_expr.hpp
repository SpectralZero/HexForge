// hook_expr.hpp — turn an operator-typed hook target into a Lua address expression.
//
// Accepts a bare hex address, an 0x-prefixed address, module+offset, or dll!func
// and returns the Lua source that yields the address. Pure, so it is unit tested:
// the bug this replaces emitted `umf.hook(0x0x7FF6..., ...)` (a Lua syntax error)
// for an 0x-prefixed address and never resolved module+offset at all.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace hx {

// Returns the Lua expression, or "" when the input cannot be represented.
std::string hook_target_expr(const std::string& raw);

struct NamedBase {
    std::string name;   // module name as the operator typed it or as loaded
    uintptr_t base = 0;
};

// Resolve an address box entry to an absolute address against a set of loaded
// modules. Accepts a bare hex address, 0x-hex, and module+hexOffset (case-
// insensitive module match). Returns 0 when the input is not an address or the
// module is not present; `err` then explains a module miss.
uintptr_t resolve_addr_with_modules(const std::string& raw,
                                    const std::vector<NamedBase>& modules,
                                    std::string* err = nullptr);

} // namespace hx
