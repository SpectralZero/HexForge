// test_runtime_unload.cpp — Inject -> armed refusal -> verified unload -> re-inject
// reload stress test (ADR-052).
#include "../tool/backend.hpp"
#include "../tool/ipc.hpp"

#include <windows.h>

#include <cstdio>
#include <string>

namespace {

int g_checks = 0;
int g_failed = 0;

void check(bool ok, const std::string& msg) {
    ++g_checks;
    if (ok) {
        printf("[ ok ] %s\n", msg.c_str());
    } else {
        ++g_failed;
        printf("[FAIL] %s\n", msg.c_str());
    }
    fflush(stdout);
}

std::wstring exe_dir() {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring s(buf);
    size_t slash = s.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"" : s.substr(0, slash + 1);
}

} // namespace

int main() {
    const std::wstring dir = exe_dir();
    const std::wstring fixtureExe = dir + L"hexforge_patch_fixture.exe";
    const std::wstring runtimeDll = dir + L"umf_runtime.dll";

    if (GetFileAttributesW(fixtureExe.c_str()) == INVALID_FILE_ATTRIBUTES ||
        GetFileAttributesW(runtimeDll.c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("[FAIL] runtime_unload: missing fixture or umf_runtime.dll next to test binary\n");
        return 1;
    }

    // Spawn a controlled child process (fixture idle mode: sleeps cleanly).
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + fixtureExe + L"\" --practice";
    if (!CreateProcessW(fixtureExe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) {
        printf("[FAIL] runtime_unload: failed to launch fixture child (%lu)\n", GetLastError());
        return 1;
    }
    Sleep(150);

    const uint32_t pid = pi.dwProcessId;
    constexpr int kCycles = 3;
    for (int cycle = 1; cycle <= kCycles; ++cycle) {
        const std::string tag = "runtime_unload(cycle " + std::to_string(cycle) + "): ";
        std::string err;
        bool inj = hx::inject_dll(pid, runtimeDll, err);
        check(inj, tag + "inject umf_runtime.dll into child (" + err + ")");
        if (!inj) break;

        hx::RuntimeClient rt;
        bool conn = false;
        for (int tries = 0; tries < 40 && !conn; ++tries) {
            if (rt.connect(pid, err)) { conn = true; break; }
            Sleep(50);
        }
        check(conn, tag + "connect to runtime IPC pipe");
        if (!conn) break;

        std::string caps = rt.call("caps", "null", err);
        check(caps.find("\"unload\":true") != std::string::npos,
              tag + "caps advertises unload:true");

        // Arm a Lua hook and verify runtimeUnload REFUSES fail-closed.
        std::string armRes = rt.call("evalLua",
            "{\"code\":\"local fn = umf.resolve('kernel32.dll','GetTickCount'); "
            "_G._test_hid = umf.hook(fn, function() return umf.call_original() end)\"}", err);
        Sleep(100);
        std::string refused = rt.call("runtimeUnload", "null", err);
        check(refused.find("\"ok\":true") == std::string::npos,
              tag + "runtimeUnload refuses fail-closed while Lua hook is armed");

        // Disarm the hook so runtime state is clean.
        rt.call("evalLua", "{\"code\":\"if _G._test_hid then umf.unhook(_G._test_hid); _G._test_hid = nil end\"}", err);
        Sleep(120);

        // Request verified unload.
        std::string unl = rt.call("runtimeUnload", "null", err);
        check(unl.find("\"ok\":true") != std::string::npos,
              tag + "runtimeUnload accepted after disarming hooks");
        rt.disconnect();

        // Wait for pipe to close and module to unload (Stage B).
        bool pipeGone = false;
        bool modGone = false;
        for (int tries = 0; tries < 40; ++tries) {
            Sleep(50);
            std::string loadedMod;
            pipeGone = !hx::runtime_pipe_available(pid);
            modGone = !hx::find_loaded_runtime_module(pid, loadedMod);
            if (pipeGone && modGone) break;
        }
        check(pipeGone, tag + "IPC pipe closes after deactivation");
        check(modGone, tag + "Stage B verified unload removes umf_runtime.dll from child");

        // Child process must still be alive and healthy after unload!
        DWORD exitCode = 0;
        check(GetExitCodeProcess(pi.hProcess, &exitCode) && exitCode == STILL_ACTIVE,
              tag + "child process survives unload intact");
    }

    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 2000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    printf("\n%d runtime-unload checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
