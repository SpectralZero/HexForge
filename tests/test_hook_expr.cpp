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

    // Address-box resolver (Disasm): resolves module+offset against loaded modules.
    std::vector<hx::NamedBase> mods{{"re3.exe", 0x140000000ull}, {"kernel32.dll", 0x7FF800000000ull}};
    std::string err;
    check(hx::resolve_addr_with_modules("re3.exe+CD41E1", mods, &err) == 0x140000000ull + 0xCD41E1ull,
          "hook expr: module+offset resolves to the absolute address against loaded modules");
    check(hx::resolve_addr_with_modules("RE3.EXE+10", mods, &err) == 0x140000010ull,
          "hook expr: module match is case-insensitive");
    check(hx::resolve_addr_with_modules("0x1400CD41E1", mods, &err) == 0x1400CD41E1ull,
          "hook expr: a plain 0x address resolves");
    check(hx::resolve_addr_with_modules("1400CD41E1", mods, &err) == 0x1400CD41E1ull,
          "hook expr: a bare hex address resolves");
    err.clear();
    check(hx::resolve_addr_with_modules("notloaded.exe+10", mods, &err) == 0 && !err.empty(),
          "hook expr: an unloaded module resolves to 0 with a reason (the Disasm box clears bug)");
    check(hx::resolve_addr_with_modules("", mods, &err) == 0, "hook expr: empty address resolves to 0");
}
