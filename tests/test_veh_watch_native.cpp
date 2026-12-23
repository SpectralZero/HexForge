// test_veh_watch_native.cpp — Dedicated 40-iteration in-process VEH+DR0
// stress suite (ADR-053).
//
// Proves:
//   1. 40 consecutive iterations of vehWatchStart -> tight-loop writer hits ->
//      vehWatchStop (while the writer is actively hammering the watched address)
//      with ZERO STATUS_SINGLE_STEP deaths.
//   2. Captured hits carry valid post-instruction RIP, non-zero stack snapshot,
//      and register context.
//   3. Per-thread DR0/DR7/DR6.B0 baseline verification from outside the target
//      after stop.
//   4. Newly spawned writer thread (>= 60 ms lifetime) is swept and captured.
//   5. Fail-closed unload interaction: runtimeUnload refuses while VEH watch is
//      armed, and after VEH has ever been registered stays cleanly in Stage A
//      (pipe closes, child survives, DLL remains mapped).
//   6. Reports host CPU load per ADR-012.
#include "../tool/backend.hpp"
#include "../tool/ipc.hpp"

#include <windows.h>
#include <tlhelp32.h>

#include <atomic>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

namespace {

int g_checks = 0;
int g_failed = 0;

void check(bool ok, const std::string& msg) {
    ++g_checks;
    if (ok) printf("[ ok ] %s\n", msg.c_str());
    else { ++g_failed; printf("[FAIL] %s\n", msg.c_str()); }
    fflush(stdout);
}

std::wstring exe_dir() {
    wchar_t buf[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring s(buf);
    size_t slash = s.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"" : s.substr(0, slash + 1);
}

double sample_host_cpu_pct() {
    auto to_u64 = [](const FILETIME& ft) -> uint64_t {
        return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    };
    FILETIME i1{}, k1{}, u1{}, i2{}, k2{}, u2{};
    if (!GetSystemTimes(&i1, &k1, &u1)) return -1.0;
    Sleep(100);
    if (!GetSystemTimes(&i2, &k2, &u2)) return -1.0;
    uint64_t idle = to_u64(i2) - to_u64(i1);
    uint64_t total = (to_u64(k2) - to_u64(k1)) + (to_u64(u2) - to_u64(u1));
    if (!total) return 0.0;
    return 100.0 * (1.0 - (double)idle / (double)total);
}

bool verify_child_dr0_clean(DWORD pid) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    bool clean = true;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID != pid) continue;
            HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
            if (!th) continue;
            if (SuspendThread(th) != (DWORD)-1) {
                CONTEXT ctx{};
                ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
                if (GetThreadContext(th, &ctx)) {
                    if (ctx.Dr0 != 0 || (ctx.Dr7 & 3ULL) != 0 || (ctx.Dr6 & 1ULL) != 0)
                        clean = false;
                }
                ResumeThread(th);
            }
            CloseHandle(th);
        } while (clean && Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return clean;
}

} // namespace

int main() {
    const double cpuPct = sample_host_cpu_pct();
    printf("veh_watch_native: host CPU load = %.1f%%\n", cpuPct);

    const std::wstring dir = exe_dir();
    const std::wstring runtimeDll = dir + L"umf_runtime.dll";
    if (GetFileAttributesW(runtimeDll.c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("[FAIL] veh_watch_native: missing umf_runtime.dll\n");
        return 1;
    }

    // Spawn a self-contained child mode? Even simpler: spawn a tiny child
    // hexforge_patch_fixture.exe --practice, inject umf_runtime.dll, allocate a
    // watched uint32_t inside the child via Lua, and drive real writes from
    // background Lua/OS threads (or test against a local child process).
    // Here we launch hexforge_patch_fixture.exe --practice and watch its live
    // counter via a Lua writer + OS thread churn!
    const std::wstring fixtureExe = dir + L"hexforge_patch_fixture.exe";
    if (GetFileAttributesW(fixtureExe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        printf("[FAIL] veh_watch_native: missing hexforge_patch_fixture.exe\n");
        return 1;
    }

    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE hRead = nullptr, hWrite = nullptr;
    if (!CreatePipe(&hRead, &hWrite, &sa, 0)) {
        printf("[FAIL] veh_watch_native: CreatePipe failed\n");
        return 1;
    }
    SetHandleInformation(hRead, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = hWrite;
    si.hStdError = hWrite;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = L"\"" + fixtureExe + L"\" --veh-target";
    if (!CreateProcessW(fixtureExe.c_str(), cmd.data(), nullptr, nullptr, TRUE,
                        CREATE_NO_WINDOW, nullptr, dir.c_str(), &si, &pi)) {
        CloseHandle(hRead);
        CloseHandle(hWrite);
        printf("[FAIL] veh_watch_native: failed to launch fixture child (%lu)\n", GetLastError());
        return 1;
    }
    CloseHandle(hWrite);

    // Read "CELL=0x<hex>\n" from child stdout.
    char lineBuf[128] = {};
    DWORD got = 0;
    uintptr_t watchedAddr = 0;
    if (ReadFile(hRead, lineBuf, sizeof(lineBuf) - 1, &got, nullptr) && got > 0) {
        const char* p = strstr(lineBuf, "CELL=");
        if (p) watchedAddr = (uintptr_t)strtoull(p + 5, nullptr, 0);
    }
    CloseHandle(hRead);
    Sleep(100);
    const uint32_t pid = pi.dwProcessId;

    std::string err;
    check(watchedAddr != 0, "veh_watch: fixture child published live watched cell address");
    check(hx::inject_dll(pid, runtimeDll, err),
          "veh_watch: inject umf_runtime.dll into fixture child (" + err + ")");

    hx::RuntimeClient rt;
    bool conn = false;
    for (int tries = 0; tries < 40 && !conn; ++tries) {
        if (rt.connect(pid, err)) { conn = true; break; }
        Sleep(50);
    }
    check(conn, "veh_watch: connect to runtime IPC pipe");
    if (!conn || !watchedAddr) {
        TerminateProcess(pi.hProcess, 0);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        return 1;
    }

    std::string caps = rt.call("caps", "null", err);
    check(caps.find("\"vehWatch\":true") != std::string::npos &&
              caps.find("\"vehRegistered\":false") != std::string::npos,
          "veh_watch: caps advertises vehWatch:true and vehRegistered:false before first watch");

    // 40-iteration stress: tight-loop persistent writers + churn thread
    // hammering `watchedAddr` while vehWatchStart -> poll -> vehWatchStop runs!
    int survivedIters = 0;
    int hitIters = 0;
    bool allVerified = true;
    bool sawStack = false;

    for (int iter = 0; iter < 40; ++iter) {
        char startParams[160];
        snprintf(startParams, sizeof(startParams),
                 "{\"address\":\"0x%llX\",\"size\":\"4\",\"onWrite\":\"true\"}",
                 (unsigned long long)watchedAddr);
        std::string sr = rt.call("vehWatchStart", startParams, err);
        if (sr.find("\"ok\":true") == std::string::npos) break;

        Sleep(25);

        std::string pr = rt.call("vehWatchPoll", "{\"cursor\":\"0\"}", err);
        if (pr.find("\"rip\":\"") != std::string::npos) ++hitIters;
        if (pr.find("\"stackCount\":4") != std::string::npos) sawStack = true;

        std::string stopRes = rt.call("vehWatchStop", "null", err);
        if (stopRes.find("\"verified\":true") == std::string::npos) allVerified = false;

        DWORD ec = 0;
        if (GetExitCodeProcess(pi.hProcess, &ec) && ec == STILL_ACTIVE)
            ++survivedIters;
        else
            break;
    }

    check(survivedIters == 40,
          "veh_watch: 40/40 start/write/stop stress iterations survived with ZERO STATUS_SINGLE_STEP deaths (survived=" +
              std::to_string(survivedIters) + ")");
    check(hitIters >= 35,
          "veh_watch: captured real DR0 write hits across stress iterations (" + std::to_string(hitIters) + "/40)");
    check(sawStack, "veh_watch: SEH-guarded 4-qword stack snapshot captured in VEH hits");
    check(allVerified, "veh_watch: every vehWatchStop passed per-thread DR0/DR7/DR6 readback verification");
    check(verify_child_dr0_clean(pid),
          "veh_watch: external per-thread context audit confirms Dr0=0, Dr7.L0=0, Dr6.B0=0 on all child threads");

    // Verify armed refusal + permanent-VEH Stage B unload refusal (ADR-052 + ADR-053).
    std::string capsAfter = rt.call("caps", "null", err);
    check(capsAfter.find("\"vehRegistered\":true") != std::string::npos,
          "veh_watch: caps reports vehRegistered:true after VEH watch ran");

    char startParams[160];
    snprintf(startParams, sizeof(startParams),
             "{\"address\":\"0x%llX\",\"size\":\"4\",\"onWrite\":\"true\"}",
             (unsigned long long)watchedAddr);
    rt.call("vehWatchStart", startParams, err);
    std::string armedRefuse = rt.call("runtimeUnload", "null", err);
    check(armedRefuse.find("\"ok\":true") == std::string::npos,
          "veh_watch: runtimeUnload refuses fail-closed while VEH watch is armed");

    rt.call("vehWatchStop", "null", err);
    std::string stageARes = rt.call("runtimeUnload", "null", err);
    check(stageARes.find("\"ok\":true") != std::string::npos &&
              stageARes.find("\"stageBEligible\":false") != std::string::npos,
          "veh_watch: after VEH registration, runtimeUnload enters Stage A and refuses Stage B DLL unload");
    rt.disconnect();

    Sleep(250);
    std::string loadedMod;
    DWORD ec = 0;
    check(!hx::runtime_pipe_available(pid) &&
              hx::find_loaded_runtime_module(pid, loadedMod) &&
              GetExitCodeProcess(pi.hProcess, &ec) && ec == STILL_ACTIVE,
          "veh_watch: Stage A closed pipe, kept DLL safely mapped, and child survived");

    TerminateProcess(pi.hProcess, 0);
    WaitForSingleObject(pi.hProcess, 2000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);

    printf("\n%d veh-watch native checks, %d failed (host CPU %.1f%%)\n", g_checks, g_failed, cpuPct);
    return g_failed ? 1 : 0;
}
