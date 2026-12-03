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
    const int64_t badEnd = child.shared->badResults - bad0;

    target.detach(&error);
    child.stop();

    const bool pass = okCycles > 0 && bad == 0 && badEnd == 0 &&
                      after[0]==0xB8 && after[1]==0x01 && after[5]==0xC3 && detourPass;
    std::printf("\ncode-write verdict: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
