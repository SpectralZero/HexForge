// Ad-hoc: attach to a running practice fixture, apply a leaf cave that returns 7,
// and report the site's bytes and result. Proves the manual test's flow works.
#include "../tool/backend.hpp"
#include "../tool/autoasm.hpp"
#include "patch_fixture.hpp"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <string>

int main(int argc, char** argv) {
    if (argc != 3) { std::printf("usage: probe_practice <pid> <site-hex>\n"); return 2; }
    const DWORD pid = (DWORD)std::strtoul(argv[1], nullptr, 10);
    const uintptr_t site = (uintptr_t)std::strtoull(argv[2], nullptr, 16);

    hx::Target t;
    std::string err;
    if (!t.attach(pid, err)) { std::printf("attach failed: %s\n", err.c_str()); return 1; }

    // Read the site through the fixture's own mapping to confirm identity.
    wchar_t name[96]{};
    swprintf_s(name, L"hexforge-practice-%lu", (unsigned long)pid);
    HANDLE m = OpenFileMappingW(FILE_MAP_READ, FALSE, name);
    if (m) {
        auto* s = (hx::fixture::SharedState*)MapViewOfFile(m, FILE_MAP_READ, 0, 0, sizeof(hx::fixture::SharedState));
        if (s) { std::printf("mapping codeSite = %llX (arg %llX)\n", (unsigned long long)s->codeSite, (unsigned long long)site); UnmapViewOfFile(s); }
        CloseHandle(m);
    } else {
        std::printf("mapping open failed (%lu)\n", GetLastError());
    }

    uint8_t before[6]{};
    t.read(site, before, 6);
    std::printf("before: %02X %02X %02X %02X %02X %02X\n", before[0],before[1],before[2],before[3],before[4],before[5]);

    char src[512];
    std::snprintf(src, sizeof(src),
        "[ENABLE]\nalloc(newmem,16,0x%llX)\nnewmem:\nmov eax, 7\njmp returnhere\n"
        "0x%llX:\njmp newmem\nreturnhere:\n[DISABLE]\n",
        (unsigned long long)site, (unsigned long long)site);
    hx::ActiveScript act;
    hx::AsmResult res;
    const bool ok = hx::asm_enable(t, src, "practice", act, res);
    std::printf("enable: %s%s\n", ok ? "OK" : "REFUSED", ok ? "" : (": " + res.error).c_str());
    if (ok) {
        uint8_t after[6]{};
        t.read(site, after, 6);
        std::printf("after : %02X %02X %02X %02X %02X %02X\n", after[0],after[1],after[2],after[3],after[4],after[5]);
        std::printf("cave  :");
        uint8_t cave[10]{}; t.read(act.allocs.empty()?0:act.allocs[0].addr, cave, 10);
        for (int i=0;i<10;i++) std::printf(" %02X", cave[i]);
        std::printf("\n");
        Sleep(400);
        const bool dis = hx::asm_disable(t, act, &err);
        std::printf("disable: %s %s\n", dis?"OK":"FAILED", err.c_str());
        uint8_t restored[6]{}; t.read(site, restored, 6);
        std::printf("restored: %02X %02X %02X %02X %02X %02X\n", restored[0],restored[1],restored[2],restored[3],restored[4],restored[5]);
    }
    t.detach(&err);
    return ok ? 0 : 1;
}
