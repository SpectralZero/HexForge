/*
 * test_hook_expr.cpp — turn an operator-typed hook target into a Lua expression.
 *
 * The reported bug: an 0x-prefixed address became `0x0x...` (a Lua syntax error)
 * and module+offset never resolved. These cases pin every accepted shape so the
 * UI can never again emit a chunk that fails with a confusing Lua error.
 */
#include "test_trainer.hpp"
#include "../tool/hook_expr.hpp"

#include <string>

void test_hook_expr(const std::function<void(bool, const std::string&)>& check) {
    check(hx::hook_target_expr("7FF6CC4441E1") == "0x7FF6CC4441E1",
          "hook expr: a bare hex address becomes 0x-hex");
    check(hx::hook_target_expr("0x7FF6CC4441E1") == "0x7FF6CC4441E1",
          "hook expr: an 0x address is not double-prefixed (the reported syntax error)");
    check(hx::hook_target_expr("  0x7ff6cc4441e1  ") == "0x7ff6cc4441e1",
          "hook expr: surrounding whitespace is ignored");
    check(hx::hook_target_expr("re3.exe+1A2B") == "umf.module_base(\"re3.exe\") + 0x1A2B",
          "hook expr: module+hex offset resolves the module base at run time");
    check(hx::hook_target_expr("0x7FF6+0x20") == "0x7FF6 + 0x20",
          "hook expr: a numeric base with +offset is preserved");
    check(hx::hook_target_expr("kernel32!Sleep") == "\"kernel32!Sleep\"",
          "hook expr: dll!func becomes a quoted string for umf.hook");
    check(hx::hook_target_expr("1234") == "0x1234",
          "hook expr: a digit-only token is treated as hex (matches the hint)");
    check(hx::hook_target_expr("") == "", "hook expr: an empty input yields nothing");
    check(hx::hook_target_expr("not a target") == "", "hook expr: garbage yields nothing");
    check(hx::hook_target_expr("re3.exe+zz") == "", "hook expr: a non-hex offset is refused");
    check(hx::hook_target_expr("0xZZZZ") == "", "hook expr: non-hex digits are refused");
}
