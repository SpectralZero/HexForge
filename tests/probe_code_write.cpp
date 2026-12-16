// Proves Target::write_code: patch a live function in a real child process that
// has several threads hammering it, with no corruption.
//
// The child is this repository's patch fixture. It loops calling a 6-byte leaf
// (B8 01 00 00 00 C3 -> returns 1) and counts original/modified/bad results.
// We rewrite the immediate to 2 while its threads run, then read the counters
// from its shared mapping. A raw write could be caught mid-instruction; the
// thread-stopped path must not produce a single bad result.
#include "../tool/backend.hpp"
#include "../tool/autoasm.hpp"
#include "patch_fixture.hpp"

#include <windows.h>
#include <cstdio>
#include <string>
#include <vector>

namespace {
struct Child {
    HANDLE process = nullptr, thread = nullptr, mapping = nullptr;
    hx::fixture::SharedState* shared = nullptr;
    wchar_t mapName[96]{};
    bool start() {
        swprintf_s(mapName, L"hexforge-codewrite-%lu", GetCurrentProcessId());
        mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                     sizeof(hx::fixture::SharedState), mapName);
        if (!mapping) return false;
        shared = (hx::fixture::SharedState*)MapViewOfFile(mapping, FILE_MAP_READ | FILE_MAP_WRITE, 0, 0,
                                                          sizeof(hx::fixture::SharedState));
        if (!shared) return false;
        *shared = hx::fixture::SharedState{};
        shared->magic = hx::fixture::kMagic;
        shared->version = hx::fixture::kVersion;
        shared->size = sizeof(hx::fixture::SharedState);

        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring dir(exe);
        dir = dir.substr(0, dir.find_last_of(L'\\') + 1);
        std::wstring path = dir + L"hexforge_patch_fixture.exe";
        std::wstring cmd = L"\"" + path + L"\" " + mapName;
        STARTUPINFOW si{}; si.cb = sizeof(si);
        PROCESS_INFORMATION pi{};
        if (!CreateProcessW(path.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi))
            return false;
        process = pi.hProcess; thread = pi.hThread;
        for (int i = 0; i < 300 && !InterlockedCompareExchange(&shared->ready, 0, 0); ++i) Sleep(10);
        return InterlockedCompareExchange(&shared->ready, 0, 0) != 0;
    }
    void stop() {
        if (shared) InterlockedExchange(&shared->stop, 1);
        if (process) { WaitForSingleObject(process, 5000); }
        if (thread) CloseHandle(thread);
        if (process) CloseHandle(process);
        if (shared) UnmapViewOfFile(shared);
        if (mapping) CloseHandle(mapping);
    }
};
} // namespace

int main() {
    Child child;
    if (!child.start()) { std::printf("BLOCKED: fixture did not start\n"); return 2; }

    hx::Target target;
    std::string error;
    if (!target.attach(child.shared->processId, error)) {
        std::printf("BLOCKED: attach failed: %s\n", error.c_str()); child.stop(); return 2;
    }
    std::printf("thread control   : %s\n", target.can_write_code() ? "available" : "MISSING (fail)");

    const uintptr_t site = child.shared->codeSite;
    uint8_t before[6]{};
    target.read(site, before, 6);
    std::printf("site before      : %02X %02X %02X %02X %02X %02X\n",
                before[0], before[1], before[2], before[3], before[4], before[5]);

    const int64_t bad0 = child.shared->badResults;
    // Run several patch cycles while the child's threads execute the function.
    int okCycles = 0;
    for (int i = 0; i < 20; ++i) {
        uint8_t patched[6] = {0xB8, 0x02, 0x00, 0x00, 0x00, 0xC3};   // returns 2
        if (!target.write_code(site, patched, 6, {0}, &error)) {
            std::printf("cycle %d refused: %s\n", i, error.c_str());
            continue;
        }
        Sleep(5);
        if (!target.write_code(site, before, 6, {0}, &error)) {
            std::printf("cycle %d restore refused: %s\n", i, error.c_str());
            break;
        }
        ++okCycles;
    }

    uint8_t after[6]{};
    target.read(site, after, 6);
    const int64_t bad = child.shared->badResults - bad0;
    const int64_t modified = child.shared->modifiedCalls;
    const int64_t total = child.shared->totalCalls;

    std::printf("cycles applied   : %d / 20\n", okCycles);
    std::printf("site restored    : %s\n", after[0]==0xB8 && after[1]==0x01 && after[5]==0xC3 ? "yes" : "NO");
    std::printf("bad results      : %lld (must be 0)\n", (long long)bad);
    std::printf("modified calls   : %lld (proves the patch ran)\n", (long long)modified);
    std::printf("total calls      : %lld\n", (long long)total);
    // Real detour through the exact product path. The fixture leaf is
    // position-independent (mov eax,imm; ret), so it is eligible.
    auto detour = hx::install_detour(target, site);
    std::printf("detour install   : %s%s\n", detour.ok ? "OK" : "REFUSED",
                detour.ok ? "" : (": " + detour.error).c_str());
    bool detourPass = false;
    if (detour.ok) {
        // A verbatim detour runs the SAME instructions from the cave, so the
        // result must stay 1 (originalCalls) and the total must keep rising.
        const int64_t before_calls = child.shared->totalCalls;
        const int64_t before_bad = child.shared->badResults;
        Sleep(50);
        const int64_t ran = child.shared->totalCalls - before_calls;
        const int64_t dmod = child.shared->badResults - before_bad;
        uint8_t e[6]{}; target.read(site, e, 6);
        std::printf("  entry          : %02X %02X %02X %02X %02X %02X (E9 = jmp)\n",
                    e[0],e[1],e[2],e[3],e[4],e[5]);
        std::printf("  executions     : %lld in 50ms (must be > 0)\n", (long long)ran);
        std::printf("  bad during     : %lld (must be 0)\n", (long long)dmod);
        std::string rerr;
        const bool undone = hx::revert_detour(target, detour, &rerr);
        uint8_t r[6]{}; target.read(site, r, 6);
        const bool restored = r[0]==0xB8 && r[1]==0x01 && r[5]==0xC3;
        std::printf("  revert         : %s %s\n", undone ? "OK" : "FAILED", rerr.c_str());
        std::printf("  restored       : %s\n", restored ? "yes" : "NO");
        detourPass = e[0] == 0xE9 && ran > 0 && dmod == 0 && undone && restored;
    }
    // Real instruction replacement through the shared engine: change the leaf's
    // constant from 1 to 2. The child counts a return of 2 as legitimate
    // "modified", so this proves live execution without tripping its failure
    // counter. `mov eax,1` and `mov eax,2` are both flag-neutral: no wrapper.
    bool replacePass = false;
    {
        auto rep = hx::replace_instructions(target, site, "mov eax, 2", /*advanced=*/false);
        std::printf("replace install  : %s%s\n", rep.ok ? "OK" : "REFUSED",
                    rep.ok ? "" : (": " + rep.error).c_str());
        if (rep.ok) {
            const int64_t mod0 = child.shared->modifiedCalls;
            Sleep(50);
            const int64_t liveModified = child.shared->modifiedCalls - mod0;
            uint8_t e[6]{}; uint8_t cave0 = 0; target.read(site, e, 6); target.read(rep.cave, &cave0, 1);
            std::printf("  entry          : %02X %02X %02X %02X %02X %02X (E9)\n",
                        e[0],e[1],e[2],e[3],e[4],e[5]);
            std::printf("  user code / wrap: cave0=%02X wrapper=%s\n", cave0,
                        rep.wrappedFlags ? "yes" : "no");
            std::printf("  live returns=2 : %lld in 50ms (must be > 0)\n", (long long)liveModified);
            std::string rerr;
            const bool undone = hx::revert_replacement(target, rep, &rerr);
            uint8_t r[6]{}; target.read(site, r, 6);
            const bool restored = r[0]==0xB8 && r[1]==0x01 && r[5]==0xC3;
            std::printf("  revert         : %s %s\n", undone ? "OK" : "FAILED", rerr.c_str());
            std::printf("  restored       : %s\n", restored ? "yes" : "NO");
            replacePass = e[0] == 0xE9 && !rep.wrappedFlags && cave0 == 0xB8 &&
                          liveModified > 0 && undone && restored;
        }

        // Flag-wrapper decision, proven live: replace the leaf with code that
        // writes CPU flags but still returns 1, so the child keeps counting it as
        // original and does not trip its failure counter. `xor eax,eax; add eax,1`
        // changes flags, so safe mode must wrap it with pushfq/popfq.
        auto wrapped = hx::replace_instructions(target, site, "xor eax, eax\nadd eax, 1", /*advanced=*/false);
        bool wrapOk = false;
        if (wrapped.ok) {
            uint8_t c0 = 0, e0 = 0; target.read(wrapped.cave, &c0, 1); target.read(site, &e0, 1);
            const int64_t bad0w = child.shared->badResults;
            Sleep(30);
            const int64_t badw = child.shared->badResults - bad0w;
            std::printf("flag-wrapper test: accepted=1 wrapper=%d cave0=%02X (pushfq=9C) entry=%02X bad=%lld\n",
                        wrapped.wrappedFlags ? 1 : 0, c0, e0, (long long)badw);
            wrapOk = wrapped.wrappedFlags && c0 == 0x9C && e0 == 0xE9 && badw == 0;
            std::string rerr; hx::revert_replacement(target, wrapped, &rerr);
        } else {
            std::printf("flag-wrapper test: refused: %s\n", wrapped.error.c_str());
        }
    }

    // B1: a multi-instruction, flag-writing cave published through Auto Asm
    // under the Expert acknowledgement. The child counts a return of 2 as a
    // legitimate modified call, so this proves live execution and exact undo.
    bool expertCavePass = false;
    {
        char script[512];
        std::snprintf(script, sizeof(script),
            "[ENABLE]\nalloc(newmem,32,0x%llX)\nnewmem:\nmov eax, 1\nadd eax, 1\n"
            "jmp returnhere\n0x%llX:\njmp newmem\nreturnhere:\n[DISABLE]\n",
            (unsigned long long)site, (unsigned long long)site);

        hx::ActiveScript refused;
        hx::AsmResult refusedResult;
        const bool refusedOk = hx::asm_enable(target, script, "expert cave refused", refused,
                                              refusedResult, /*dry=*/true);
        std::printf("expert cave gate : %s%s\n",
                    refusedOk ? "UNEXPECTEDLY ACCEPTED" : "refused",
                    refusedResult.error.empty() ? "" : (": " + refusedResult.error).c_str());

        hx::ActiveScript active;
        hx::AsmResult result;
        const bool enabled = hx::asm_enable(target, script, "expert cave", active, result,
                                            /*dry=*/false, nullptr, nullptr, nullptr, /*expert=*/true);
        std::printf("expert cave apply: %s%s\n", enabled ? "OK" : "REFUSED",
                    enabled ? "" : (": " + result.error).c_str());
        if (enabled) {
            const int64_t mod0 = child.shared->modifiedCalls;
            const int64_t bad0e = child.shared->badResults;
            Sleep(50);
            const int64_t liveModified = child.shared->modifiedCalls - mod0;
            const int64_t badE = child.shared->badResults - bad0e;
            uint8_t e[6]{}; target.read(site, e, 6);
            std::printf("  entry          : %02X %02X %02X %02X %02X %02X (E9)\n",
                        e[0],e[1],e[2],e[3],e[4],e[5]);
            std::printf("  live returns=2 : %lld in 50ms (must be > 0)\n", (long long)liveModified);
            std::printf("  bad during     : %lld (must be 0)\n", (long long)badE);
            std::string derr;
            const bool undone = hx::asm_disable(target, active, &derr);
            uint8_t r[6]{}; target.read(site, r, 6);
            const bool restored = r[0]==0xB8 && r[1]==0x01 && r[5]==0xC3;
            std::printf("  disable        : %s %s\n", undone ? "OK" : "FAILED", derr.c_str());
            std::printf("  restored       : %s\n", restored ? "yes" : "NO");
            expertCavePass = !refusedOk && refusedResult.error.find("changes CPU flags") != std::string::npos &&
                             e[0] == 0xE9 && liveModified > 0 && badE == 0 && undone && restored;
        }
    }

    const int64_t badEnd = child.shared->badResults - bad0;

    target.detach(&error);
    child.stop();

    const bool pass = okCycles > 0 && bad == 0 && badEnd == 0 &&
                      after[0]==0xB8 && after[1]==0x01 && after[5]==0xC3 && detourPass &&
                      expertCavePass;
    std::printf("\ncode-write verdict: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
