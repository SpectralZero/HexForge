// Verifies the claims manual test 19.18 asks a human to check, against a real
// 32-bit process, with no GUI. If this passes, 19.18's steps and Expected lines
// are describing what the product actually does.
//
// Target choice matters: C:\Windows\SysWOW64\notepad.exe is a stub that
// redirects to the packaged x64 Notepad app, so launching it does NOT give a
// 32-bit process. SysWOW64\attrib.exe is a genuine x86 image.
#include "../tool/backend.hpp"
#include "../tool/autoasm.hpp"

#include <windows.h>
#include <cstdio>
#include <string>

int main() {
    wchar_t win[MAX_PATH]{};
    GetWindowsDirectoryW(win, MAX_PATH);
    const std::wstring exe = std::wstring(win) + L"\\SysWOW64\\attrib.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::printf("BLOCKED: no 32-bit attrib.exe at %ls\n", exe.c_str());
        return 2;
    }

    wchar_t cmd[MAX_PATH]{};
    wcscpy_s(cmd, (exe + L" /?").c_str());

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd, nullptr, nullptr, FALSE,
                        CREATE_SUSPENDED, nullptr, nullptr, &si, &pi)) {
        std::printf("BLOCKED: could not start 32-bit attrib.exe (error %lu)\n", GetLastError());
        return 2;
    }

    BOOL wow = FALSE;
    IsWow64Process(pi.hProcess, &wow);
    std::printf("launched         : %ls (%s)\n", exe.c_str(), wow ? "32-bit image" : "64-bit image");
    ResumeThread(pi.hThread);

    hx::Target target;
    std::string error;
    const bool ok = target.attach(pi.dwProcessId, error);
    std::printf("attach           : %s%s\n", ok ? "ok" : "FAILED", ok ? "" : (": " + error).c_str());

    std::string archError;
    const auto arch = target.architecture(&archError);
    const char* name = arch == hx::TargetArchitecture::X86 ? "X86 (32-bit)"
                     : arch == hx::TargetArchitecture::X64 ? "X64" : "Unknown";
    std::printf("architecture     : %s  (19.18 expects 32-bit)\n", name);

    bool refused = false;
    size_t caves = 0, undo = 0;
    std::string message;
    if (ok) {
        hx::ActiveScript act;
        hx::AsmResult res;
        const char* src = "[ENABLE]\nalloc(newmem,16)\nnewmem:\nnop\n[DISABLE]\n";
        const bool enabled = hx::asm_enable(target, src, "probe", act, res, /*dry=*/true);
        refused = !enabled;
        message = res.error;
        caves = act.allocs.size();
        undo = act.restore.size();
        std::printf("script Check     : %s\n", enabled ? "ACCEPTED (bad)" : "refused (expected)");
        std::printf("refusal message  : %s\n", message.c_str());
        std::printf("caves reserved   : %zu (19.18 expects 0)\n", caves);
        std::printf("undo recorded    : %zu (19.18 expects 0)\n", undo);
        target.detach(&error);
    }

    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 5000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    const bool pass = ok && arch == hx::TargetArchitecture::X86 && refused && caves == 0 && undo == 0;
    std::printf("\n19.18 code-path verdict: %s\n", pass ? "PASS" : "FAIL");
    return pass ? 0 : 1;
}
