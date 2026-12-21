// test_re_workflows.cpp — Tests for C1 Trace Diff, C2 Struct Diff, C4 Lua Codegen (ADR-044..046).
#include "test_trainer.hpp"
#include "../tool/re_workflows.hpp"

#include <cstdint>
#include <functional>
#include <string>

void test_re_workflows(const std::function<void(bool, const std::string&)>& check) {
    // C1: Trace Diff (Baseline A vs Action B)
    {
        const std::string baselineA =
            R"({"function":"0x140001000","calls":100,"rcx":[{"val":4096,"cnt":90},{"val":8192,"cnt":10}],"rdx":[{"val":1,"cnt":100}]})";
        const std::string actionB =
            R"({"function":"0x140001000","calls":120,"rcx":[{"val":4096,"cnt":80},{"val":8192,"cnt":30},{"val":12288,"cnt":10}],"rdx":[{"val":1,"cnt":100},{"val":30,"cnt":20}]})";
        auto diff = hx::diff_trace_json(baselineA, actionB);
        check(diff.size() == 3, "re_workflows(C1): Trace Diff identifies 2 exclusive-B values + 1 spiked (>1.5x) value");
        check(!diff.empty() && diff[0].exclusiveB && diff[0].reg == "rdx" && diff[0].value == 30 && diff[0].countB == 20,
              "re_workflows(C1): exclusive-B values sort ahead of spiked values");
        check(diff.size() >= 2 && diff[1].exclusiveB && diff[1].reg == "rcx" && diff[1].value == 12288,
              "re_workflows(C1): exclusive-B rcx instance pointer surfaced");
        check(diff.size() >= 3 && !diff[2].exclusiveB && diff[2].reg == "rcx" && diff[2].value == 8192 &&
                  diff[2].ratio >= 2.9,
              "re_workflows(C1): 3x spiked rcx value detected with accurate ratio");
    }

    // C2: Struct byte diff helper
    {
        const uint8_t a[4] = { 1, 2, 3, 4 };
        const uint8_t b[4] = { 1, 2, 3, 4 };
        const uint8_t c[4] = { 1, 2, 9, 4 };
        check(!hx::struct_bytes_differ(a, b, 4) && hx::struct_bytes_differ(a, c, 4),
              "re_workflows(C2): struct_bytes_differ detects changed fields cleanly");
    }

    // C4: Live-evidence Lua hook codegen
    {
        std::string obs = hx::generate_lua_hook_script("ammo_write", 0x7FF6390E41E1ULL, "re3.exe+CD41E1",
                                                       "89 41 20 48 8B 7C 24 40", false, 0x25D40996280ULL);
        check(obs.find("umf.aob(\"89 41 20 48 8B 7C 24 40\", \"re3.exe\")") != std::string::npos &&
                  obs.find("if rcx ~= 0x25D40996280 then return end") != std::string::npos &&
                  obs.find("umf.hook(target, function(rcx, rdx, r8, r9)") != std::string::npos &&
                  obs.find("umf.unhook(hid)") != std::string::npos,
              "re_workflows(C4): observation Lua hook codegen emits AOB, RCX filter, and unhook teardown");

        std::string mut = hx::generate_lua_hook_script("ammo_mut", 0x140001000ULL, "app.exe+1000", "", true, 0);
        check(mut.find("umf.module_base(\"app.exe\")") != std::string::npos &&
                  mut.find("base + 0x1000") != std::string::npos &&
                  mut.find("{ mutate = true, allow_any = true }") != std::string::npos &&
                  mut.find("function(rcx, rdx, r8, r9, ctx)") != std::string::npos,
              "re_workflows(C4): mutate Lua hook codegen emits module+RVA, 5th ctx arg, and opt-in mutate table");

        // BUG F3 regression: ambiguous AOB falls back to exact umf.module_base + RVA.
        std::string amb = hx::generate_lua_hook_script("re3.exe+CD41E4", 0x7FF79F1941E4ULL, "re3.exe+CD41E4",
                                                       "", false, 0x2A49F2B9510ULL, true);
        check(amb.find("AOB ambiguous") != std::string::npos &&
                  amb.find("umf.module_base(\"re3.exe\")") != std::string::npos &&
                  amb.find("base + 0xCD41E4") != std::string::npos &&
                  amb.find("umf.aob(") == std::string::npos,
              "re_workflows(F3): ambiguous AOB falls back to exact module+RVA instead of hooking wrong match");
    }
}
