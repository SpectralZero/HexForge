// app_selftest.cpp — headless self-test (hexforge_tool.exe --selftest).
// Extracted verbatim from tool/app.cpp in v2.7.0 Phase 1 cleanup.
#include "app_selftest.hpp"
#include "app_utils.hpp"
#include "app_state.hpp"
#include "app_ipc.hpp"
#include "app_patch.hpp"
#include "app_worker.hpp"
#include "ptrmap_io.hpp"
#include "ui_trainer.hpp"
#include "backend.hpp"
#include "trainer.hpp"
#include "autoasm.hpp"
#include "struct_codegen.hpp"
#include "xref_index.hpp"
#include "trainer_layout.hpp"
#include "signature.hpp"
#include "recipe.hpp"
#include "ct_import.hpp"
#include "ct_tree.hpp"
#include "hook_expr.hpp"
#include "lua_text.hpp"
#include "mod_packager.hpp"
#include "ui_struct.hpp"
#include "../tests/test_trainer.hpp"
#include "../tests/test_backend.hpp"
#include "../tests/test_debug_controller.hpp"
#include "../tests/test_debugger_native.hpp"

#include <windows.h>
#include <Zydis/Zydis.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <memory>
#include <new>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_set>
#include <vector>

// ── headless self-test (hexforge_tool.exe --selftest) ────────────────────────
// Exercises the auto-assembler end to end against this very process: allocate a
// scratch "code site", detour it into a cave, verify the emitted bytes, then
// Disable and verify the original bytes came back while published caves remain
// executable and immutable. External child tests verify exact-exit retirement.
// Results go to hexforge-selftest.txt next to the exe; exit code = failures.
static int run_selftest() {
    int fails = 0, checks = 0;
    HANDLE report = CreateFileW((exe_dir() + L"hexforge-selftest.txt").c_str(), GENERIC_WRITE,
                                FILE_SHARE_READ, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (report == INVALID_HANDLE_VALUE) return 1;
    bool reportFailed = false;
    auto record = [&](const std::string& text) {
        DWORD written = 0;
        if (!WriteFile(report, text.data(), (DWORD)text.size(), &written, nullptr) || written != text.size())
            reportFailed = true;
    };
    auto check = [&](bool ok, const std::string& what) {
        std::string line = (ok ? "[ ok ] " : "[FAIL] ") + what + "\n";
        record(line); // a crash must not leave an old successful report behind
        ++checks;
        if (!ok) fails++;
    };

    hx::Target t;
    std::string err;
    if (!t.attach(GetCurrentProcessId(), err)) {
        check(false, "attach to self: " + err);
    } else {
        check(true, "attached to self");
    test_trainer(t, exe_dir(), check);
    test_backend(check);
    test_debug_controller(check);
    test_debugger_native(check);

        // A scratch page stands in for game code, so nothing real is patched.
        uintptr_t site = (uintptr_t)VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        check(site != 0, "fixture-owned native scratch site");
        const uint8_t orig[6] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66 };
        if (site) {
            check(t.write(site, orig, sizeof(orig)), "seed original bytes at the site");

            char script[1024];
            snprintf(script, sizeof(script),
                     "[ENABLE]\n"
                     "alloc(newmem, 256, 0x%llX)\n"
                     "label(returnhere)\n"
                     "\n"
                     "newmem:\n"
                     "  mov [rcx+14], 999\n"
                     "  db 11 22 33 44 55 66\n"
                     "  jmp returnhere\n"
                     "\n"
                     "0x%llX:\n"
                     "  jmp newmem\n"
                     "  nop\n"
                     "\n"
                     "returnhere:\n"
                     "[DISABLE]\n",
                     (unsigned long long)site, (unsigned long long)site);

            hx::ActiveScript act;
            hx::AsmResult res;
            bool ok = hx::asm_enable(t, script, "selftest", act, res);
            auto has_orig = [&] {
                uint8_t bytes[6] = {};
                return t.read(site, bytes, sizeof(bytes)) && memcmp(bytes, orig, sizeof(orig)) == 0;
            };
            check(!ok && !res.ok && res.error.find("not in an enumerated") != std::string::npos &&
                  act.restore.empty() && act.allocs.empty() && has_orig(),
                  "asm_enable: private scratch origins are refused by the verified publisher");

            // The supported raw-detour path still copies original instructions into
            // a cave, publishes a detour, and restores exact bytes; exercise it on a
            // sequence that decodes as a real leaf.
            const uint8_t leaf[6] = {0xB8, 0x01, 0x00, 0x00, 0x00, 0xC3}; // mov eax,1; ret
            check(t.write(site, leaf, sizeof(leaf)), "raw-detour fixture seeds a leaf function");
            hx::ReplaceResult rep = hx::replace_instructions(t, site, "add eax, 1", true);
            check(rep.ok, std::string("raw detour installs a cave") + (rep.ok ? "" : ": " + rep.error));
            if (rep.ok) {
                uint8_t patched[5] = {};
                check(t.read(site, patched, sizeof(patched)) && patched[0] == 0xE9,
                      "raw detour writes an E9 entry jump");
                check(hx::revert_replacement(t, rep), "raw detour reverts");
                uint8_t after[6] = {};
                check(t.read(site, after, sizeof(after)) && memcmp(after, leaf, sizeof(leaf)) == 0,
                      "raw detour revert restores exact original bytes");
            }
            VirtualFree((void*)site, 0, MEM_RELEASE);
        }

        // a bad script must fail cleanly with a message, not crash
        {
            hx::ActiveScript act2;
            hx::AsmResult res2;
            bool bad = hx::asm_enable(t, "[ENABLE]\nnewmem:\n  frobnicate rax\n", "bad", act2, res2);
            check(!bad && !res2.error.empty(), "a bad instruction reports an error instead of crashing");
        }
        {
            hx::ActiveScript act3;
            hx::AsmResult res3;
            bool bad = hx::asm_enable(t, "[ENABLE]\n  mov rax, 1\n", "noorigin", act3, res3);
            check(!bad && !res3.error.empty(), "missing origin line is rejected");
        }
        {
            hx::ActiveScript act;
            hx::AsmResult res;
            check(!hx::asm_enable(t, "[ENABLE]\n0x140001000:\nassert(0x10000, 90)\n", "assert", act, res) &&
                  res.error.find("assertion spans an unreadable") != std::string::npos,
                  "assert directives are enforced and unreadable evidence is refused");
        }

        // ── kind=2 script cheat: the exported-trainer path ──
        // A cave script must survive the .hexforge round trip and then arm and
        // disarm as a trainer cheat, because that is how it ships to a user.
        {
            uintptr_t site = (uintptr_t)VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
            if (site) {
                const uint8_t seed[8] = { 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88 };
                t.write(site, seed, sizeof(seed));
                char script[1024];
                snprintf(script, sizeof(script),
                         "[ENABLE]\n"
                         "alloc(newmem, 256, 0x%llX)\n"
                         "label(returnhere)\n"
                         "newmem:\n"
                         "  pushad\n"
                         "  mov [rcx+14], 999\n"
                         "  popad\n"
                         "  db 11 22 33 44 55 66 77 88\n"
                         "  jmp returnhere\n"
                         "0x%llX:\n"
                         "  jmp newmem\n"
                         "  nop\n"
                         "  nop\n"
                         "  nop\n"
                         "returnhere:\n"
                         "[DISABLE]\n",
                         (unsigned long long)site, (unsigned long long)site);

                hx::TrainerDoc doc;
                doc.title = "selftest";
                doc.target = "none.exe";
                hx::Cheat sc;
                sc.kind = 2;
                sc.script = script;
                snprintf(sc.label, sizeof(sc.label), "cave cheat");
                doc.cheats.push_back(sc);

                std::string text = hx::serialize_trainer(doc);
                hx::TrainerDoc back;
                bool parsed = hx::parse_trainer(text, back) && back.cheats.size() == 1;
                check(parsed, "kind=2 cheat survives serialize/parse");
                check(parsed && back.cheats[0].kind == 2 &&
                          back.cheats[0].script == std::string(script),
                      "kind=2 script round-trips byte-for-byte (newlines escaped)");

                if (parsed) {
                    std::string perr;
                    bool armed = hx::apply_patch_cheat(t, back.cheats[0], true, &perr);
                    check(!armed && perr.find("not in an enumerated") != std::string::npos &&
                          !back.cheats[0].rtApplied && !hx::code_cheat_owns_memory(back.cheats[0]),
                          "kind=2 cheat refuses private scratch origins at admission");
                    if (armed) {
                        uint8_t head = 0;
                        t.read(site, &head, 1);
                        check(head == 0xE9, "kind=2 cheat installed the detour");

                        // arming a second cheat on the same site must be refused
                        hx::Cheat dup = back.cheats[0];
                        dup.rtApplied = false;
                        dup.rtScript = hx::ActiveScript{};
                        std::vector<hx::ActiveScript> busy = hx::armed_code_patches(t, back.cheats);
                        std::string derr;
                        bool dok = hx::apply_patch_cheat(t, dup, true, &derr, &busy);
                        check(!dok && derr.find("already patched") != std::string::npos,
                              "a second cheat on the same site is refused");
                        if (dok) hx::apply_patch_cheat(t, dup, false);

                        App trainerOwner;
                        trainerOwner.cheats = back.cheats;
                        auto uiBusy = code_patch_owners(trainerOwner);
                        hx::ActiveScript aa;
                        hx::AsmResult ar;
                        check(!hx::asm_enable(t, script, "overlap", aa, ar, false, &uiBusy) &&
                              ar.error.find("already patched") != std::string::npos && aa.allocs.empty(),
                              "Auto Asm uses trainer-script ownership and refuses overlap");
                        bool caveRefused = false;
                        if (!back.cheats[0].rtScript.allocs.empty()) {
                            const auto& allocation = back.cheats[0].rtScript.allocs[0];
                            char caveScript[128];
                            snprintf(caveScript, sizeof(caveScript), "0x%llX:\nnop\n",
                                     (unsigned long long)(allocation.addr + allocation.span - 1));
                            caveRefused = !hx::asm_enable(t, caveScript, "cave overlap", aa, ar, false, &uiBusy) &&
                                          ar.error.find("allocated") != std::string::npos;
                        }
                        check(caveRefused, "another script cannot patch an owner's page-rounded cave padding");

                        App asmOwner;
                        asmOwner.aaActive = {back.cheats[0].rtScript};
                        uiBusy = code_patch_owners(asmOwner);
                        dup = back.cheats[0];
                        dup.rtApplied = false;
                        dup.rtScript = hx::ActiveScript{};
                        check(!hx::apply_patch_cheat(t, dup, true, &derr, &uiBusy) && !dup.rtApplied,
                              "trainer scripts also refuse overlap with Auto Asm owners");

                        hx::apply_patch_cheat(t, back.cheats[0], false);
                        uint8_t after[8] = {};
                        t.read(site, after, sizeof(after));
                        check(memcmp(after, seed, sizeof(seed)) == 0,
                              "kind=2 cheat disarm restored the original bytes");
                        check(!back.cheats[0].rtApplied, "kind=2 cheat clears its applied state");
                    }
                }
                VirtualFree((void*)site, 0, MEM_RELEASE);
            }
        }
    }

    // Static transaction validation must fail before touching any scratch-site
    // bytes. All addresses below are local allocations, never a live game.
    {
        uintptr_t site = (uintptr_t)VirtualAlloc(nullptr, 0x1000, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        check(site != 0, "transaction tests allocate a scratch site");
        if (site) {
            const uint8_t seed[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
            check(t.write(site, seed, sizeof(seed)), "transaction tests seed the original bytes");
            auto address = [](uintptr_t at) {
                char b[32];
                snprintf(b, sizeof(b), "0x%llX", (unsigned long long)at);
                return std::string(b);
            };
            const std::string origin = address(site) + ":\n";
            auto unchanged = [&] {
                uint8_t after[8] = {};
                return t.read(site, after, sizeof(after)) && memcmp(after, seed, sizeof(seed)) == 0;
            };
            auto reject = [&](const std::string& source, const std::string& what) {
                hx::ActiveScript act;
                hx::AsmResult res;
                bool ok = hx::asm_enable(t, source, what, act, res);
                check(!ok && !res.ok && !res.error.empty() && act.restore.empty() && act.allocs.empty() && unchanged(),
                      what + " (no target writes or lost ownership)");
                if (!act.restore.empty() || !act.allocs.empty()) hx::asm_disable(t, act);
            };

            char wrapped[48];
            snprintf(wrapped, sizeof(wrapped), "0x1%016llX", (unsigned long long)site);
            reject(origin + "db 90\n" + wrapped + ":\ndb CC\n", "overflowing origin literal is refused");
            reject("0xFFFFFFFFFFFFFFFF+" + address(site) + ":\nnop\n", "address addition overflow is refused");
            reject(address(site) + "-" + address(site) + "-1+" + address(site) + ":\nnop\n",
                   "intermediate address subtraction underflow is refused");
            reject("define(limit, 0xFFFFFFFFFFFFFFFF*2)\n" + origin + "dq limit\n",
                   "expression multiplication overflow is refused");
            reject("define(limit, 10/0)\n" + origin + "dq limit\n", "division by zero is refused");
            reject(origin + "mov rax, 0xFFFFFFFFFFFFFFFF+1\n", "immediate expression overflow is refused");
            reject(origin + "mov eax, 1++2\n", "empty arithmetic terms are refused");
            reject(origin + "mov rax, \"hexforge-no-such-module.dll\"+1\n",
                   "missing instruction modules never substitute address zero");
            reject("alloc(newmem, 18446744073709551617)\n" + origin + "nop\n",
                   "overflowing allocation sizes cannot wrap to one byte");
            reject("alloc(newmem, -18446744073709551615)\n" + origin + "nop\n",
                   "negative allocation sizes cannot wrap to one byte");
            reject("alloc(newmem, 1)\ndefine(newmem, 1)\n" + origin + "nop\n",
                   "a constant cannot replace an owned allocation symbol");
            reject("alloc(newmem, 1) trailing\n" + origin + "nop\n",
                   "directive parsing never discards trailing text");

            const std::string cave = "alloc(newmem, 1, " + address(site) + ")\n";
            reject(cave + origin + "jmp newmem\nnewmem:\ndb 90 C3\n",
                   "oversized cave bodies cannot be reclassified as patches");
            reject(cave + "newmem:\nnop\nnop\n" + origin + "jmp newmem\n",
                   "a cave cursor cannot run past its declared end");
            reject(cave + "newmem+1:\nnop\n" + origin + "jmp newmem\n",
                   "an origin at the cave's logical end is refused");
            reject(cave + "newmem+100:\nnop\n" + origin + "jmp newmem\n",
                   "writes in page-rounded allocation slack are refused");
            reject(cave + "newmem-1:\ndb 90 C3\n" + origin + "jmp newmem\n",
                   "a patch crossing into a cave is refused");
            reject(cave + "newmem:\nnop\nnewmem:\nret\n" + origin + "jmp newmem\n",
                   "re-entering a cave cannot overwrite its earlier body");

            reject(origin + "db 90 C3\n" + origin + "db CC\n", "duplicate patch origins are refused");
            reject(origin + "db 90 C3 CC\n" + address(site + 1) + ":\ndb 90 90 CC\n",
                   "partially overlapping patch ranges are refused");
            reject(origin + "db 90 C3 CC 90\n" + address(site + 1) + ":\ndb CC\n",
                   "contained patch ranges are refused");
            reject(address(site + 1) + ":\ndb 90 CC\n" + origin + "db 90 C3\n",
                   "reverse-ordered overlaps are refused");
            reject(cave + "newmem:\nret\n" + origin + "jmp newmem\n0x1:\nnop\n",
                   "unreadable later originals are discovered before the first detour");
            reject("0xFFFFFFFFFFFFFFFF:\nnop\n", "instruction address advancement cannot wrap");

            std::string nul = cave + origin + "nop\n";
            nul.push_back('\0');
            nul += "junk\n";
            reject(nul, "embedded NUL cannot hide a script suffix");
            reject(origin + "mov eax, 1" + std::string(210, ' ') + "junk\n",
                   "an overlong operand cannot apply its valid prefix");

            hx::ActiveScript act;
            hx::AsmResult res;
            auto admission_only = [&](const std::string& source, const std::string& what) {
                bool accepted = hx::asm_enable(t, source, what, act, res, true);
                check(!accepted && res.error.find("not in an enumerated") != std::string::npos &&
                      act.allocs.empty() && act.restore.empty() && unchanged(),
                      what + " assembles and is refused only at admission");
            };
            auto refused = [&](const std::string& source, const std::string& what) {
                bool accepted = hx::asm_enable(t, source, what, act, res);
                check(!accepted && !res.error.empty() && act.allocs.empty() && act.restore.empty() && unchanged(),
                      what + " is refused without writes or retained ownership");
            };

            std::string exact = origin + "nop\n//";
            exact.resize(hx::kMaxAsmSource, 'x');
            check(!hx::asm_enable(t, exact, "source boundary", act, res, true) &&
                  res.error.find("source budget") == std::string::npos &&
                  act.allocs.empty() && act.restore.empty() && unchanged(),
                  "the exact 1 MiB source boundary is accepted by the source check and refused only at admission");
            reject(exact + 'x', "the source budget plus one is refused");
            std::string lineBoundary = "alloc(newmem, 65536)\nnewmem:\n";
            for (size_t i = 0; i < hx::kMaxAsmLines - 2; ++i) lineBoundary += "nop\n";
            check(!hx::asm_enable(t, lineBoundary, "line boundary", act, res, true) &&
                  res.error.find("line budget") == std::string::npos &&
                  act.allocs.empty() && unchanged(),
                  "the exact line budget is accepted by the line check and refused only at admission");
            reject(lineBoundary + "nop\n", "the physical line budget plus one is refused");
            std::string expanded = cave + "newmem:\n";
            for (size_t i = 0; i < hx::kMaxAsmLines / 15 + 1; ++i) expanded += "pushad\n";
            reject(expanded, "macro expansion is bounded before allocating caves");

            std::string reserved;
            for (int i = 0; i < 4; ++i) reserved += "alloc(mem" + std::to_string(i) + ", 16777216)\n";
            check(!hx::asm_enable(t, reserved + origin + "nop\n", "reservation boundary", act, res, true) &&
                  res.error.find("64 MiB") == std::string::npos &&
                  res.error.find("reservation budget") == std::string::npos &&
                  act.allocs.empty() && unchanged(),
                  "the exact 64 MiB reservation boundary is accepted and refused only at admission");
            reject(reserved + "alloc(excess, 1)\n" + origin + "nop\n",
                   "page-rounded aggregate cave reservations cannot exceed the budget");

            refused(cave + origin + "jmp newmem\nnewmem:\nret\n",
                    "an exact-fit cave on a private origin");
            refused(origin + "db 90 C3\n" + address(site + 2) + ":\ndb CC 90\n",
                    "adjacent patches on private origins");
            refused(address(site + 2) + ":\ndb CC 90\n" + origin + "db 90 C3\n",
                    "reverse-ordered patches on private origins");

            // Expression parsing is proved by reaching admission; the assembled
            // machine effect is checked directly in the scratch page because the
            // restricted publisher refuses to install at a private origin.
            admission_only("define(OFF, -0x10)\n" + origin + "mov eax, [rcx-OFF]\nret\n",
                           "a negative-offset expression");
            admission_only("define(OFF, -0x10)\n" + origin + "mov eax, 5+OFF\nret\n",
                           "a negative-symbol addition expression");
            admission_only("define(OFF, -0x10)\n" + origin + "mov eax, 2*OFF\nret\n",
                           "a negative-symbol multiplication expression");
            admission_only(origin + "dq 0x10 + 1\n", "a spaced data expression");
            admission_only("define(X, -1)\n" + origin + "DB X 90\n", "an uppercase signed byte list");
            auto run_bytes = [&](const std::string& source, uintptr_t at, std::vector<uint8_t>& out) {
                t.write(site, seed, sizeof(seed));
                hx::AsmResult ar;
                if (!hx::asm_block(source, at, out, ar) || out.empty() || !t.write(at, out.data(), out.size())) return false;
                return true;
            };
            std::vector<uint8_t> built;
            check(run_bytes("mov rax, -1\nret\n", site, built) && ((int64_t (*)(void))site)() == -1,
                  "negative constants remain distinct from unsigned addresses");
            check(run_bytes("mov rax, -0x8000000000000000\nret\n", site, built) &&
                  ((int64_t (*)(void))site)() == INT64_MIN,
                  "signed definitions preserve exact qword bit patterns");
            check(run_bytes("mov eax, -1\nret\n", site, built) && ((int (*)(void))site)() == -1,
                  "negative immediate arithmetic still executes correctly");
            alignas(8) uint8_t object[64] = {};
            int32_t before = 17, after = 42;
            memcpy(object + 0x10, &before, sizeof(before));
            memcpy(object + 0x30, &after, sizeof(after));
            check(run_bytes("mov eax, [rcx+0x10]\nret\n", site, built) &&
                  ((int (*)(void*))site)(object + 0x20) == 42,
                  "subtracting a negative symbol reads the positive memory offset");
            check(run_bytes("mov eax, 0x11\nret\n", site, built) && ((int (*)(void))site)() == 0x11,
                  "spaced expression arithmetic produces the expected immediate");
            check(run_bytes("mov al, -1\nret\n", site, built) && built.size() >= 3 && built[1] == 0xFF,
                  "uppercase signed byte immediates remain valid");
            check(run_bytes("mov eax, -11\nret\n", site, built) && ((int (*)(void))site)() == -11,
                  "adding a negative symbol preserves immediate arithmetic");
            check(run_bytes("mov eax, -32\nret\n", site, built) && ((int (*)(void))site)() == -32,
                  "multiplying a negative symbol preserves its sign");
            t.write(site, seed, sizeof(seed));
            hx::ActiveScript owned;
            owned.pid = t.pid();
            owned.sessionID = t.pin_session().identity();
            owned.name = "existing owner";
            owned.restore.push_back({site, std::vector<uint8_t>(seed, seed + sizeof(seed))});
            check(!hx::asm_enable(t, origin + "nop\n", "replacement", owned, res) &&
                  owned.name == "existing owner" && owned.restore.size() == 1 && unchanged(),
                  "Enable cannot overwrite an output record that still owns undo state");
            hx::asm_disable(t, owned);
            std::string undoError;
            check(!hx::asm_disable(t, owned, &undoError) && owned.restore.size() == 1 &&
                  undoError.find("uncertified") != std::string::npos,
                  "uncertified byte undo is refused and retained");
            owned.restore.clear();

            uintptr_t allocation = t.alloc_exec(site, 0x1000);
            check(allocation != 0, "failed-release test allocates a cave");
            if (allocation) {
                // An unaligned address can round down and release successfully.
                // A null release base is deterministically refused by Target.
                owned.allocs = {{0, 0x1000, 0x1000}};
                std::string error;
                check(!hx::asm_disable(t, owned, &error) && owned.allocs.size() == 1 && !error.empty(),
                      "a refused release retains its allocation record");
                if (owned.allocs.size() == 1) {
                    owned.allocs[0].addr = allocation;
                    check(hx::asm_disable(t, owned, &error) && owned.allocs.empty(),
                          "allocation cleanup can be retried after correcting the release base");
                } else {
                    check(false, "allocation ownership was unexpectedly discarded");
                    t.free_exec(allocation);
                }
            }
            check(t.alloc_exec(UINTPTR_MAX, 1) == 0, "invalid near-allocation preferences cannot wrap");
            VirtualFree((void*)site, 0, MEM_RELEASE);
        }
    }

    // Pointer cheats use the same shared path in both binaries. Simulate an
    // object's relocation and missing roots without touching a game process.
    {
        struct Values { int64_t large; int32_t ammo; float health; } first{0, 12, 1.5f}, second{0, 30, 2.5f};
        struct Node { uintptr_t padding; Values* values; } a{0, &first}, b{0, &second};
        static Node* root = nullptr;
        root = &a;
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring module = exe;
        module = module.substr(module.find_last_of(L"\\/") + 1);
        hx::Cheat c;
        c.kind = 3;
        c.type = 2;
        c.freeze = true;
        c.pointer.module = module;
        c.pointer.module_offset = (uintptr_t)&root - (uintptr_t)GetModuleHandleW(nullptr);
        c.pointer.offsets = { (int64_t)offsetof(Node, values), (int64_t)offsetof(Values, ammo) };
        c.addr = (uintptr_t)&first.ammo; // deliberately poison the obsolete-address fallback
        snprintf(c.value, sizeof(c.value), "777");
        check(hx::resolve_value_address(t, c) == (uintptr_t)&first.ammo,
              "pointer cheat resolves a module-relative, two-hop path");
        check(hx::apply_value_cheat(t, c, true) && first.ammo == 777,
              "pointer cheat freezes the resolved value");
        root = &b;
        snprintf(c.value, sizeof(c.value), "888");
        check(hx::apply_value_cheat(t, c, true) && second.ammo == 888 && first.ammo == 777,
              "pointer cheat follows a relocated object without writing the old address");
        root = nullptr;
        check(!hx::apply_value_cheat(t, c, true) && !c.rtAddr && !c.rtError.empty() && second.ammo == 888,
              "null pointer root pauses writes and clears the cached endpoint");
        root = &b;
        b.values = nullptr;
        check(!hx::apply_value_cheat(t, c) && first.ammo == 777 && second.ammo == 888,
              "null intermediate pointer never falls back to the old address");
        b.values = &second;
        snprintf(c.value, sizeof(c.value), "999");
        check(hx::apply_value_cheat(t, c, true) && second.ammo == 999,
              "pointer freeze resumes automatically when the path returns");
        c.freezeMode = 1;
        second.ammo = 150;
        snprintf(c.value, sizeof(c.value), "100");
        check(hx::apply_value_cheat(t, c, true) && second.ammo == 150,
              "pointer floor freeze permits increases above the floor");
        second.ammo = 20;
        check(hx::apply_value_cheat(t, c, true) && second.ammo == 100,
              "pointer floor freeze restores values below the floor");
        c.freezeMode = 2;
        second.ammo = 20;
        check(hx::apply_value_cheat(t, c, true) && second.ammo == 20,
              "pointer cap freeze permits values below the cap");
        second.ammo = 150;
        check(hx::apply_value_cheat(t, c, true) && second.ammo == 100,
              "pointer cap freeze limits values above the cap");
        c.mode = 1;
        snprintf(c.value, sizeof(c.value), "200");
        check(hx::apply_value_cheat(t, c) && second.ammo == 200,
              "pointer Set-once writes independently of freeze mode");
        root = (Node*)((uintptr_t)&b.values + 8);
        c.pointer.offsets[0] = -8;
        check(hx::resolve_value_address(t, c) == (uintptr_t)&second.ammo,
              "pointer resolver supports signed negative offsets");
        root = &b;
        c.pointer.offsets[0] = (int64_t)offsetof(Node, values);
        hx::PtrChain bad = c.pointer;
        bad.offsets[0] = INT64_MAX;
        check(t.resolve_chain(bad) == 0, "pointer resolver rejects unreachable positive offsets");
        bad.offsets[0] = INT64_MIN;
        check(t.resolve_chain(bad) == 0, "pointer resolver rejects subtraction underflow");
        bad = c.pointer;
        bad.module_offset = SIZE_MAX;
        check(t.resolve_chain(bad) == 0, "pointer root must be inside the loaded module");
        bad = c.pointer;
        bad.module = L"hexforge-no-such-module.dll";
        check(t.resolve_chain(bad) == 0, "missing pointer module is unresolved");
        bad = c.pointer;
        for (auto& ch : bad.module) ch = (wchar_t)towupper(ch);
        check(t.resolve_chain(bad) == (uintptr_t)&second.ammo, "pointer module names are case-insensitive");
        c.type = 3;
        c.pointer.offsets.back() = (int64_t)offsetof(Values, large);
        snprintf(c.value, sizeof(c.value), "9223372036854775806");
        check(hx::apply_value_cheat(t, c) && second.large == INT64_MAX - 1,
              "pointer int64 Set preserves all bits without a double round-trip");
        snprintf(c.value, sizeof(c.value), "9223372036854775808");
        check(!hx::apply_value_cheat(t, c) && second.large == INT64_MAX - 1,
              "out-of-range pointer value is refused without writing");
        c.type = 4;
        c.pointer.offsets.back() = (int64_t)offsetof(Values, health);
        snprintf(c.value, sizeof(c.value), "7.5");
        check(hx::apply_value_cheat(t, c) && second.health == 7.5f, "pointer float Set uses the selected type");
        snprintf(c.value, sizeof(c.value), "not-a-number");
        check(!hx::apply_value_cheat(t, c) && second.health == 7.5f,
              "malformed pointer value is refused without writing");
        c.type = 2;
        c.pointer.offsets = { -8, (int64_t)offsetof(Values, ammo) };
        c.mode = 0;
        c.hotkey = VK_F3;
        c.freezeMode = 1;
        snprintf(c.label, sizeof(c.label), "pointer ammo");
        snprintf(c.value, sizeof(c.value), "100");
        hx::TrainerDoc doc;
        doc.cheats.push_back(c);
        std::string serialized = hx::serialize_trainer(doc);
        hx::TrainerDoc loaded;
        bool parsed = hx::parse_trainer(serialized, loaded) && loaded.cheats.size() == 1;
        check(parsed && loaded.cheats[0].kind == 3 && loaded.cheats[0].pointer.module == c.pointer.module &&
              loaded.cheats[0].pointer.module_offset == c.pointer.module_offset && loaded.cheats[0].pointer.offsets == c.pointer.offsets,
              "pointer cheat round-trips root, module and signed hops through .hexforge");
        check(parsed && !loaded.cheats[0].addr && !loaded.cheats[0].rtAddr && loaded.cheats[0].freeze &&
              loaded.cheats[0].hotkey == VK_F3 && loaded.cheats[0].freezeMode == 1,
              "pointer serialization preserves settings but never cached addresses");
        std::wstring exported = exe_dir() + L"hexforge-selftest-pointer.exe";
        bool embedded = CopyFileW((exe_dir() + L"hexforge_trainer.exe").c_str(), exported.c_str(), FALSE) &&
                        hx::append_trainer_overlay(exported, doc);
        hx::TrainerDoc embeddedDoc;
        bool extracted = embedded && hx::read_embedded_trainer(embeddedDoc, exported);
        check(extracted && embeddedDoc.cheats.size() == 1 && embeddedDoc.cheats[0].kind == 3,
              "exported trainer overlay includes pointer cheats");
        check(extracted && embeddedDoc.cheats[0].pointer.offsets == c.pointer.offsets &&
              embeddedDoc.cheats[0].pointer.module_offset == c.pointer.module_offset,
              "exported pointer path survives binary overlay extraction");
        DeleteFileW(exported.c_str());
        std::vector<hx::Cheat> reset = { c };
        hx::reset_code_cheat_state(reset);
        check(!reset[0].rtAddr && reset[0].freeze && reset[0].rtError.empty(),
              "process-state reset keeps pointer freeze enabled and discards stale status");
        const char* invalidPaths[] = {
            "module.dll|GG|0", "module.dll|0|", "module.dll|0|8,,4", "module.dll|0|8,trailing",
            "module.dll|0|FFFFFFFFFFFFFFFFF", "module.dll|0|0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0"
        };
        for (const char* fields : invalidPaths) {
            hx::TrainerDoc rejected;
            check(!hx::parse_trainer(std::string("HEXFORGE1\nbad|DEAD|2|9|1|0|0||0|3|||") + fields + "\n", rejected)
                  && rejected.cheats.empty(), "malformed pointer fields reject the document, not a fallback value cheat");
        }
        hx::TrainerDoc legacy;
        check(hx::parse_trainer("HEXFORGE1\nlegacy|10000|2|7|0|0|0||0|0|\n", legacy) &&
              legacy.cheats.size() == 1 && legacy.cheats[0].kind == 0 && legacy.cheats[0].pointer.offsets.empty(),
              "legacy eleven-field trainer documents remain readable");
        root = nullptr;
    }

    // asm_block assembles plain lines
    {
        std::vector<uint8_t> bytes;
        hx::AsmResult r;
        bool ok = hx::asm_block("nop\nret\n", 0x140001000ULL, bytes, r);
        check(ok && bytes.size() == 2 && bytes[0] == 0x90 && bytes[1] == 0xC3, "asm_block: nop+ret");
        check(!hx::asm_block("mov eax, [0x100000000]", 0x140001000ULL, bytes, r),
              "asm_block propagates a rejected memory encoding");
        check(!hx::asm_block("jmp 0x240001005", 0x140001000ULL, bytes, r),
              "asm_block propagates an out-of-range branch");
    }
    {
        hx::ActiveScript owner;
        owner.name = "cave owner";
        owner.restore.push_back({0x10000, std::vector<uint8_t>(8, 0x90)});
        std::vector<hx::ActiveScript> busy = { owner };
        check(!hx::patch_conflict(0x10004, 1, busy).empty(), "NOP overlap guard refuses bytes owned by a cave");
        check(hx::patch_conflict(0x10008, 1, busy).empty(), "adjacent code patches do not falsely overlap");
        for (const char* value : { "0", "-1", "17", "999", "garbage", "5trailing" }) {
            hx::Cheat nop;
            nop.kind = 1;
            snprintf(nop.value, sizeof(nop.value), "%s", value);
            std::string error;
            check(!hx::apply_patch_cheat(t, nop, true, &error) && !nop.rtApplied &&
                  error.find("restricted verified publisher") != std::string::npos,
                  "NOP patches are refused by the restricted verified publisher before scanning or writing");
        }
        volatile uint8_t site = 0xCC;
        hx::Cheat applied;
        applied.kind = 1;
        applied.rtAddr = (uintptr_t)&site;
        applied.rtOrigLen = 1;
        applied.rtOrig[0] = 0x90;
        applied.rtApplied = true;
        applied.rtPid = t.pid();
        applied.rtSessionID = t.pin_session().identity();
        snprintf(applied.value, sizeof(applied.value), "999");
        std::string undoError;
        check(!hx::apply_patch_cheat(t, applied, false, &undoError) && site == 0xCC && applied.rtApplied &&
              undoError.find("uncertified NOP undo") != std::string::npos,
              "NOP Disable refuses to replay uncertified live bytes and retains ownership");
    }

    // ── cave relocation safety ──
    // A relative branch copied byte-for-byte into a cave would jump to the
    // wrong place. It must be re-emitted with an absolute target.
    {
        const uint8_t code[] = { 0xE8, 0x00, 0x10, 0x00, 0x00,   // call rel32 +0x1000
                                 0x48, 0x89, 0xC8 };             // mov rax, rcx
        const uintptr_t at = 0x140001000ULL;
        int reloc = 0, unsafe = 0;
        std::string body = relocate_block(at, code, (int)sizeof(code), reloc, unsafe);
        check(reloc == 1 && unsafe == 0, "relocate_block: relative branch rewritten, nothing flagged");
        check(body.find("call 0x140002005") != std::string::npos,
              "relocate_block: branch re-emitted with its absolute target");
        check(body.find("db 48 89 C8") != std::string::npos,
              "relocate_block: position-independent bytes kept as db");
        std::vector<hx::ModuleEntry> modules = { { L"game.exe", 0x140000000ULL, 0x10000 } };
        std::string portable = relocate_block(at, code, (int)sizeof(code), reloc, unsafe, &modules);
        check(portable.find("call \"game.exe\"+0x2005") != std::string::npos,
              "generated branch targets stay module-relative for exported trainers");

        // the rewritten line must still reach the SAME target from a new address
        std::vector<uint8_t> enc;
        hx::AsmResult r;
        if (hx::asm_block("call 0x140002005", 0x140100000ULL, enc, r) && enc.size() == 5) {
            int32_t rel = 0;
            memcpy(&rel, enc.data() + 1, 4);
            uintptr_t landed = (uintptr_t)(0x140100000ULL + 5 + (int64_t)rel);
            check(enc[0] == 0xE8 && landed == 0x140002005ULL,
                  "relocated branch still reaches the original target from the cave");
        } else {
            check(false, "relocated branch re-assembles");
        }
    }
    // RIP-relative operands cannot be moved by re-encoding: they must be flagged.
    {
        const uint8_t code[] = { 0x48, 0x8B, 0x05, 0x00, 0x00, 0x00, 0x00 };  // mov rax,[rip+0]
        int reloc = 0, unsafe = 0;
        std::string body = relocate_block(0x140001000ULL, code, (int)sizeof(code), reloc, unsafe);
        check(unsafe == 1, "relocate_block: RIP-relative operand flagged as unsafe to move");
        check(body.find("UNSAFE TO MOVE") != std::string::npos,
              "relocate_block: RIP-relative warning is written into the script");
        std::vector<uint8_t> bytes;
        hx::AsmResult res;
        check(!hx::asm_block(body, 0x140100000ULL, bytes, res),
              "RIP-relative template is blocked until explicitly rewritten");
    }
    // A branch that targets inside the patched region is called out. (A branch to
    // exactly addr+len is the normal "jump past the patch" and stays silent.)
    {
        const uint8_t code[] = { 0xEB, 0x02, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };  // jmp +2
        int reloc = 0, unsafe = 0;
        std::string body = relocate_block(0x140001000ULL, code, (int)sizeof(code), reloc, unsafe);
        check(unsafe == 1 && body.find("inside the patched region") != std::string::npos,
              "relocate_block: branch into the patched region is called out");
        std::vector<uint8_t> bytes;
        hx::AsmResult res;
        check(!hx::asm_block(body, 0x140100000ULL, bytes, res),
              "branch into overwritten code cannot silently enable");
    }
    {
        const uint8_t code[] = { 0xEB, 0x06, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90 };  // jmp to addr+8
        int reloc = 0, unsafe = 0;
        relocate_block(0x140001000ULL, code, (int)sizeof(code), reloc, unsafe);
        check(unsafe == 0, "relocate_block: a branch to the return point is not flagged");
    }

    // Failed restoration must retain the undo records and every cave. Use a
    // decommitted trailing page so restoration fails without relying on timing.
    {
        SYSTEM_INFO si{};
        GetSystemInfo(&si);
        size_t page = si.dwPageSize;
        uintptr_t site = (uintptr_t)VirtualAlloc(nullptr, page * 2, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        uintptr_t cave = t.alloc_exec(site, page);
        check(site && cave, "restore-failure test allocates its scratch pages");
        if (site && cave) {
            hx::ActiveScript act;
            act.pid = t.pid();
            act.sessionID = t.pin_session().identity();
            act.allocs = { {cave, page, page} };
            act.restore.push_back({ site, std::vector<uint8_t>(page + 5, 0x90) });
            const uint8_t detour[] = { 0xE9, 0, 0, 0, 0 };
            t.write(site, detour, sizeof(detour));
            check(VirtualFree((void*)(site + page), page, MEM_DECOMMIT) != FALSE,
                  "restore-failure test decommits a trailing page");
            std::string error;
            check(!hx::asm_disable(t, act, &error) && !error.empty() && !act.restore.empty(),
                  "failed Disable retains restoration state and reports the failure");
            MEMORY_BASIC_INFORMATION mbi{};
            VirtualQuery((void*)cave, &mbi, sizeof(mbi));
            check(act.allocs.size() == 1 && mbi.State == MEM_COMMIT,
                  "failed Disable never frees a potentially reachable cave");
            bool recommitted = VirtualAlloc((void*)(site + page), page, MEM_COMMIT, PAGE_EXECUTE_READWRITE) != nullptr;
            check(recommitted && !hx::asm_disable(t, act, &error) &&
                  error.find("uncertified") != std::string::npos &&
                  !act.restore.empty() && !act.allocs.empty(),
                  "uncertified Disable remains refused after the page is restored and retains ownership");
            act.restore.clear();
            if (!act.allocs.empty()) hx::asm_disable(t, act);
        } else if (cave) t.free_exec(cave);
        if (site) VirtualFree((void*)site, 0, MEM_RELEASE);
    }

    // ── pointer map (.ptrmap) round trip ──
    // The cross-session workflow depends on this: scan -> save -> restart the
    // game -> load -> revalidate. A negative hop is included because writing it
    // as hex and reading it back is easy to get wrong.
    {
        App tmp;
        hx::PtrChain c1;
        c1.module = L"re3.exe";
        c1.module_offset = 0x1FC2204;
        c1.offsets = { 0x18, -0x40, 0x14 };
        hx::PtrChain c2;
        c2.module = L"some.dll";
        c2.module_offset = 0xABCD;
        c2.offsets = { 0x8 };
        tmp.ptrChains = { c1, c2 };
        tmp.ptrScanTarget = 0x7FF712345678ULL;

        std::string path = w2u(exe_dir()) + "hexforge-selftest.ptrmap";
        bool saved = save_ptrmap(tmp, path);
        check(saved, "ptrmap saves");

        App back;
        bool loaded = saved && load_ptrmap(back, path);
        check(loaded && back.ptrChains.size() == 2, "ptrmap loads every chain");
        if (loaded && back.ptrChains.size() == 2) {
            check(back.ptrChains[0].module == L"re3.exe" &&
                      back.ptrChains[0].module_offset == 0x1FC2204 &&
                      back.ptrChains[0].offsets == std::vector<int64_t>({0x18, -0x40, 0x14}),
                  "ptrmap round-trips module, offset and a negative hop");
            check(back.ptrScanTarget == 0x7FF712345678ULL, "ptrmap round-trips the target address");
        }
        DeleteFileA(path.c_str());
    }

    // ── SIMD scanner equivalence ──
    // The AVX2 fast path must never change a scan outcome. Prove it against the
    // scalar reference on every build rather than trusting the intrinsics.
    {
        std::string detail;
        bool agree = hx::scan_paths_agree(detail);
        check(agree, "SIMD scan path matches the scalar path exactly" +
                         (detail.empty() ? std::string() : "  [" + detail + "]"));
    }

    // Scanner launch validation must precede worker joins and UI publication.
    {
        auto fixture = std::make_unique<App>();
        App& ui = *fixture;
        ui.target.first_scan_unknown(hx::ScanType::I64, false); // detached: metadata only, no process scan
        ui.scanType = 4;
        ui.scanCompare = 3;
        copy_ui_text(ui.scanValue, "19");
        ui.scanStatus = "kept scan status";
        ui.scanPage = 7;
        ui.scanCancel = true;
        ui.scanProgress = 0.375f;
        ui.hasScanned = true;
        ui.scanThread = std::thread([] {});
        const auto worker = ui.scanThread.get_id();
        auto unchanged_scan = [&] {
            return !ui.scanning.load() && ui.scanThread.joinable() && ui.scanThread.get_id() == worker &&
                   ui.scanType == 4 && ui.scanCompare == 3 && std::string(ui.scanValue) == "19" &&
                   ui.scanStatus == "kept scan status" && ui.scanPage == 7 && ui.scanCancel.load() &&
                   ui.scanProgress.load() == 0.375f && ui.hasScanned &&
                   ui.target.scan_type() == hx::ScanType::I64 && ui.target.result_count() == 0;
        };
        for (const char* input : {"", "12junk", "1.5", "9007199254740993.0", "9223372036854775808",
                                  "-9223372036854775809", "0x8000000000000000"}) {
            bool started = start_first_scan(ui, false, 3, input);
            if (started && ui.scanThread.joinable()) ui.scanThread.join();
            check(!started && unchanged_scan(),
                  "Scanner invalid First Scan input leaves type, text, worker, page and cancel state unchanged");
            started = start_next_scan(ui, 0, input);
            if (started && ui.scanThread.joinable()) ui.scanThread.join();
            check(!started && unchanged_scan(),
                  "Scanner invalid Exact Next Scan uses recorded int64 type, not the changed float selector");
        }
        const std::string oversized = std::string(80, '0') + "1";
        bool first = start_first_scan(ui, false, 3, oversized.c_str());
        if (first && ui.scanThread.joinable()) ui.scanThread.join();
        bool next = start_next_scan(ui, 0, oversized.c_str());
        if (next && ui.scanThread.joinable()) ui.scanThread.join();
        check(!first && !next && unchanged_scan(), "Scanner refuses oversized input before any UI field truncation or worker reset");
        SYSTEM_INFO native{};
        GetSystemInfo(&native);
        const size_t page = native.dwPageSize;
        auto release = [](void* memory) noexcept { VirtualFree(memory, 0, MEM_RELEASE); };
        std::unique_ptr<void, decltype(release)> guarded(
            page >= sizeof(ui.scanValue) ? VirtualAlloc(nullptr, page * 2, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) : nullptr,
            release);
        check(guarded != nullptr, "Scanner unterminated-input fixture owns two native pages");
        if (guarded) {
            DWORD old = 0;
            bool protectedTail = VirtualProtect((uint8_t*)guarded.get() + page, page, PAGE_NOACCESS, &old) != FALSE;
            check(protectedTail, "Scanner input boundary is followed by an inaccessible native page");
            if (protectedTail) {
                char* token = (char*)guarded.get() + page - sizeof(ui.scanValue);
                memset(token, '7', sizeof(ui.scanValue));
                check(!start_first_scan(ui, false, 3, token) && !start_next_scan(ui, 0, token) && unchanged_scan(),
                      "Scanner unterminated First/Next input is bounded before parsing, joining or state mutation");
            }
        }
        check(!start_first_scan(ui, true, 99) && !start_next_scan(ui, 99) && unchanged_scan(),
              "Scanner invalid type/comparison indices are refused before publishing launch state");
        if (ui.scanThread.joinable()) ui.scanThread.join();
        for (int compare : {1, 2, 3, 4}) {
            bool started = start_next_scan(ui, compare, "ignored malformed value");
            if (ui.scanThread.joinable()) ui.scanThread.join();
            check(started && !ui.scanning.load() && ui.scanCompare == compare && std::string(ui.scanValue) == "19",
                  "Scanner Changed/Unchanged/Increased/Decreased do not parse the unused exact-value field");
        }
        bool started = start_first_scan(ui, true, 3, "ignored malformed value");
        if (ui.scanThread.joinable()) ui.scanThread.join();
        check(started && !ui.scanning.load() && ui.scanType == 3 && std::string(ui.scanValue) == "19" && ui.hasScanned,
              "Scanner Unknown First Scan does not require or publish an exact-value token");
    }

    // ── struct dissector ──
    // Analyze must recognise the two field kinds that matter most (a real
    // pointer and a float), and a saved layout must come back intact.
    {
        static struct SynthObj { void* p; float f; int32_t i; } obj;
        obj.p = &obj;
        obj.f = 1.5f;
        obj.i = 42;

        App tmp;
        std::string e;
        if (tmp.target.attach(GetCurrentProcessId(), e)) {
            tmp.modules = tmp.target.modules();
            tmp.structRows = 2;
            struct_analyze(tmp, (uintptr_t)&obj);

            bool okPtr = !tmp.structFields.empty() && valid_field_type(tmp.structFields[0].type) && tmp.structFields[0].offset == 0 &&
                         strcmp(kFieldTypes[tmp.structFields[0].type].name, "pointer") == 0;
            check(okPtr, "struct analyze: a real pointer is typed as pointer");

            bool okFloat = false, okInt = false;
            for (const auto& f : tmp.structFields) {
                if (!valid_field_type(f.type)) continue;
                if (f.offset == 8) okFloat = strcmp(kFieldTypes[f.type].name, "float") == 0;
                if (f.offset == 12) okInt = strcmp(kFieldTypes[f.type].name, "int32") == 0;
            }
            check(okFloat, "struct analyze: a float is typed as float");
            check(okInt, "struct analyze: a small integer stays int32");

            // live value read-back through the field formatter
            size_t fi = tmp.structFields.size();
            for (size_t k = 0; k < tmp.structFields.size(); ++k)
                if (tmp.structFields[k].offset == 8) fi = k;
            std::string shown = fi < tmp.structFields.size()
                ? struct_field_text(tmp, (uintptr_t)&obj, 8, tmp.structFields[fi].type) : "??";
            check(shown.rfind("1.5", 0) == 0, "struct field formatter reads the live float");

            // write-back
            struct_write_field(tmp, (uintptr_t)&obj, 12, field_type_by_name("int32"), "777");
            check(obj.i == 777, "struct field write pokes the target value");
        } else {
            check(false, "struct test: attach to self");
        }

        // layout save/load round trip
        App lay;
        StructField a{};
        a.offset = 0x14;
        a.type = field_type_by_name("float");
        snprintf(a.name, sizeof(a.name), "health");
        StructField b{};
        b.offset = 0x20;
        b.type = field_type_by_name("pointer");
        snprintf(b.name, sizeof(b.name), "owner");
        lay.structFields = { a, b };
        lay.structClass = "Player";

        std::string path = w2u(exe_dir()) + "hexforge-selftest.hxs";
        bool saved = save_struct_layout(lay, path);
        check(saved, "struct layout saves");
        App back2;
        bool loaded = saved && load_struct_layout(back2, path);
        check(loaded && back2.structFields.size() == 2, "struct layout loads every field");
        if (loaded && back2.structFields.size() == 2) {
            check(back2.structFields[0].offset == 0x14 &&
                      valid_field_type(back2.structFields[0].type) &&
                      strcmp(kFieldTypes[back2.structFields[0].type].name, "float") == 0 &&
                      strcmp(back2.structFields[0].name, "health") == 0,
                  "struct layout round-trips offset, type name and field name");
            check(back2.structClass == "Player", "struct layout round-trips the class name");
        }
        DeleteFileA(path.c_str());
    }

    // App-specific input regressions reuse one heap fixture, not another huge App stack frame.
    {
        auto fixture = std::make_unique<App>();
        App& ui = *fixture;
        std::string error;
        bool attached = ui.target.attach(GetCurrentProcessId(), error);
        check(attached, "UI input fixture attaches to self");
        check(process_name_equal("\xC3\x89" "APP.EXE", "\xC3\xA9" "app.exe") &&
              !process_name_equal(std::string("\xC3", 1), "valid.exe"),
              "trainer target comparison preserves Windows Unicode case folding and refuses malformed UTF-8");
        alignas(8) uint8_t storage[96] = {};
        uintptr_t base = (uintptr_t)storage;

        auto same_chains = [](const std::vector<hx::PtrChain>& a, const std::vector<hx::PtrChain>& b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (a[i].module != b[i].module || a[i].module_offset != b[i].module_offset || a[i].offsets != b[i].offsets) return false;
            return true;
        };
        auto same_fields = [](const std::vector<StructField>& a, const std::vector<StructField>& b) {
            if (a.size() != b.size()) return false;
            for (size_t i = 0; i < a.size(); ++i)
                if (a[i].offset != b[i].offset || a[i].type != b[i].type || memcmp(a[i].name, b[i].name, sizeof(a[i].name))) return false;
            return true;
        };

        hx::PtrChain kept;
        kept.module = L"kept.dll";
        kept.module_offset = 0x20;
        kept.offsets = {-0x10};
        ui.ptrChains = {kept};
        ui.ptrResolved = {0x123456};
        ui.ptrScanTarget = 0x34567;
        copy_ui_text(ui.ptrAddr, "00034567");
        ui.ptrStatus = "kept cache status";
        StructField keptField;
        keptField.offset = 4;
        keptField.type = field_type_by_name("int32");
        copy_ui_text(keptField.name, "kept field");
        ui.structFields = {keptField};
        ui.structClass = "KeptClass";
        ui.structStatus = "kept layout status";
        ui.structEdit = 0;
        ui.structEditBase = base;
        ui.structEditAddr = base + 4;
        ui.structEditOffset = 4;
        ui.structEditType = keptField.type;
        ui.structEditPid = ui.target.pid();
        copy_ui_text(ui.structEditBuf, "kept editor text");
        ui.editAddr = base + 16;
        ui.editType = hx::ScanType::I64;
        ui.editPid = ui.target.pid();
        copy_ui_text(ui.editBuf, "kept scalar text");
        auto unchanged_inputs = [&] {
            return same_chains(ui.ptrChains, std::vector<hx::PtrChain>{kept}) &&
                ui.ptrResolved == std::vector<uintptr_t>{0x123456} && ui.ptrScanTarget == 0x34567 &&
                std::string(ui.ptrAddr) == "00034567" && ui.ptrStatus == "kept cache status" &&
                same_fields(ui.structFields, std::vector<StructField>{keptField}) && ui.structClass == "KeptClass" &&
                ui.structStatus == "kept layout status" && ui.structEdit == 0 && ui.structEditBase == base &&
                ui.structEditAddr == base + 4 && ui.structEditOffset == 4 && ui.structEditType == keptField.type &&
                ui.structEditPid == ui.target.pid() && std::string(ui.structEditBuf) == "kept editor text" &&
                ui.editAddr == base + 16 && ui.editType == hx::ScanType::I64 && ui.editPid == ui.target.pid() &&
                std::string(ui.editBuf) == "kept scalar text";
        };

        const std::string mapPrefix = "HEXPTR1\n#TARGET=ABCDEF\nnew.dll|10|8\n";
        std::vector<std::string> badMaps = {
            "", "\n# comment\n", "#TARGET=123\n", "HEXPTR2\nnew.dll|0|0\n",
            mapPrefix + "broken row\n", mapPrefix + "m.dll|GG|0\n", mapPrefix + "m.dll|-1|0\n",
            mapPrefix + "m.dll|10000000000000000|0\n", mapPrefix + "m.dll|0|\n",
            mapPrefix + "m.dll|0|8,,4\n", mapPrefix + "m.dll|0|,4\n", mapPrefix + "m.dll|0|4,\n",
            mapPrefix + "m.dll|0|-40\n", mapPrefix + "m.dll|0|10000000000000000\n",
            mapPrefix + "m.dll|0|8trailing\n", mapPrefix + "m.dll|0|0|extra\n",
            mapPrefix + "|0|0\n", mapPrefix + "a|b.dll|0|0\n",
            mapPrefix + std::string("\xC3", 1) + "|0|0\n",
            mapPrefix + std::string("\xED\xA0\x80", 3) + "|0|0\n",
            mapPrefix + std::string(kMaxPtrModuleBytes + 1, 'm') + "|0|0\n",
            mapPrefix + "#TARGET=123trailing\n", mapPrefix + "#TARGET=10000000000000000\n",
            mapPrefix + "HEXPTR1\n", mapPrefix + std::string(1, '\0') + "hidden suffix\n",
            mapPrefix + "#" + std::string(kMaxMapRowBytes, 'x') + "\n"
        };
        for (size_t i = 0; i < badMaps.size(); ++i) {
            PtrMapText parsed;
            parsed.chains = {kept}; parsed.target = 0x34567; parsed.hasTarget = true;
            error.clear();
            bool refused = !parse_ptrmap_text(badMaps[i], parsed, &error);
            check(refused && !error.empty() && same_chains(parsed.chains, std::vector<hx::PtrChain>{kept}) &&
                  parsed.hasTarget && parsed.target == 0x34567, "ptrmap pure parse refuses malformed input without publishing (" + std::to_string(i) + ")");
            check(!load_ptrmap_text(ui, badMaps[i], &error) && unchanged_inputs(),
                  "ptrmap failed load keeps map/cache/target/layout/edit context (" + std::to_string(i) + ")");
        }
        PtrMapText bits;
        bool bitsOk = parse_ptrmap_text("m.dll|0|8000000000000000,FFFFFFFFFFFFFFFF,7FFFFFFFFFFFFFFF", bits);
        check(bitsOk && bits.chains.size() == 1 && bits.chains[0].offsets == std::vector<int64_t>{INT64_MIN, -1, INT64_MAX},
              "ptrmap decodes signed hop minima/maxima as exact two's-complement bits");
        std::string sixteen = "m.dll|0|0";
        for (int i = 1; i < 16; ++i) sixteen += ",0";
        PtrMapText hops;
        check(parse_ptrmap_text(sixteen, hops) && hops.chains.size() == 1 && hops.chains[0].offsets.size() == 16,
              "ptrmap accepts exactly sixteen nonempty hexadecimal hops");
        check(!parse_ptrmap_text(sixteen + ",0", hops) && hops.chains.size() == 1 && hops.chains[0].offsets.size() == 16,
              "ptrmap rejects a seventeenth hop without replacing the old parse output");
        std::string moduleBoundary = std::string(kMaxPtrModuleBytes - 3, 'm') + "\xE2\x82\xAC";
        PtrMapText module;
        check(parse_ptrmap_text(moduleBoundary + "|0|0", module) && module.chains.size() == 1 &&
              w2u(module.chains[0].module) == moduleBoundary, "ptrmap accepts 4096 complete UTF-8 module bytes without truncation");
        PtrMapText empty;
        check(parse_ptrmap_text("HEXPTR1\r\n", empty) && empty.chains.empty() && !empty.hasTarget,
              "ptrmap header-only is a valid explicit empty map");
        check(parse_ptrmap_text("#" + std::string(kMaxMapRowBytes - 1, 'x') + "\nHEXPTR1", empty),
              "ptrmap accepts the exact 8192-byte physical row without fgets splitting");
        check(kMaxPtrMapText >= (128u << 20) && kMaxPtrMapRows >= 100000,
              "ptrmap budgets support the current 50000-result scan UI");
        {
            std::string rows = "HEXPTR1\n#TARGET=10\n";
            for (size_t i = 0; i < kMaxPtrMapRows; ++i) rows += "m.dll|0|0\n";
            PtrMapText many;
            check(parse_ptrmap_text(rows, many) && many.chains.size() == kMaxPtrMapRows,
                  "ptrmap accepts the full 100000-row budget with header and target metadata");
            check(!parse_ptrmap_text(rows + "m.dll|0|0\n", many) && many.chains.size() == kMaxPtrMapRows,
                  "ptrmap rejects row budget plus one transactionally");
        }
        std::string savedText = "unchanged serialization";
        hx::PtrChain invalidChain = kept;
        invalidChain.offsets.clear();
        check(!serialize_ptrmap_text({invalidChain}, 0, savedText, &error) && savedText == "unchanged serialization",
              "ptrmap serialization refuses empty hops before saving");
        invalidChain = kept; invalidChain.module.assign(1, (wchar_t)0xD800);
        check(!serialize_ptrmap_text({invalidChain}, 0, savedText, &error) && savedText == "unchanged serialization",
              "ptrmap serialization refuses incomplete UTF-16 rather than replacing module bytes");
        check(serialize_ptrmap_text(bits.chains, 0x10, savedText, &error) &&
              savedText.find("8000000000000000,FFFFFFFFFFFFFFFF,7FFFFFFFFFFFFFFF") != std::string::npos,
              "ptrmap serialization preserves two's-complement minima and negative hops");

        const std::string layoutPrefix = "HEXSTRUCT1\n#CLASS=NewClass\n8|float|new field\n";
        std::vector<std::string> badLayouts = {
            "", "\n# comment\n", "#CLASS=MetadataOnly\n", "HEXSTRUCT2\n0|int32|x\n",
            layoutPrefix + "broken row\n", layoutPrefix + "GG|int32|x\n", layoutPrefix + "-1|int32|x\n",
            layoutPrefix + "80000000|int32|x\n", layoutPrefix + "10000000000000000|int32|x\n",
            layoutPrefix + "|int32|x\n", layoutPrefix + "0||x\n", layoutPrefix + "0|integer32|x\n",
            layoutPrefix + "0|2|x\n", layoutPrefix + "0|float|" + std::string(48, 'n') + "\n",
            layoutPrefix + "#CLASS=" + std::string(kMaxStructClassBytes + 1, 'c') + "\n",
            layoutPrefix + "HEXSTRUCT1\n", layoutPrefix + std::string(1, '\0') + "hidden suffix\n"
        };
        for (size_t i = 0; i < badLayouts.size(); ++i) {
            StructLayoutText parsed;
            parsed.fields = {keptField}; parsed.className = "KeptClass";
            error.clear();
            check(!parse_struct_layout_text(badLayouts[i], parsed, &error) && !error.empty() &&
                  same_fields(parsed.fields, std::vector<StructField>{keptField}) && parsed.className == "KeptClass",
                  "hxs pure parse refuses malformed input without publishing (" + std::to_string(i) + ")");
            check(!load_struct_layout_text(ui, badLayouts[i], &error) && unchanged_inputs(),
                  "hxs failed load keeps layout/class/cache/target/edit context (" + std::to_string(i) + ")");
        }
        StructLayoutText legacy;
        check(parse_struct_layout_text("20|FlOaT| name|with|bars \n20|int32|\n0|uint8", legacy) && legacy.fields.size() == 3 &&
              legacy.fields[0].type == field_type_by_name("float") && std::string(legacy.fields[0].name) == " name|with|bars " &&
              legacy.fields[0].offset == 0x20 && legacy.fields[1].offset == 0x20 && legacy.fields[2].offset == 0 &&
              !legacy.fields[1].name[0], "hxs legacy rows preserve case-insensitive named types, name remainder, order and overlap");
        StructLayoutText nameBoundary;
        check(parse_struct_layout_text("7FFFFFFF|int32|" + std::string(47, 'n'), nameBoundary) && nameBoundary.fields.size() == 1 &&
              nameBoundary.fields[0].offset == INT_MAX && std::string(nameBoundary.fields[0].name).size() == 47,
              "hxs accepts exact INT_MAX offsets and 47-byte field names");
        StructLayoutText classBoundary;
        check(parse_struct_layout_text("HEXSTRUCT1\n#CLASS=" + std::string(kMaxStructClassBytes, 'c'), classBoundary) &&
              classBoundary.className.size() == kMaxStructClassBytes, "hxs accepts the exact 4096-byte class boundary");
        check(parse_struct_layout_text("HEXSTRUCT1\r\n", legacy) && legacy.fields.empty() && legacy.className.empty(),
              "hxs header-only is a valid explicit empty layout");
        {
            std::string rows = "HEXSTRUCT1\n#CLASS=Budget\n";
            for (size_t i = 0; i < kMaxStructFields; ++i) rows += "0|int32|\n";
            StructLayoutText many;
            check(parse_struct_layout_text(rows, many) && many.fields.size() == kMaxStructFields,
                  "hxs accepts the exact 16384-field budget");
            check(!parse_struct_layout_text(rows + "0|int32|\n", many) && many.fields.size() == kMaxStructFields,
                  "hxs rejects field budget plus one transactionally");
            check(!parse_struct_layout_text(std::string(kMaxStructText + 1, 'x'), many) && many.fields.size() == kMaxStructFields,
                  "hxs rejects text budget plus one before interpreting any prefix");
        }
        savedText = "unchanged serialization";
        StructField invalidField = keptField;
        invalidField.type = kFieldTypeCount;
        check(!serialize_struct_layout_text({invalidField}, "Class", savedText, &error) && savedText == "unchanged serialization",
              "hxs serialization guards invalid type indices before lookup");
        invalidField = keptField; invalidField.offset = -1;
        check(!serialize_struct_layout_text({invalidField}, "Class", savedText, &error) && savedText == "unchanged serialization",
              "hxs serialization rejects negative offsets");
        invalidField = keptField; memset(invalidField.name, 'n', sizeof(invalidField.name));
        check(!serialize_struct_layout_text({invalidField}, "Class", savedText, &error) && savedText == "unchanged serialization",
              "hxs serialization rejects unterminated names without reading beyond the destination");
        check(load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|counter") && ui.structEdit == -1 && !ui.structEditBuf[0],
              "successful hxs load cancels a previous value edit and clears its buffer");
        check(load_ptrmap_text(ui, "new.dll|0|0") && ui.ptrChains.size() == 1 && ui.ptrResolved.size() == 1 &&
              ui.ptrResolved[0] == 0 && ui.ptrScanTarget == 0x34567 && std::string(ui.ptrAddr) == "00034567",
              "successful legacy ptrmap load stages a fresh cache but preserves an absent target and its edit text");
        check(load_ptrmap_text(ui, "HEXPTR1\n#TARGET=10\n#TARGET=20\n") && ui.ptrChains.empty() && ui.ptrResolved.empty() &&
              ui.ptrScanTarget == 0x20 && std::string(ui.ptrAddr) == "20", "ptrmap explicit empty loads stage optional metadata with legacy last-wins semantics");
        PtrMapText commaModule;
        std::string commaText;
        check(parse_ptrmap_text("mod,one.dll|0|0", commaModule, &error) && commaModule.chains.size() == 1 &&
              commaModule.chains[0].module == L"mod,one.dll", "ptrmap module names may contain commas outside the hop field");
        PtrMapText commaRoundtrip;
        check(serialize_ptrmap_text(commaModule.chains, 0, commaText, &error) &&
              parse_ptrmap_text(commaText, commaRoundtrip, &error) && commaRoundtrip.chains.size() == 1 &&
              commaRoundtrip.chains[0].module == L"mod,one.dll", "ptrmap comma-containing modules serialize without a format regression");

        std::string editorBoundary(65535, 'x'), editorName(63, 'n');
        check(import_aa_editor(ui, editorBoundary, editorName, &error) && std::string(ui.aaCode) == editorBoundary &&
              std::string(ui.aaName) == editorName, "AA editor imports the exact 65535-byte source and 63-byte name boundaries");
        auto editor_unchanged = [&] { return std::string(ui.aaCode) == editorBoundary && std::string(ui.aaName) == editorName; };
        check(!import_aa_editor(ui, editorBoundary + 'x', "new name", &error) && editor_unchanged(),
              "AA editor refuses 65536 source bytes without truncating or changing the old name");
        check(!import_aa_editor(ui, std::string("prefix\0suffix", 13), "new name", &error) && editor_unchanged(),
              "AA editor refuses an embedded NUL and preserves both old destinations");
        check(!import_aa_editor(ui, "new source", std::string(64, 'n'), &error) && editor_unchanged(),
              "AA editor refuses a 64-byte name before publishing the source");
        check(!import_aa_editor(ui, "new source", std::string("ok\0hidden", 9), &error) && editor_unchanged(),
              "AA editor refuses a NUL-containing name before publishing the source");
        check(import_aa_editor(ui, std::string_view(ui.aaCode), std::string_view(ui.aaName), &error) && editor_unchanged(),
              "AA editor safely stages imports that alias its current source and name");
        hx::Cheat script;
        script.kind = 2;
        script.script = "owned original source";
        script.rtApplied = true;
        script.rtAddr = 0x10000;
        script.rtScript.name = "owned script";
        script.rtScript.restore = {{0x10000, {0x90}}};
        script.rtScript.allocs = {{0x20000, 256, 4096}};
        check(!replace_cheat_source(script, "replacement source", &error) && !error.empty() && script.rtApplied &&
              script.script == "owned original source" && script.rtAddr == 0x10000 && script.rtScript.name == "owned script" &&
               script.rtScript.restore.size() == 1 && script.rtScript.restore[0].first == 0x10000 &&
              script.rtScript.allocs.size() == 1 && script.rtScript.allocs[0].addr == 0x20000,
              "active script source replacement refuses without losing source or runtime ownership");
        script.rtApplied = false;
        script.rtRecoveryPending = true;
        check(!replace_cheat_source(script, "replacement source", &error) && script.rtRecoveryPending &&
              script.rtScript.restore.size() == 1 && script.rtScript.allocs.size() == 1,
              "recovery-pending script source cannot be replaced merely because rtApplied is false");
        script.rtRecoveryPending = false;
        check(!replace_cheat_source(script, "replacement source", &error) && hx::code_cheat_owns_memory(script),
              "source replacement cannot hide owned originals or allocations by clearing UI flags");
        script.rtScript = hx::ActiveScript{}; // synthetic fixture records never referenced target memory
        std::string sharedBoundary(hx::kMaxAsmSource, 's');
        check(replace_cheat_source(script, sharedBoundary, &error) && script.script == sharedBoundary && hx::kMaxAsmSource == (1u << 20),
              "inactive script replacement preserves the shared 1 MiB limit, not the editor's smaller limit");
        check(!import_aa_editor(ui, script.script, "large shared script", &error) && editor_unchanged() && script.script == sharedBoundary,
              "opening an oversized shared script refuses without truncating its source or the existing editor");
        check(!replace_cheat_source(script, sharedBoundary + 'x', &error) && script.script == sharedBoundary,
              "replacement source over the shared script budget remains unchanged");
        check(!replace_cheat_source(script, std::string("safe\0hidden", 11), &error) && script.script == sharedBoundary,
              "NUL-containing replacement source cannot discard an inactive cheat's full source");

        auto expect_value = [&](const char* name, std::string_view text, const void* expected, size_t size) {
            int type = field_type_by_name(name);
            bool sizeOk = valid_field_type(type) && (size_t)kFieldTypes[type].size == size && size <= 32;
            uint8_t parsed[32];
            memset(parsed, 0xA5, sizeof(parsed));
            bool prepared = parse_struct_value(type, text, parsed, &error);
            check(sizeOk && prepared && memcmp(parsed, expected, size) == 0 &&
                  std::all_of(parsed + size, parsed + sizeof(parsed), [](uint8_t b) { return b == 0; }),
                  std::string("Struct exact prepared bytes: ") + name + " = " + std::string(text));
            if (attached && sizeOk && prepared) {
                memset(storage, 0xA5, sizeof(storage));
                uint8_t after[96] = {};
                check(struct_write_field(ui, base, 16, type, text, &error) && ui.target.read(base, after, sizeof(after)) &&
                      memcmp(after + 16, expected, size) == 0 &&
                      std::all_of(after, after + 16, [](uint8_t b) { return b == 0xA5; }) &&
                      std::all_of(after + 16 + size, after + sizeof(after), [](uint8_t b) { return b == 0xA5; }),
                      std::string("Struct writes the full exact extent, with intact guard bytes: ") + name);
            }
        };
        int8_t i8 = INT8_MIN; int16_t i16 = INT16_MIN; int32_t i32 = INT32_MIN; int64_t i64 = INT64_MIN;
        expect_value("int8", "-128", &i8, sizeof(i8));
        expect_value("int16", "-32768", &i16, sizeof(i16));
        expect_value("int32", "-2147483648", &i32, sizeof(i32));
        expect_value("int64", "-9223372036854775808", &i64, sizeof(i64));
        i64 = INT64_MAX - 1;
        expect_value("int64", "9223372036854775806", &i64, sizeof(i64));
        uint8_t u8 = UINT8_MAX; uint16_t u16 = UINT16_MAX; uint32_t u32 = UINT32_MAX;
        expect_value("uint8", "255", &u8, sizeof(u8));
        expect_value("uint16", "65535", &u16, sizeof(u16));
        expect_value("uint32", "4294967295", &u32, sizeof(u32));
        expect_value("uint32", "0xFFFFFFFF", &u32, sizeof(u32));
        u16 = 16;
        expect_value("uint16", "00016", &u16, sizeof(u16));
        float f = 1.25f; double d = -2.5;
        expect_value("float", "1.25", &f, sizeof(f));
        expect_value("double", "-2.5", &d, sizeof(d));
        uint8_t boolean = 1;
        expect_value("bool", "TrUe", &boolean, sizeof(boolean));
        expect_value("bool", "1", &boolean, sizeof(boolean));
        boolean = 0;
        expect_value("bool", "FALSE", &boolean, sizeof(boolean));
        expect_value("bool", "0", &boolean, sizeof(boolean));
        uint64_t pointer = 0x10;
        expect_value("pointer", "0000000000000010", &pointer, sizeof(pointer));
        expect_value("pointer", "0x10", &pointer, sizeof(pointer));
        uint64_t hex = UINT64_MAX;
        expect_value("hex64", "FFFFFFFFFFFFFFFF", &hex, sizeof(hex));
        float vector[3] = {1.25f, -2.5f, 3.75f};
        expect_value("vec3", "1.25, -2.5, 3.75", vector, sizeof(vector));
        uint8_t stringBytes[32] = {};
        memcpy(stringBytes, "hello", 5);
        expect_value("string", "hello", stringBytes, sizeof(stringBytes));
        memset(stringBytes, 's', 31); stringBytes[31] = 0;
        expect_value("string", std::string(31, 's'), stringBytes, sizeof(stringBytes));
        memset(stringBytes, 0, sizeof(stringBytes));
        expect_value("string", "", stringBytes, sizeof(stringBytes));
        std::string spacedPayload = " \thello\t ";
        memcpy(stringBytes, spacedPayload.data(), spacedPayload.size());
        expect_value("string", spacedPayload, stringBytes, sizeof(stringBytes));

        struct BadValue { const char* name; std::string text; };
        const std::vector<BadValue> badValues = {
            {"int8", "128"}, {"int8", "-129"}, {"int16", "32768"}, {"int32", "2147483648"},
            {"int64", "9223372036854775808"}, {"int32", "12trailing"}, {"int64", std::string("1\0junk", 6)},
            {"uint8", "256"}, {"uint16", "65536"}, {"uint32", "4294967296"}, {"uint32", "-1"}, {"uint16", "FF"},
            {"bool", "2"}, {"bool", "-1"}, {"bool", "01"}, {"bool", "truejunk"}, {"bool", "yes"},
            {"pointer", "-1"}, {"pointer", "10000000000000000"}, {"pointer", "10 -> module.dll"}, {"hex64", "GG"},
            {"float", "nan"}, {"double", "inf"}, {"float", "1e999"}, {"float", "0x-1"},
            {"vec3", "1,2"}, {"vec3", "1,2,3,4"}, {"vec3", "1,2,3 trailing"}, {"vec3", "1,,3"},
            {"vec3", "1,2,nan"}, {"vec3", "1,2,inf"}, {"vec3", "1,2,1e50"}, {"vec3", "1 2 3"},
            {"string", std::string(32, 's')}, {"string", std::string("ab\0cd", 5)}
        };
        for (size_t i = 0; i < badValues.size(); ++i) {
            int type = field_type_by_name(badValues[i].name);
            uint8_t parsed[32]; memset(parsed, 0x6B, sizeof(parsed));
            error.clear();
            check(!parse_struct_value(type, badValues[i].text, parsed, &error) && !error.empty() &&
                  std::all_of(parsed, parsed + sizeof(parsed), [](uint8_t b) { return b == 0x6B; }),
                  "Struct invalid input leaves all prepared bytes unchanged (" + std::to_string(i) + ")");
            if (attached) {
                memset(storage, 0xA5, sizeof(storage));
                uint8_t after[96] = {};
                check(!struct_write_field(ui, base, 16, type, badValues[i].text, &error) &&
                      ui.target.read(base, after, sizeof(after)) &&
                      std::all_of(after, after + sizeof(after), [](uint8_t b) { return b == 0xA5; }),
                      "Struct invalid write leaves target bytes unchanged (" + std::to_string(i) + ")");
            }
        }
        uint8_t guarded[32]; memset(guarded, 0x6B, sizeof(guarded));
        check(!parse_struct_value(-1, "1", guarded) && !parse_struct_value(kFieldTypeCount, "1", guarded) &&
              std::all_of(guarded, guarded + sizeof(guarded), [](uint8_t b) { return b == 0x6B; }),
              "Struct value preparation guards both invalid type index bounds");
        uintptr_t span = 0x55;
        int intType = field_type_by_name("int32");
        check(!struct_field_span(base, -1, intType, span) && !struct_field_span(base, 0, -1, span) &&
              !struct_field_span(base, 0, kFieldTypeCount, span) && !struct_field_span(UINTPTR_MAX - 3, 0, intType, span) &&
              !struct_field_span(UINTPTR_MAX - 8, 16, intType, span) && span == 0x55,
              "Struct spans reject negative offsets, invalid types, extent overflow and address addition overflow");
        check(struct_field_span(UINTPTR_MAX - 4, 0, intType, span) && span == UINTPTR_MAX - 4,
              "Struct checked spans accept the exact one-past-end boundary");
        check(!read_struct_field(ui, base, -1, intType, guarded) &&
              !read_struct_field(ui, UINTPTR_MAX - 3, 0, intType, guarded) &&
              std::all_of(guarded, guarded + sizeof(guarded), [](uint8_t b) { return b == 0x6B; }),
              "Struct refused read spans leave the caller's buffer unchanged");
        check(!struct_write_field(ui, base, -1, intType, "1") &&
              !struct_write_field(ui, UINTPTR_MAX - 3, 0, intType, "1") &&
              !struct_write_field(ui, base, 0, kFieldTypeCount, "1"), "Struct invalid write spans and type indices are refused before IO");

        if (attached) {
            size_t successes = 0, failures = 0;
            memset(storage, 0xA5, sizeof(storage));
            std::vector<uintptr_t> addresses = {base + 16, 0, UINTPTR_MAX - 3};
            check(write_scalar_batch(ui.target, addresses, hx::ScanType::I64, "9223372036854775806", successes, failures, &error) &&
                  successes == 1 && failures == 2 && unpack_value<int64_t>(storage + 16) == INT64_MAX - 1,
                  "scalar bulk writes preserve exact text and report actual partial successes/failures");
            std::string before((const char*)storage, sizeof(storage));
            check(!write_scalar_batch(ui.target, addresses, hx::ScanType::I64, "12 trailing", successes, failures, &error) &&
                  !successes && !failures && memcmp(storage, before.data(), sizeof(storage)) == 0,
                  "scalar bulk parse failure occurs before any target write");
            open_scalar_edit(ui, base + 16, hx::ScanType::I64);
            ui.scanType = 4;
            check(ui.editType == hx::ScanType::I64 && ui.editAddr == base + 16 && std::string(ui.editBuf) == "9223372036854775806",
                  "scalar popup captures its original type/address and exact int64 text independently of scanType changes");
            copy_ui_text(ui.editBuf, "invalid");
            check(!write_scalar_edit(ui) && ui.wantEditPopup && std::string(ui.editBuf) == "invalid" &&
                  unpack_value<int64_t>(storage + 16) == INT64_MAX - 1, "scalar popup failed write preserves bytes and keeps the edit pending");
            copy_ui_text(ui.editBuf, "9223372036854775805");
            check(write_scalar_edit(ui) && !ui.editAddr && !ui.editBuf[0] && !ui.wantEditPopup &&
                  unpack_value<int64_t>(storage + 16) == INT64_MAX - 2, "scalar popup writes with the captured type, never a double intermediary");
            open_scalar_edit(ui, base + 16, hx::ScanType::I64);
            ui.editPid ^= 1;
            check(!write_scalar_edit(ui) && !ui.editAddr && !ui.editBuf[0] &&
                  unpack_value<int64_t>(storage + 16) == INT64_MAX - 2, "scalar popup stale target PID cannot write through a newly attached target");
        }

        if (attached) {
            auto editable_roundtrip = [&](const char* name, const void* value, size_t size) {
                int type = field_type_by_name(name);
                if (!valid_field_type(type) || size > 32) { check(false, "invalid editable round-trip fixture"); return; }
                memcpy(storage + 16, value, size);
                std::string text = struct_field_text(ui, base, 16, type, true);
                uint8_t parsed[32] = {};
                check(parse_struct_value(type, text, parsed, &error) && memcmp(parsed, value, size) == 0,
                      std::string("Struct raw editor text round-trips meaningful bits: ") + name);
            };
            uint32_t floatBits = 0x3F9E0652;
            uint64_t doubleBits = 0x3FF3C0CA428C59FBULL;
            uint32_t vectorBits[3] = {0x3F9E0652, 0xBF9E0652, 0x00800001};
            editable_roundtrip("float", &floatBits, sizeof(floatBits));
            editable_roundtrip("double", &doubleBits, sizeof(doubleBits));
            editable_roundtrip("vec3", vectorBits, sizeof(vectorBits));
            pointer = 0x10;
            memcpy(storage + 16, &pointer, sizeof(pointer));
            ui.modules = {{L"annotation.dll", 0x10, 0x100}};
            int pointerType = field_type_by_name("pointer");
            check(struct_field_text(ui, base, 16, pointerType).find(" -> ") != std::string::npos &&
                  struct_field_text(ui, base, 16, pointerType, true) == "0000000000000010",
                  "Struct pointer display retains annotations but the editable text is raw hexadecimal");
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n10|pointer|pointer") && begin_struct_edit(ui, 0, base) &&
                  std::string(ui.structEditBuf) == "0000000000000010",
                  "Struct pointer edit opening never copies display annotations");
            std::string payload(31, 'p');
            memset(storage + 16, 0, 32); memcpy(storage + 16, payload.data(), payload.size());
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n10|string|text") && begin_struct_edit(ui, 0, base) &&
                  std::string(ui.structEditBuf) == payload, "Struct string editor preserves all 31 payload bytes");

            check(load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|counter\n8|float|rate") && begin_struct_edit(ui, 0, base) &&
                  struct_edit_context_valid(ui, base) && ui.structEditAddr == base + 4 &&
                  ui.structEditType == field_type_by_name("uint32"), "Struct edits capture field address/type/base/target context");
            std::string before((const char*)storage, sizeof(storage));
            copy_ui_text(ui.structEditBuf, "4294967296");
            check(!commit_struct_edit(ui, base) && ui.structEdit == 0 && std::string(ui.structEditBuf) == "4294967296" &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0, "Struct parse failure preserves the open editor and target bytes");
            copy_ui_text(ui.structEditBuf, "4294967295");
            check(commit_struct_edit(ui, base) && ui.structEdit == -1 && !ui.structEditBuf[0] &&
                  unpack_value<uint32_t>(storage + 4) == UINT32_MAX, "successful Struct edit writes exact bytes then cancels and clears the editor");
            check(begin_struct_edit(ui, 0, base), "Struct stale-base fixture opens an edit");
            before.assign((const char*)storage, sizeof(storage));
            check(!commit_struct_edit(ui, base + 8) && ui.structEdit == -1 && !ui.structEditBuf[0] &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0, "Struct base change cancels a captured edit without writing a different address");
            check(begin_struct_edit(ui, 0, base), "Struct stale-target fixture opens an edit");
            ui.structEditPid ^= 1;
            check(!commit_struct_edit(ui, base) && ui.structEdit == -1 && !ui.structEditBuf[0] &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0, "Struct stale target PID cancels a captured edit without writing");
            check(begin_struct_edit(ui, 0, base), "Struct stale-type fixture opens an edit");
            if (!ui.structFields.empty()) ui.structFields[0].type = field_type_by_name("float");
            check(!struct_edit_context_valid(ui, base) && !commit_struct_edit(ui, base) && ui.structEdit == -1 &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0, "Struct type change cannot reinterpret previously entered text");
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|counter") && begin_struct_edit(ui, 0, base),
                  "Struct stale-offset fixture opens an edit");
            if (!ui.structFields.empty()) ui.structFields[0].offset = 8;
            check(!commit_struct_edit(ui, base) && ui.structEdit == -1 && !ui.structEditBuf[0] &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0, "Struct offset changes cannot redirect a previously captured edit");
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|counter") && begin_struct_edit(ui, 0, base) &&
                  load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|replacement") && ui.structEdit == -1 && !ui.structEditBuf[0],
                  "even an identical-address/type layout replacement cancels an old Struct edit");
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n0|int32|first\n4|uint32|second") && begin_struct_edit(ui, 1, base) &&
                  struct_remove_field(ui, 0) && ui.structFields.size() == 1 && ui.structEdit == -1 && !ui.structEditBuf[0],
                  "removing another Struct row cannot leave a shifted stale edit index");
            check(begin_struct_edit(ui, 0, base) && !struct_remove_field(ui, ui.structFields.size()) &&
                  struct_edit_context_valid(ui, base), "out-of-range Struct removal is guarded and leaves a valid edit intact");
            clear_struct_layout(ui);
            check(ui.structFields.empty() && ui.structEdit == -1 && !ui.structEditBuf[0] && !begin_struct_edit(ui, 0, base),
                  "Struct Clear cancels the edit and stale edit indices cannot index an empty layout");
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n0|pointer|owner") && begin_struct_edit(ui, 0, base),
                  "Struct Analyze fixture opens an edit");
            ui.structRows = 1;
            struct_analyze(ui, base);
            check(ui.structEdit == -1 && !ui.structEditBuf[0], "Struct Analyze cancels an old edit before replacing its layout");
            pointer = base + 64;
            memcpy(storage, &pointer, sizeof(pointer)); memset(storage + 64, 0, 8);
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n0|pointer|owner\n4|int32|overlap") && begin_struct_edit(ui, 0, base),
                  "Struct Follow fixture opens an edit on an overlapping interpretation");
            bool followed = follow_struct_field(ui, base, 0);
            if (!followed) struct_remove_field(ui, 1); // Matches the deferred UI action policy.
            check(followed && ui.structEdit == -1 && !ui.structEditBuf[0] && ui.structFields.size() == 2 &&
                  !ui.structBack.empty() && ui.structBack.back() == base && ui.structFields[0].offset == 0,
                  "Struct Follow cancels edits and never applies an old removal index to the replacement layout");
            check(!follow_struct_field(ui, base, ui.structFields.size()), "Struct Follow guards a stale field index");
            SYSTEM_INFO system{};
            GetSystemInfo(&system);
            size_t pageSize = system.dwPageSize;
            uintptr_t cell = (uintptr_t)VirtualAlloc(nullptr, pageSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
            check(cell != 0, "Struct IO-failure fixture allocates a scratch page");
            if (cell) {
                bool opened = load_struct_layout_text(ui, "HEXSTRUCT1\n0|int32|cell") && begin_struct_edit(ui, 0, cell);
                check(opened, "Struct IO-failure fixture opens a captured editor");
                copy_ui_text(ui.structEditBuf, "17");
                bool decommitted = VirtualFree((void*)cell, pageSize, MEM_DECOMMIT) != FALSE;
                check(decommitted, "Struct IO-failure fixture decommits its scratch page");
                if (opened && decommitted) {
                    uint8_t bytes[32]; memset(bytes, 0x6B, sizeof(bytes));
                    check(!read_struct_field(ui, cell, 0, intType, bytes) &&
                          std::all_of(bytes, bytes + sizeof(bytes), [](uint8_t b) { return b == 0x6B; }),
                          "Struct failed complete read never publishes a partial buffer");
                    check(!commit_struct_edit(ui, cell) && ui.structEdit == 0 && std::string(ui.structEditBuf) == "17",
                          "Struct IO write failure reports refusal and leaves the captured editor open for retry");
                    bool recommitted = VirtualAlloc((void*)cell, pageSize, MEM_COMMIT, PAGE_READWRITE) != nullptr;
                    check(recommitted, "Struct IO-failure fixture recommits its scratch page");
                    if (recommitted) {
                        int32_t value = 0;
                        check(commit_struct_edit(ui, cell) && ui.structEdit == -1 && !ui.structEditBuf[0] &&
                              ui.target.read(cell, &value, sizeof(value)) && value == 17,
                              "Struct retained editor can retry the same complete value after an IO failure");
                    }
                }
                cancel_struct_edit(ui);
                check(VirtualFree((void*)cell, 0, MEM_RELEASE) != FALSE, "Struct IO-failure fixture releases its scratch reservation");
            }
        }

        StructField last;
        last.type = intType; last.offset = INT_MAX;
        ui.structFields = {last};
        check(!struct_add_field(ui) && same_fields(ui.structFields, std::vector<StructField>{last}),
              "Struct +field refuses signed offset plus type-size overflow");
        last.offset = INT_MAX - 4; ui.structFields = {last};
        check(struct_add_field(ui) && ui.structFields.size() == 2 && ui.structFields.back().offset == INT_MAX &&
              !struct_add_field(ui) && ui.structFields.size() == 2, "Struct +field checks the exact signed offset boundary on every append");
        last.offset = -1; ui.structFields = {last};
        check(!struct_add_field(ui) && ui.structFields.size() == 1, "Struct +field refuses a negative predecessor offset");
        last.offset = 0; last.type = kFieldTypeCount; ui.structFields = {last};
        check(!struct_add_field(ui) && ui.structFields.size() == 1, "Struct +field checks an invalid predecessor type before indexing");
        for (int i = 0; i < 6; ++i) {
            int mapped = -1;
            check(struct_trainer_type(field_type_by_name(hx::scan_type_name(i)), mapped, &error) && mapped == i,
                  std::string("Struct Trainer mapping is exact for ") + hx::scan_type_name(i));
        }
        for (const char* name : {"uint8", "uint16", "uint32", "bool", "pointer", "hex64", "vec3", "string"}) {
            int mapped = 99;
            error.clear();
            check(!struct_trainer_type(field_type_by_name(name), mapped, &error) && mapped == 99 && !error.empty(),
                  std::string("unsupported Struct Trainer conversion refuses without an int32 fallback: ") + name);
        }
        int mapped = 99;
        check(!struct_trainer_type(-1, mapped, &error) && !struct_trainer_type(kFieldTypeCount, mapped, &error) && mapped == 99,
              "Struct Trainer conversion guards invalid type indices");

        ui.cheats = {hx::Cheat{}};
        if (!ui.cheats.empty()) copy_ui_text(ui.cheats[0].label, "kept cheat");
        copy_ui_text(ui.trainerTitle, "kept title"); copy_ui_text(ui.trainerGithub, "kept github");
        copy_ui_text(ui.trainerDiscord, "kept discord"); copy_ui_text(ui.trainerAuthor, "kept author");
        copy_ui_text(ui.trainerVersion, "kept version"); ui.attachedName = attached ? "loaded.exe" : ""; ui.hotkeysDirty = false;
        hx::TrainerDoc incoming;
        incoming.title = "incoming title"; incoming.github = "incoming github"; incoming.discord = "incoming discord";
        incoming.author = "incoming author"; incoming.version = "2.0"; incoming.target = "loaded.exe";
        hx::Cheat incomingCheat;
        copy_ui_text(incomingCheat.label, "incoming cheat"); incoming.cheats = {incomingCheat};
        auto trainer_unchanged = [&] {
            return ui.cheats.size() == 1 && std::string(ui.cheats[0].label) == "kept cheat" &&
                std::string(ui.trainerTitle) == "kept title" && std::string(ui.trainerGithub) == "kept github" &&
                std::string(ui.trainerDiscord) == "kept discord" && std::string(ui.trainerAuthor) == "kept author" &&
                std::string(ui.trainerVersion) == "kept version" && ui.attachedName == (attached ? "loaded.exe" : "") &&
                ui.trainerTarget.empty() && !ui.hotkeysDirty;
        };
        struct UiMetadata { std::string hx::TrainerDoc::* member; size_t capacity; const char* name; };
        const UiMetadata destinations[] = {
            {&hx::TrainerDoc::title, sizeof(ui.trainerTitle), "title"}, {&hx::TrainerDoc::github, sizeof(ui.trainerGithub), "github"},
            {&hx::TrainerDoc::discord, sizeof(ui.trainerDiscord), "discord"}, {&hx::TrainerDoc::author, sizeof(ui.trainerAuthor), "author"},
            {&hx::TrainerDoc::version, sizeof(ui.trainerVersion), "version"}
        };
        for (const auto& destination : destinations) {
            hx::TrainerDoc oversized = incoming;
            oversized.*(destination.member) = std::string(destination.capacity, 'x');
            std::string text = hx::serialize_trainer(oversized);
            check(!text.empty() && !load_trainer_text(ui, text, &error) && trainer_unchanged(),
                  std::string("trainer UI validates all metadata before publishing a table: oversized ") + destination.name);
        }
        std::string malformedTrainer = hx::serialize_trainer(incoming) + "malformed trailing row\n";
        check(!load_trainer_text(ui, malformedTrainer, &error) && trainer_unchanged(),
              "trainer UI malformed suffix leaves cheats, metadata, target and hotkey state unchanged");
        for (const auto& destination : destinations) incoming.*(destination.member) = std::string(destination.capacity - 1, 'x');
        std::string incomingText = hx::serialize_trainer(incoming);
        check(!incomingText.empty() && load_trainer_text(ui, incomingText, &error) && ui.cheats.size() == 1 &&
              std::string(ui.cheats[0].label) == "incoming cheat" && std::string(ui.trainerTitle).size() == 63 &&
              std::string(ui.trainerGithub).size() == 159 && std::string(ui.trainerDiscord).size() == 159 &&
              std::string(ui.trainerAuthor).size() == 63 && std::string(ui.trainerVersion).size() == 23 &&
              ui.trainerTarget == "loaded.exe" && ui.attachedName == (attached ? "loaded.exe" : "") && ui.hotkeysDirty,
              "trainer UI publishes exact destination-size boundaries without truncating metadata");
        if (attached) {
            hx::TrainerDoc wrongTarget = incoming;
            wrongTarget.target = "other.exe";
            if (!wrongTarget.cheats.empty()) {
                wrongTarget.cheats[0].addr = base + 4;
                wrongTarget.cheats[0].freeze = true;
                copy_ui_text(wrongTarget.cheats[0].value, "777");
            }
            std::string before((const char*)storage, sizeof(storage));
            check(!load_trainer_text(ui, hx::serialize_trainer(wrongTarget), &error) && ui.cheats.size() == 1 &&
                  !ui.cheats[0].freeze && ui.attachedName == "loaded.exe" && memcmp(storage, before.data(), sizeof(storage)) == 0 &&
                  error.find("does not match") != std::string::npos, "trainer UI refuses an explicitly mismatched target before publishing persisted freezes");
            hx::TrainerDoc matchingCase = incoming;
            matchingCase.target = "LOADED.EXE";
            check(load_trainer_text(ui, hx::serialize_trainer(matchingCase), &error) && ui.attachedName == "loaded.exe",
                  "trainer target checks remain case-insensitive without retargeting an attached process");
        }
        if (!ui.cheats.empty()) {
            ui.cheats[0].kind = 2; ui.cheats[0].script = "armed source"; ui.cheats[0].rtApplied = true;
            ui.cheats[0].rtScript.restore = {{0x10000, {0x90}}};
        }
        check(!load_trainer_text(ui, incomingText, &error) && ui.cheats.size() == 1 && ui.cheats[0].rtApplied &&
              ui.cheats[0].script == "armed source" && ui.cheats[0].rtScript.restore.size() == 1 &&
              error.find("disable active") != std::string::npos, "trainer UI refuses active table replacement and preserves runtime ownership");

        std::wstring savePath = exe_dir() + L"hexforge-selftest-ui-save.hexforge";
        const std::string sentinel = "existing destination bytes\n";
        bool seeded = hx::save_file(savePath, sentinel, &error);
        check(seeded, "UI save-refusal fixture creates an existing destination");
        if (seeded) {
            copy_ui_text(ui.trainerFile, "hexforge-selftest-ui-save.hexforge");
            ui.cheats = {hx::Cheat{}};
            if (!ui.cheats.empty()) ui.cheats[0].type = 6;
            save_trainer(ui);
            std::string bytes;
            check(hx::read_file(savePath, 128, bytes, &error) && bytes == sentinel,
                  "trainer save refuses empty invalid serialization without replacing an existing destination");
            ui.structFields = {invalidField};
            check(!save_struct_layout(ui, w2u(savePath)) && hx::read_file(savePath, 128, bytes, &error) && bytes == sentinel,
                  "hxs save refuses an unterminated generated name without truncating or replacing the destination");
            invalidChain = kept; invalidChain.offsets.clear(); ui.ptrChains = {invalidChain};
            check(!save_ptrmap(ui, w2u(savePath)) && hx::read_file(savePath, 128, bytes, &error) && bytes == sentinel,
                  "ptrmap save refuses invalid generated data before atomically replacing any destination");
            ui.ptrChains = {kept}; ui.ptrResolved = {0x55}; ui.ptrScanTarget = 0x77;
            copy_ui_text(ui.ptrAddr, "00077"); ui.ptrStatus = "IO preserved cache";
            load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|io field");
            if (attached) begin_struct_edit(ui, 0, base);
            copy_ui_text(ui.structEditBuf, "17"); ui.structClass = "IOClass"; ui.structStatus = "IO preserved layout";
            check(hx::save_file(savePath, mapPrefix + "malformed suffix\n", &error) && !load_ptrmap(ui, w2u(savePath)) &&
                  same_chains(ui.ptrChains, std::vector<hx::PtrChain>{kept}) && ui.ptrResolved == std::vector<uintptr_t>{0x55} &&
                  ui.ptrScanTarget == 0x77 && std::string(ui.ptrAddr) == "00077" && ui.ptrStatus == "IO preserved cache" &&
                  std::string(ui.structEditBuf) == "17", "ptrmap file Load reads a complete snapshot and refuses a malformed suffix without publishing");
            check(hx::save_file(savePath, layoutPrefix + "0|unknown|bad\n", &error) && !load_struct_layout(ui, w2u(savePath)) &&
                  ui.structFields.size() == 1 && ui.structClass == "IOClass" && ui.structStatus == "IO preserved layout" &&
                  std::string(ui.structEditBuf) == "17" && (!attached || struct_edit_context_valid(ui, base)),
                  "hxs file Load refuses a malformed suffix without changing the layout or captured editor");
        }
        DeleteFileW(savePath.c_str());
        if (attached) {
            check(load_struct_layout_text(ui, "HEXSTRUCT1\n4|uint32|counter") && begin_struct_edit(ui, 0, base),
                  "target-detach fixture opens a captured Struct edit");
            open_scalar_edit(ui, base + 16, hx::ScanType::I64);
            std::string before((const char*)storage, sizeof(storage));
            ui.target.detach();
            check(!write_scalar_edit(ui) && !ui.editAddr && !ui.editBuf[0] && !ui.wantEditPopup,
                  "detached target cancels a scalar editor without reusing its address");
            check(!commit_struct_edit(ui, base) && ui.structEdit == -1 && !ui.structEditBuf[0] &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0, "detached target cancels a Struct editor without writing or indexing stale state");
        }
        ui.cheats.clear();
        hx::TrainerDoc offlineA;
        offlineA.target = "first.exe"; offlineA.title = "first trainer"; offlineA.github = "old link";
        offlineA.discord = "old discord"; offlineA.author = "old author"; offlineA.version = "old version";
        offlineA.cheats.emplace_back();
        check(load_trainer_text(ui, hx::serialize_trainer(offlineA), &error) && ui.trainerTarget == "first.exe" &&
              ui.attachedName.empty(), "offline trainer target is retained separately from the runtime attachment");
        hx::TrainerDoc offlineB;
        offlineB.target = "second.exe"; offlineB.title = "second trainer";
        offlineB.cheats.emplace_back();
        offlineB.cheats[0].addr = base + 4; offlineB.cheats[0].freeze = true;
        copy_ui_text(offlineB.cheats[0].value, "777");
        check(load_trainer_text(ui, hx::serialize_trainer(offlineB), &error) && ui.trainerTarget == "second.exe" &&
              std::string(ui.trainerTitle) == "second trainer" && !ui.trainerGithub[0] && !ui.trainerDiscord[0] &&
              !ui.trainerAuthor[0] && !ui.trainerVersion[0], "loading another offline trainer replaces target and clears empty incoming branding");
        hx::TrainerDoc offlineExport;
        check(trainer_doc(ui, offlineExport, &error) && offlineExport.target == "second.exe",
              "offline export uses the loaded table's target rather than the previous table or selection");
        bool reattached = ui.target.attach(GetCurrentProcessId(), error);
        check(reattached, "table target-binding fixture reattaches to its controlled test process");
        if (reattached && ui.cheats.size() == 1) {
            ui.attachedName = "different.exe";
            std::string before((const char*)storage, sizeof(storage));
            tick_trainer(ui);
            check(ui.cheats[0].freeze && !ui.cheats[0].rtError.empty() &&
                  memcmp(storage, before.data(), sizeof(storage)) == 0,
                  "load-before-attach value freezes stay paused on a mismatched target without clearing saved settings");
            check(!set_cheat_value(ui, ui.cheats[0]) && memcmp(storage, before.data(), sizeof(storage)) == 0,
                  "manual and hotkey Set also respect the retained table target");
            ui.cheats[0].kind = 2; ui.cheats[0].script = "not executable code";
            tick_trainer(ui);
            check(ui.cheats[0].freeze && !ui.cheats[0].rtApplied && ui.cheats[0].rtScript.allocs.empty(),
                  "mismatched-target code activation is paused before assembly or allocation");
            ui.cheats[0].kind = 0;
            ui.attachedName = "SECOND.EXE";
            tick_trainer(ui);
            int32_t value = 0;
            check(ui.target.read(base + 4, &value, sizeof(value)) && value == 777 && ui.cheats[0].freeze,
                  "retained freezes resume on a case-insensitively matching target");
            copy_ui_text(ui.cheats[0].value, "778");
            check(set_cheat_value(ui, ui.cheats[0]) && ui.target.read(base + 4, &value, sizeof(value)) && value == 778,
                  "matching-target manual Set still writes exact typed bytes");
            check(trainer_doc(ui, offlineExport, &error) && offlineExport.target == "second.exe",
                  "a later attachment never retargets the loaded trainer during save or export");
        }
    }

    // Close retries independent byte owners instead of silently dropping them.
    // These fixture-owned data pages do not claim executable patch admission.
    {
        App closing;
        std::string error;
        SYSTEM_INFO info{};
        GetSystemInfo(&info);
        size_t page = info.dwPageSize;
        uintptr_t site = (uintptr_t)VirtualAlloc(nullptr, page * 3, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        bool attached = closing.target.attach(GetCurrentProcessId(), error);
        check(site && attached, "close fixture owns independent data pages and a held self-process attachment");
        if (site && attached) {
            const uint8_t originals[] = {0xA1, 0xB2, 0xC3};
            for (size_t i = 0; i < 3; ++i) *(uint8_t*)(site + i * page) = originals[i];
            hx::Cheat frozen;
            frozen.kind = 0;
            frozen.freeze = true;
            snprintf(frozen.value, sizeof(frozen.value), "1");
            closing.cheats.push_back(std::move(frozen));
            closing.patches.push_back({site, {originals[0]}, "close retry fixture"});
            closing.patches.push_back({site + page, {originals[1]}, "close retry fixture page 1"});
            closing.patches.push_back({site + 2 * page, {originals[2]}, "close retry fixture page 2"});
            const uint8_t patch = 0xCC;
            bool changed = true;
            for (size_t i = 0; i < 3; ++i) changed = closing.target.write(site + i * page, &patch, 1) && changed;
            check(changed, "close fixture records and changes all three independently owned byte ranges");
            bool decommitted = VirtualFree((void*)site, page, MEM_DECOMMIT) != FALSE;
            check(decommitted, "close refusal fixture makes one independent restore temporarily inaccessible");
            struct AppScope {
                App* previous;
                explicit AppScope(App& current) : previous(g_app) { g_app = &current; }
                ~AppScope() { g_app = previous; }
            } active(closing);
            check(!prepare_app_close() && closing.target.attached() && closing.patches.size() == 1 &&
                  closing.aaActive.empty() && !closing.cheats[0].freeze &&
                  !hx::code_cheat_owns_memory(closing.cheats[0]) &&
                  *(uint8_t*)(site + page) == originals[1] && *(uint8_t*)(site + 2 * page) == originals[2],
                  "close failure retains its failed owner and held handle while other undo succeeds and Freeze stays off");
            bool recommitted = VirtualAlloc((void*)site, page, MEM_COMMIT, PAGE_READWRITE) != nullptr;
            check(recommitted, "close retry fixture restores complete access to the retained original-byte range");
            check(recommitted && prepare_app_close() && !closing.target.attached() && closing.patches.empty() &&
                  closing.aaActive.empty() && *(uint8_t*)site == originals[0],
                  "explicit close retry restores remaining originals before closing the exact held target handle");
        }
        if (site) VirtualFree((void*)site, 0, MEM_RELEASE);
    }

    char tail[128];
    snprintf(tail, sizeof(tail), "\n%d checks, %d failed\n", checks, fails);
    record(tail);
    if (!CloseHandle(report)) reportFailed = true;
    return fails + (reportFailed ? 1 : 0);
}

// The headless suite walks deep fixture call chains (backend admission, native
// debugger cycles, trainer lifetime). Release frames fit the default 1 MiB
// stack, but Debug frames do not: the suite died with an access violation in
// ntdll at the same point every run. Give the suite its own thread with a
// generous stack so the same code is exercised in both configurations.
namespace {
constexpr SIZE_T kSelftestStack = 32u * 1024u * 1024u;

struct SelftestRun {
    int result = 1;
};

DWORD WINAPI selftest_thread(void* param) {
    auto* run = static_cast<SelftestRun*>(param);
    run->result = run_selftest();
    return 0;
}

} // namespace

int run_selftest_big_stack() {
    SelftestRun run;
    HANDLE thread = CreateThread(nullptr, kSelftestStack, selftest_thread, &run, 0, nullptr);
    if (!thread) return 1;
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    return run.result;
}

